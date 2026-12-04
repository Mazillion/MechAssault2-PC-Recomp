/* 1.2.4: the run's log is written by its own thread.
 *
 * Up to 1.2.3 stderr was unbuffered and every fprintf(stderr, ...) from any thread was a synchronous WriteFile
 * on the log file, under the CRT's stream lock. On 2026-12-04 the PC's C: drive stopped completing writes for
 * about 40 s; the GPU thread was inside such a write, the game thread waited for its fence, and no frame came for
 * 43 s (work/stall-124/RESULT.md). Now:
 *
 *   any thread --fprintf/WriteFile--> pipe (64 KB) --reader thread--> ring (1 MB) --writer thread--> the log
 *
 * The reader only copies bytes from the pipe into the ring, so the pipe is emptied however slow the disk is and
 * no thread that logs waits for the disk. When the ring is full, whole lines are dropped and counted; once there
 * is room again the ring gets "[LOG] dropped N lines (...)" in their place, so the file shows where the gap is.
 * The writer writes the ring to the real log (the file configure_logging opened, or the file or pipe the launcher
 * gave as stderr): the same bytes as before, CRLF included, since the pipe end has the CRT's text mode.
 *
 * Flushes: ma2_log_flush(ms) waits (bounded) until everything written so far is in the file; the crash filter and
 * every report-helper start call it, so the helper reads the full tail. At process exit (ExitProcess: every
 * thread but the exiting one is already gone) a TLS callback writes what is left itself.
 *
 * Fails safe to 1.2.3: RECOMP_LOG_SYNC=1, a console (RECOMP_CONSOLE=1), no stderr, or any start-up step failing
 * leaves stderr exactly as configure_logging set it (direct writes). */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <io.h>
#include <fcntl.h>

#define MA2_LOG_RING (1u << 20)        /* bytes; a power of two */
#define MA2_LOG_LINE 8192u             /* longest line kept whole (longer ones are cut in pieces) */
#define MA2_LOG_CHUNK (256u * 1024u)   /* largest single WriteFile */

static HANDLE g_log_sink;              /* the real log (a duplicate of stderr's handle before the switch) */
static HANDLE g_log_server;            /* the pipe's read end (overlapped) */
static HANDLE g_log_data;              /* reader -> writer: bytes in the ring (auto-reset) */
static volatile LONG g_log_on;         /* 1 once stderr goes through the pipe */
static char g_log_ring[MA2_LOG_RING];
static volatile LONG64 g_log_head;     /* bytes put in the ring (reader) */
static volatile LONG64 g_log_tail;     /* bytes written to the log (writer) */
static volatile LONG64 g_log_inflight; /* writer: end of the chunk inside WriteFile, 0 when idle */
static volatile LONG g_log_write_since;    /* tick the current WriteFile started (|1), 0 when idle */
static volatile LONG g_log_pending_since;  /* tick the ring last went from empty to not empty (|1), 0 when empty */
static volatile LONG g_log_dropped_pending, g_log_dropped_total, g_log_marks;
static volatile LONG g_log_reader_idle;    /* the reader's read is pending on an empty pipe */
static OVERLAPPED g_log_ov;
static char g_log_rbuf[65536];
static char g_log_line[MA2_LOG_LINE];
static DWORD g_log_line_len;
static char g_log_note[160];           /* why the writer thread is off (printed by the caller) */
/* Tests (tests/game/log_async_test.c) only: hold the writer, or make start-up step N fail. */
volatile LONG g_ma2_log_test_hold;
int g_ma2_log_test_fail;

static LONG log_tick(void) { return (LONG)(GetTickCount() | 1u); }

static void log_ring_put(const char *p, DWORD n)
{
    LONG64 head = g_log_head;
    DWORD off = (DWORD)(head & (MA2_LOG_RING - 1)), first = MA2_LOG_RING - off;
    if (first > n) first = n;
    memcpy(g_log_ring + off, p, first);
    if (n > first) memcpy(g_log_ring, p + first, n - first);
    if (head == g_log_tail) InterlockedExchange(&g_log_pending_since, log_tick());
    InterlockedExchange64(&g_log_head, head + n);
    SetEvent(g_log_data);
}

static int log_mark_text(char *out, size_t size, LONG lines)
{
    return snprintf(out, size, "[LOG] dropped %ld lines (the disk did not take the log fast enough)\r\n", (long)lines);
}

/* One line (or a piece of an overlong one) into the ring, or dropped and counted when it does not fit. */
static void log_commit(const char *p, DWORD n)
{
    char mark[128];
    int m = 0;
    LONG64 room = (LONG64)MA2_LOG_RING - (g_log_head - g_log_tail);
    if (!n) return;
    if (g_log_dropped_pending) m = log_mark_text(mark, sizeof mark, g_log_dropped_pending);
    if (room >= (LONG64)m + n) {
        if (m) { log_ring_put(mark, (DWORD)m); InterlockedExchange(&g_log_dropped_pending, 0); InterlockedIncrement(&g_log_marks); }
        log_ring_put(p, n);
    } else {
        InterlockedIncrement(&g_log_dropped_pending);
        InterlockedIncrement(&g_log_dropped_total);
    }
}

/* Bytes from the pipe: split at '\n' so only whole lines are kept or dropped. */
static void log_take(const char *p, DWORD n)
{
    while (n) {
        const char *nl = (const char *)memchr(p, '\n', n);
        DWORD seg = nl ? (DWORD)(nl - p) + 1 : n;
        if (!g_log_line_len && nl) log_commit(p, seg);
        else {
            DWORD room = MA2_LOG_LINE - g_log_line_len, c = seg < room ? seg : room;
            memcpy(g_log_line + g_log_line_len, p, c); g_log_line_len += c;
            if (c < seg) { log_commit(g_log_line, g_log_line_len); g_log_line_len = 0; seg = c; }
            else if (nl) { log_commit(g_log_line, g_log_line_len); g_log_line_len = 0; }
        }
        p += seg; n -= seg;
    }
}

static DWORD WINAPI log_reader(LPVOID unused)
{
    (void)unused;
    for (;;) {
        DWORD n = 0;
        ResetEvent(g_log_ov.hEvent);
        if (!ReadFile(g_log_server, g_log_rbuf, sizeof g_log_rbuf, &n, &g_log_ov)) {
            if (GetLastError() != ERROR_IO_PENDING) break;
            /* the pipe is empty: a line without its '\n' yet goes in as it is, then wait */
            if (g_log_line_len) { log_commit(g_log_line, g_log_line_len); g_log_line_len = 0; }
            InterlockedExchange(&g_log_reader_idle, 1);
            if (!GetOverlappedResult(g_log_server, &g_log_ov, &n, TRUE)) break;
            InterlockedExchange(&g_log_reader_idle, 0);
        }
        log_take(g_log_rbuf, n);
    }
    InterlockedExchange(&g_log_reader_idle, 0);
    return 0;
}

static DWORD WINAPI log_writer(LPVOID unused)
{
    (void)unused;
    for (;;) {
        LONG64 head = g_log_head, tail = g_log_tail;
        DWORD off, n, wrote = 0;
        if (head == tail || g_ma2_log_test_hold) { WaitForSingleObject(g_log_data, g_ma2_log_test_hold ? 5 : INFINITE); continue; }
        off = (DWORD)(tail & (MA2_LOG_RING - 1));
        n = MA2_LOG_RING - off;
        if ((LONG64)n > head - tail) n = (DWORD)(head - tail);
        if (n > MA2_LOG_CHUNK) n = MA2_LOG_CHUNK;
        InterlockedExchange64(&g_log_inflight, tail + n);
        InterlockedExchange(&g_log_write_since, log_tick());
        if (!WriteFile(g_log_sink, g_log_ring + off, n, &wrote, NULL) || !wrote) wrote = n;   /* a failed write loses its bytes, as before */
        if (tail + wrote == g_log_head) InterlockedExchange(&g_log_pending_since, 0);
        InterlockedExchange64(&g_log_tail, tail + wrote);
        if (g_log_tail != g_log_head && !g_log_pending_since) InterlockedExchange(&g_log_pending_since, log_tick());
        InterlockedExchange(&g_log_write_since, 0);
        InterlockedExchange64(&g_log_inflight, 0);
    }
}

/* 1 = everything written to stderr before the call is in the log. */
static int log_drained(void)
{
    /* the reader is waiting on an empty pipe (its read has not completed) and has put every byte in the ring */
    if (!g_log_reader_idle || HasOverlappedIoCompleted(&g_log_ov)) return 0;
    return g_log_head == g_log_tail && !g_log_inflight;
}

int ma2_log_flush(DWORD max_ms)
{
    DWORD t0 = GetTickCount();
    if (!g_log_on) return 1;
    for (;;) {
        if (log_drained()) return 1;
        if (GetTickCount() - t0 >= max_ms) return 0;
        Sleep(2);
    }
}

/* The handle that reaches this run's log file: the writer's when the thread is on, else stderr's own. */
HANDLE ma2_log_file_handle(void)
{
    return g_log_on ? g_log_sink : (HANDLE)_get_osfhandle(_fileno(stderr));
}

int ma2_log_async_on(void) { return g_log_on != 0; }

/* Lines for the [HANG] report: what the log writer is doing, so a disk stall names itself. */
int ma2_log_hang_lines(char *out, int cap)
{
    DWORD now = GetTickCount();
    LONG since = g_log_write_since, pending = g_log_pending_since;
    LONG64 waiting = g_log_head - g_log_tail;
    int n;
    if (!g_log_on) return snprintf(out, cap, "[HANG] log writer: off, direct writes (%s)\n", g_log_note[0] ? g_log_note : "not started");
    if (since) n = snprintf(out, cap, "[HANG] log writer: inside one write for %lu ms; %lld bytes waiting, the oldest for %lu ms; %ld lines dropped so far\n",
                            (unsigned long)(now - (DWORD)since), (long long)waiting, pending ? (unsigned long)(now - (DWORD)pending) : 0ul, (long)g_log_dropped_total);
    else n = snprintf(out, cap, "[HANG] log writer: idle; %lld bytes waiting; %ld lines dropped so far\n", (long long)waiting, (long)g_log_dropped_total);
    if (since && now - (DWORD)since >= 5000 && n > 0 && n < cap)
        n += snprintf(out + n, cap - n, "[HANG] the log disk has not completed a write for %lu s: the PC's storage is stalled, not the game\n",
                      (unsigned long)((now - (DWORD)since) / 1000));
    return n;
}

/* Process exit: ExitProcess has ended every other thread, so write what is left here, in order: the ring
 * (from the end of a write that was in progress), the drop note, the reader's unprocessed read, the open line. */
static void log_exit_drain(void)
{
    LONG64 tail, head;
    DWORD wrote;
    if (!g_log_on) return;
    g_log_on = 0;
    tail = g_log_inflight ? g_log_inflight : g_log_tail;
    head = g_log_head;
    while (head > tail) {
        DWORD off = (DWORD)(tail & (MA2_LOG_RING - 1)), n = MA2_LOG_RING - off;
        if ((LONG64)n > head - tail) n = (DWORD)(head - tail);
        if (!WriteFile(g_log_sink, g_log_ring + off, n, &wrote, NULL) || !wrote) break;
        tail += wrote;
    }
    if (g_log_dropped_pending) {
        char mark[128];
        int m = log_mark_text(mark, sizeof mark, g_log_dropped_pending);
        WriteFile(g_log_sink, mark, (DWORD)m, &wrote, NULL);
        g_log_dropped_pending = 0;
    }
    if (g_log_line_len) WriteFile(g_log_sink, g_log_line, g_log_line_len, &wrote, NULL);
    if (g_log_reader_idle && g_log_ov.hEvent && HasOverlappedIoCompleted(&g_log_ov) && g_log_ov.Internal == 0 && g_log_ov.InternalHigh)
        WriteFile(g_log_sink, g_log_rbuf, (DWORD)g_log_ov.InternalHigh, &wrote, NULL);
    {   /* what the reader never got to: a line written just before ExitProcess */
        OVERLAPPED ov;
        DWORD avail = 0, n = 0;
        memset(&ov, 0, sizeof ov);
        ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
        while (ov.hEvent && PeekNamedPipe(g_log_server, NULL, 0, NULL, &avail, NULL) && avail) {
            ResetEvent(ov.hEvent);
            if (!ReadFile(g_log_server, g_log_rbuf, avail < sizeof g_log_rbuf ? avail : sizeof g_log_rbuf, &n, &ov) &&
                (GetLastError() != ERROR_IO_PENDING || !GetOverlappedResult(g_log_server, &ov, &n, TRUE))) break;
            if (!n || !WriteFile(g_log_sink, g_log_rbuf, n, &wrote, NULL)) break;
        }
        if (ov.hEvent) CloseHandle(ov.hEvent);
    }
}

static void NTAPI log_tls_callback(PVOID module, DWORD reason, PVOID reserved)
{
    (void)module; (void)reserved;
    if (reason == DLL_PROCESS_DETACH) log_exit_drain();
}
#pragma comment(linker, "/INCLUDE:_tls_used")
#pragma comment(linker, "/INCLUDE:ma2_log_tls_entry")
#pragma const_seg(".CRT$XLM")
#ifdef __cplusplus
extern "C"
#endif
const PIMAGE_TLS_CALLBACK ma2_log_tls_entry = log_tls_callback;
#pragma const_seg()

static void log_atexit(void) { ma2_log_flush(5000); }

static int log_fail(int step) { return g_ma2_log_test_fail == step; }

/* Call once, at the end of configure_logging (stderr already points where it should). Returns 1 when the thread
 * writes the log; 0 = direct writes, as up to 1.2.3 (ma2_log_start_note() says why when it is not the default). */
int ma2_log_async_start(void)
{
    HANDLE cur = (HANDLE)_get_osfhandle(_fileno(stderr)), client = INVALID_HANDLE_VALUE, th[2] = {0};
    const char *sync = getenv("RECOMP_LOG_SYNC");
    wchar_t name[96];
    DWORD type;
    int fd = -1, i;
    g_log_note[0] = 0;
    if (sync && *sync && *sync != '0') { snprintf(g_log_note, sizeof g_log_note, "RECOMP_LOG_SYNC is set"); return 0; }
    if (cur == INVALID_HANDLE_VALUE || !cur) { snprintf(g_log_note, sizeof g_log_note, "no stderr"); return 0; }
    type = GetFileType(cur);
    if (type != FILE_TYPE_DISK && type != FILE_TYPE_PIPE) { snprintf(g_log_note, sizeof g_log_note, "stderr is a console or device"); return 0; }
    if (log_fail(1) || !DuplicateHandle(GetCurrentProcess(), cur, GetCurrentProcess(), &g_log_sink, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        g_log_sink = NULL; snprintf(g_log_note, sizeof g_log_note, "could not copy the stderr handle (error %lu)", GetLastError()); return 0;
    }
    _snwprintf(name, sizeof name / sizeof *name - 1, L"\\\\.\\pipe\\ma2-log-%lu-%lu-%p", GetCurrentProcessId(), GetTickCount(), (void *)&name);
    name[sizeof name / sizeof *name - 1] = 0;
    g_log_server = log_fail(2) ? INVALID_HANDLE_VALUE :
        CreateNamedPipeW(name, PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                         PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 0, 65536, 0, NULL);
    if (g_log_server != INVALID_HANDLE_VALUE)
        client = CreateFileW(name, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    g_log_data = CreateEventW(NULL, FALSE, FALSE, NULL);
    g_log_ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (g_log_server == INVALID_HANDLE_VALUE || client == INVALID_HANDLE_VALUE || !g_log_data || !g_log_ov.hEvent) {
        snprintf(g_log_note, sizeof g_log_note, "could not make the log pipe (error %lu)", GetLastError());
        goto undo;
    }
    th[0] = log_fail(3) ? NULL : CreateThread(NULL, 64 * 1024, log_reader, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    th[1] = th[0] && !log_fail(4) ? CreateThread(NULL, 64 * 1024, log_writer, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL) : NULL;
    if (!th[0] || !th[1]) {
        snprintf(g_log_note, sizeof g_log_note, "the log threads could not start (error %lu)", GetLastError());
        /* a reader without its writer stays blocked on the pipe and touches nothing: harmless */
        goto undo;
    }
    SetThreadPriority(th[0], THREAD_PRIORITY_ABOVE_NORMAL);
    fd = log_fail(5) ? -1 : _open_osfhandle((intptr_t)client, _O_WRONLY | _O_TEXT);
    if (fd < 0) { snprintf(g_log_note, sizeof g_log_note, "could not open the log pipe as stderr"); goto undo; }
    client = INVALID_HANDLE_VALUE;   /* fd owns it now */
    fflush(stderr);
    g_log_on = 1;                    /* before the switch: a line written right after it is drained at exit */
    if (_dup2(fd, _fileno(stderr)) != 0) {
        g_log_on = 0;
        _close(fd);
        snprintf(g_log_note, sizeof g_log_note, "could not point stderr at the log pipe");
        goto undo_threads;
    }
    _close(fd);
    /* Code that writes to GetStdHandle(STD_ERROR_HANDLE) (bot debug lines) reached the log only when the launcher
     * gave stderr; that handle was just closed by _dup2, so point it at the pipe. Otherwise leave it alone. */
    if (GetStdHandle(STD_ERROR_HANDLE) == cur) SetStdHandle(STD_ERROR_HANDLE, (HANDLE)_get_osfhandle(_fileno(stderr)));
    for (i = 0; i < 2; i++) CloseHandle(th[i]);
    atexit(log_atexit);
    return 1;
undo:
    if (client != INVALID_HANDLE_VALUE) CloseHandle(client);
undo_threads:
    /* threads that started stay blocked on events nobody sets; the handles they wait on stay open */
    for (i = 0; i < 2; i++) if (th[i]) CloseHandle(th[i]);
    if (!th[0]) {
        if (g_log_server != INVALID_HANDLE_VALUE && g_log_server) CloseHandle(g_log_server);
        if (g_log_data) CloseHandle(g_log_data);
        if (g_log_ov.hEvent) CloseHandle(g_log_ov.hEvent);
        g_log_server = NULL; g_log_data = NULL; g_log_ov.hEvent = NULL;
    }
    if (g_log_sink) CloseHandle(g_log_sink);
    g_log_sink = NULL;
    return 0;
}

/* Why the writer thread is off, or "" when it is on or off by default (a console). */
const char *ma2_log_start_note(void) { return g_log_note; }
