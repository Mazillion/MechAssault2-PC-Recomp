/* 1.2.4 unit test (stall-124): the log thread of pc_log_async.c.
 *   file   - many threads log; after ma2_log_flush every line is in the file, whole, in order, with CRLF as before
 *   stall  - the log is a pipe nobody reads (a disk that stops completing writes): no fprintf waits; lines that do
 *            not fit in the 1 MB ring are dropped whole and counted, and "[LOG] dropped N lines" marks the gap;
 *            the [HANG] lines name the stalled write
 *   exit   - the writer is held and ExitProcess follows the last fprintf at once: every line is still in the file
 *   sync   - RECOMP_LOG_SYNC=1: no thread, stderr untouched (1.2.3 writes)
 *   fail N - start-up step N fails: no thread, stderr untouched and still writing straight to the file
 * Each case runs in a child process (the module starts once per process). */
#include "pc_log_async.c"

static int checks, failures;
static void check(int ok, const char *what) { checks++; if (!ok) { failures++; printf("FAIL %s\n", what); fflush(stdout); } }

static char *slurp(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    char *data; long n;
    *size = 0;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
    data = (char *)malloc((size_t)n + 1);
    *size = fread(data, 1, (size_t)n, f); data[*size] = 0;
    fclose(f);
    return data;
}
static void to_file(const char *path) { freopen(path, "w", stderr); setvbuf(stderr, NULL, _IONBF, 0); }

/* ---- file ---- */
static DWORD WINAPI file_thread(LPVOID id)
{
    int i;
    for (i = 0; i < 5000; i++) fprintf(stderr, "[T%d] line %05d of the file case\n", (int)(intptr_t)id, i);
    return 0;
}
static int case_file(const char *path)
{
    HANDLE t[4]; int i, next[4] = {0}, lines = 0, crlf = 0, bad = 0;
    size_t size; char *data, *p;
    to_file(path);
    check(ma2_log_async_start() == 1, "file: the thread starts");
    check(ma2_log_async_on() && GetFileType((HANDLE)_get_osfhandle(_fileno(stderr))) == FILE_TYPE_PIPE, "file: stderr is the pipe");
    check(GetFileType(ma2_log_file_handle()) == FILE_TYPE_DISK, "file: ma2_log_file_handle is the file");
    for (i = 0; i < 4; i++) t[i] = CreateThread(NULL, 0, file_thread, (LPVOID)(intptr_t)i, 0, NULL);
    WaitForMultipleObjects(4, t, TRUE, INFINITE);
    { DWORD w; HANDLE h = (HANDLE)_get_osfhandle(_fileno(stderr)); WriteFile(h, "[HANG] raw write\n", 17, &w, NULL); }
    check(ma2_log_flush(20000) == 1, "file: flush returns once drained");
    {   /* idle, the log threads wait (zero-byte read, event): next to no CPU in a second */
        FILETIME c0, e0, k0, u0, k1, u1; ULARGE_INTEGER a, b, x, y;
        GetProcessTimes(GetCurrentProcess(), &c0, &e0, &k0, &u0); Sleep(1000);
        GetProcessTimes(GetCurrentProcess(), &c0, &e0, &k1, &u1);
        a.LowPart = k0.dwLowDateTime; a.HighPart = k0.dwHighDateTime; b.LowPart = k1.dwLowDateTime; b.HighPart = k1.dwHighDateTime;
        x.LowPart = u0.dwLowDateTime; x.HighPart = u0.dwHighDateTime; y.LowPart = u1.dwLowDateTime; y.HighPart = u1.dwHighDateTime;
        printf("file: idle CPU %.1f ms in 1 s\n", (double)((b.QuadPart - a.QuadPart) + (y.QuadPart - x.QuadPart)) / 10000.0);
        check((b.QuadPart - a.QuadPart) + (y.QuadPart - x.QuadPart) < 50 * 10000ull, "file: the idle log threads use no CPU (< 50 ms in 1 s)");
    }
    data = slurp(path, &size);
    for (p = data; p && *p; ) {
        char *e = strchr(p, '\n'); int id, n;
        if (!e) { bad++; break; }
        lines++;
        if (e > p && e[-1] == '\r') crlf++;
        if (sscanf(p, "[T%d] line %d", &id, &n) == 2 && id >= 0 && id < 4) { if (n != next[id]) bad++; next[id] = n + 1; }
        else if (strncmp(p, "[HANG] raw write", 16)) bad++;
        p = e + 1;
    }
    check(lines == 20001 && crlf == 20000, "file: 20001 lines; fprintf lines end in CRLF, the raw WriteFile line in LF (both as before)");
    check(!bad && next[0] == 5000 && next[3] == 5000, "file: every line whole and in order per thread");
    free(data);
    return failures;
}

/* ---- stall ---- */
#define STALL_FMT "[STALL] line %06d of the stall case, nobody reads the log pipe yet............\n"
#define STALL_LEN snprintf(NULL, 0, STALL_FMT, 0)   /* bytes before the LF: the text and the CR text mode adds */
static HANDLE g_stall_read;
static char *g_stall_got; static size_t g_stall_len;
static DWORD WINAPI stall_drain(LPVOID unused)
{
    DWORD n; (void)unused;
    g_stall_got = (char *)malloc(64u << 20);
    while (ReadFile(g_stall_read, g_stall_got + g_stall_len, 65536, &n, NULL) && n) g_stall_len += n;
    return 0;
}
static int case_stall(void)
{
    HANDLE rd, wr, drain; int fd, i, total = 40000, kept = 0, dropped = 0, bad = 0, last = -1, marks = 0;
    DWORD t0, worst = 0; char hang[1024]; char *p;
    CreatePipe(&rd, &wr, NULL, 4096);
    fd = _open_osfhandle((intptr_t)wr, _O_WRONLY | _O_TEXT);
    _dup2(fd, _fileno(stderr)); _close(fd);
    g_stall_read = rd;
    check(ma2_log_async_start() == 1, "stall: the thread starts on a pipe sink");
    t0 = GetTickCount();
    for (i = 0; i < total; i++) {   /* 40000 x 80 bytes = 3.2 MB, three times the ring */
        DWORD s = GetTickCount();
        fprintf(stderr, STALL_FMT, i);
        if (GetTickCount() - s > worst) worst = GetTickCount() - s;
    }
    printf("stall: %d lines in %lu ms, the slowest fprintf %lu ms\n", total, GetTickCount() - t0, worst);
    check(worst < 1000 && GetTickCount() - t0 < 20000, "stall: no fprintf waits for the stalled sink");
    Sleep(5200);
    ma2_log_hang_lines(hang, sizeof hang);
    printf("%s", hang);
    check(strstr(hang, "inside one write for") != NULL, "stall: [HANG] names the open write");
    check(strstr(hang, "the PC's storage is stalled") != NULL, "stall: [HANG] says the storage is stalled after 5 s");
    check(ma2_log_flush(200) == 0, "stall: a bounded flush gives up");
    drain = CreateThread(NULL, 0, stall_drain, NULL, 0, NULL);   /* the disk comes back */
    check(ma2_log_flush(20000) == 1, "stall: flush completes once the sink reads again");
    fprintf(stderr, "[STALL] after\n");
    check(ma2_log_flush(5000) == 1, "stall: later lines flow");
    Sleep(200);
    for (p = g_stall_got; p && p < g_stall_got + g_stall_len; ) {
        char *e = (char *)memchr(p, '\n', g_stall_got + g_stall_len - p); int n;
        if (!e) { bad++; printf("stall: no LF at the end (%d bytes)\n", (int)(g_stall_got + g_stall_len - p)); break; }
        if (sscanf(p, "[STALL] line %d", &n) == 1) {
            if (n <= last || e - p != STALL_LEN) { if (!bad) printf("stall: bad line after %d (%d bytes, want %d)\n", last, (int)(e - p), STALL_LEN); bad++; }
            last = n; kept++;
        } else if (sscanf(p, "[LOG] dropped %d lines", &n) == 1) { dropped += n; marks++; }
        else if (strncmp(p, "[STALL] after", 13)) bad++;
        p = e + 1;
    }
    printf("stall: kept %d, dropped %d in %d marks\n", kept, dropped, marks);    check(!bad, "stall: every kept line whole (CRLF) and in order");
    check(marks >= 1 && kept + dropped == total, "stall: kept + dropped = written, and the gap is marked");
    check(kept * (STALL_LEN + 1) <= (int)(MA2_LOG_RING + MA2_LOG_CHUNK + 4096 + 65536 + 8192), "stall: memory stays bounded (1 MB ring)");
    (void)drain;
    return failures;
}

/* ---- exit ---- */
static int case_exit_child(const char *path)
{
    int i;
    to_file(path);
    if (ma2_log_async_start() != 1) return 1;
    g_ma2_log_test_hold = 1;   /* the writer writes nothing: the exit drain must */
    for (i = 0; i < 3000; i++) fprintf(stderr, "[EXIT] line %04d\n", i);
    fprintf(stderr, "[EXIT] last line, then ExitProcess\n");
    ExitProcess(0);
    return 0;
}
static void case_exit_check(const char *path)
{
    size_t size; char *data = slurp(path, &size), *p; int n = 0, bad = 0, v;
    for (p = data; p && *p; ) {
        char *e = strchr(p, '\n');
        if (!e) { bad++; break; }
        if (sscanf(p, "[EXIT] line %d", &v) == 1) { if (v != n && !bad++) printf("exit: line %d where %d was due\n", v, n); n = v + 1; }
        else if (strncmp(p, "[EXIT] last line", 16) && !bad++) printf("exit: unexpected line %.40s\n", p);
        p = e + 1;
    }
    if (n != 3000 || bad || !data || !strstr(data, "[EXIT] last line, then ExitProcess\r\n")) {
        char keep[MAX_PATH];
        snprintf(keep, sizeof keep, "%s.fail.log", path);
        printf("exit: next due %d, %u bytes; the file is kept as %s\n", n, (unsigned)size, keep);
        CopyFileA(path, keep, FALSE);
    }
    check(n == 3000 && !bad && data && strstr(data, "[EXIT] last line, then ExitProcess\r\n"), "exit: every line written by the exit drain, in order");
    free(data);
}

/* ---- sync / fail ---- */
static int case_direct(const char *path, int fail)
{
    size_t size; char *data;
    HANDLE before;
    to_file(path);
    before = (HANDLE)_get_osfhandle(_fileno(stderr));
    if (fail) g_ma2_log_test_fail = fail; else SetEnvironmentVariableA("RECOMP_LOG_SYNC", "1"), _putenv("RECOMP_LOG_SYNC=1");
    check(ma2_log_async_start() == 0 && !ma2_log_async_on(), "direct: no thread");
    check((HANDLE)_get_osfhandle(_fileno(stderr)) == before && GetFileType(before) == FILE_TYPE_DISK, "direct: stderr untouched");
    check(ma2_log_file_handle() == before && ma2_log_flush(10) == 1, "direct: the file handle is stderr's, flush is a no-op");
    check(fail ? strstr(ma2_log_start_note(), "error") || strstr(ma2_log_start_note(), "could not") : !strcmp(ma2_log_start_note(), "RECOMP_LOG_SYNC is set"),
          "direct: the reason is noted");
    fprintf(stderr, "[DIRECT] straight to the file\n");
    data = slurp(path, &size);
    check(data && !strcmp(data, "[DIRECT] straight to the file\r\n"), "direct: the line is in the file at once");
    free(data);
    {   char hang[512]; ma2_log_hang_lines(hang, sizeof hang);
        check(strstr(hang, "off, direct writes") != NULL, "direct: [HANG] says direct writes"); }
    return failures;
}

static int run_child(const char *self, const char *args)
{
    char cmd[2 * MAX_PATH]; STARTUPINFOA si; PROCESS_INFORMATION pi; DWORD code = 99;
    memset(&si, 0, sizeof si); si.cb = sizeof si; memset(&pi, 0, sizeof pi);
    snprintf(cmd, sizeof cmd, "\"%s\" %s", self, args);
    if (!CreateProcessA(self, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return 98;
    if (WaitForSingleObject(pi.hProcess, 120000) != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 97);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    return (int)code;
}

int main(int argc, char **argv)
{
    char self[MAX_PATH], tmp[MAX_PATH], path[MAX_PATH], args[MAX_PATH + 32];
    int i;
    if (argc >= 3 && !strcmp(argv[1], "file")) return case_file(argv[2]);
    if (argc >= 2 && !strcmp(argv[1], "stall")) return case_stall();
    if (argc >= 3 && !strcmp(argv[1], "exit")) return case_exit_child(argv[2]);
    if (argc >= 3 && !strcmp(argv[1], "sync")) return case_direct(argv[2], 0);
    if (argc >= 4 && !strcmp(argv[1], "fail")) return case_direct(argv[3], atoi(argv[2]));
    GetModuleFileNameA(NULL, self, sizeof self);
    GetTempPathA(sizeof tmp, tmp);
    snprintf(path, sizeof path, "%slog_async_test_%lu.log", tmp, GetCurrentProcessId());
    snprintf(args, sizeof args, "file \"%s\"", path); check(run_child(self, args) == 0, "case file");
    check(run_child(self, "stall") == 0, "case stall");
    snprintf(args, sizeof args, "exit \"%s\"", path); check(run_child(self, args) == 0, "case exit (process ends cleanly)");
    case_exit_check(path);
    snprintf(args, sizeof args, "sync \"%s\"", path); check(run_child(self, args) == 0, "case sync (RECOMP_LOG_SYNC=1)");
    for (i = 1; i <= 5; i++) {
        char what[64];
        snprintf(args, sizeof args, "fail %d \"%s\"", i, path); snprintf(what, sizeof what, "case fail %d (start-up step fails safe)", i);
        check(run_child(self, args) == 0, what);
    }
    DeleteFileA(path);
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
