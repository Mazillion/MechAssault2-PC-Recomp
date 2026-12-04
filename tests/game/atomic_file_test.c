/* Host files written whole (task/atomic-writes): platform/atomic_file.h and the pc_settings.ini transaction in
 * game/src/pc_storage.c (ma2_pc_ini_begin / put / end, ma2_pc_ini_whole, ma2_pc_ini_repair).
 *
 *   A  atomic_file_write: new file, replace, and a failed write / flush / rename (ATOMIC_FILE_FAULT) keeps the old file and
 *      leaves no temporary file.
 *   B  the ini transaction: one batch is one replace, the bytes are what WritePrivateProfileString writes in place, the
 *      last good copy (.ma2bak) follows, a key that cannot be written (disk full, injected) keeps the whole old file.
 *   C  crash during a settings save: a child process saves 300 keys in a loop and is killed at a random moment; the file
 *      must read whole and every key must come from the same save. The same with the old in-place writes shows the damage.
 *   D  read after damage: a zero-filled or empty pc_settings.ini is restored from .ma2bak, or removed and recreated from the
 *      packaged defaults; a whole or absent file is left alone (also through ma2_pc_settings_path).
 *   E  the generated bot graph (BotNav gen_*.map, bots/ma2_bot_nav.c ma2_nav_save_text): written whole through a temp,
 *      the old file stays when the folder refuses the write, and the closing [Quadrants] the cache loader requires is last.
 *
 * pc_storage.c is included so the faults can be injected. Runs in a scratch folder under %TEMP%.
 * build: tests/game/run_tests.py (or cl /O1 /W3 /I kit\source\game\src /I kit\source\runtime\src tests\game\atomic_file_test.c
 *        user32.lib shell32.lib ole32.lib) */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fault;                              /* atomic_file.h stage to fail: 1 write, 2 flush, 3 rename */
static int g_ini_write_fail_at = -1;             /* WritePrivateProfileStringA call number that fails (disk full) */
static int g_ini_writes;
#define ATOMIC_FILE_FAULT(stage) (g_fault == (stage))
static BOOL test_WritePrivateProfileStringA(LPCSTR section, LPCSTR key, LPCSTR value, LPCSTR file)
{
    if (g_ini_writes++ == g_ini_write_fail_at) { SetLastError(ERROR_DISK_FULL); return FALSE; }
    return WritePrivateProfileStringA(section, key, value, file);
}
#define WritePrivateProfileStringA test_WritePrivateProfileStringA
#include "pc_storage.c"
#undef WritePrivateProfileStringA
#include "bots/ma2_bot_api.h"

const char *xbox_log_path(const char *path, char *out, size_t size) { (void)out; (void)size; return path; }
const char *xbox_log_pathw(const wchar_t *path, char *out, size_t size) { (void)path; snprintf(out, size, "(path)"); return out; }
void xbox_log_redact(char *text, size_t size) { (void)text; (void)size; }
void xbox_path_init(const char *a, const char *b) { (void)a; (void)b; }
/* bots/ma2_bot_nav.c's ties to the game (frame-hitch notes, cache diagnostics) */
int nv2a_hitch_enabled(void) { return 0; }
void nv2a_hitch_note(const char *what, double ms) { (void)what; (void)ms; }
void navcache_cell_probe(float x, float z) { (void)x; (void)z; }

static unsigned checks, failures;
static void check(int ok, const char *name) { checks++; if (!ok) { failures++; printf("FAIL %s\n", name); } }

static char dir[MAX_PATH];
static wchar_t wdir[MAX_PATH];

static long file_bytes(const char *path, char *out, long cap)
{
    FILE *f = fopen(path, "rb"); long n;
    if (!f) return -1;
    n = (long)fread(out, 1, cap, f); fclose(f);
    return n;
}
static int same_file(const char *a, const char *b)
{
    static char x[1 << 16], y[1 << 16];
    long n = file_bytes(a, x, sizeof x), m = file_bytes(b, y, sizeof y);
    return n >= 0 && n == m && !memcmp(x, y, n);
}
static void put_text(const char *path, const char *text, long size)
{
    FILE *f = fopen(path, "wb"); fwrite(text, 1, size, f); fclose(f);
}
/* Temporary files left in the scratch folder (<name>.<pid>.tmp). */
static int temps_left(void)
{
    WIN32_FIND_DATAA e; char pattern[MAX_PATH]; int n = 0; HANDLE h;
    snprintf(pattern, sizeof pattern, "%s\\*.tmp", dir);
    h = FindFirstFileA(pattern, &e);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do n++; while (FindNextFileA(h, &e));
    FindClose(h);
    return n;
}

/* ---------------- A ---------------- */
static void part_a(void)
{
    wchar_t path[MAX_PATH]; char narrow[MAX_PATH], text[64];
    _snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%s\\a.bin", wdir);
    snprintf(narrow, sizeof narrow, "%s\\a.bin", dir);
    check(atomic_file_write(path, "first", 5) && file_bytes(narrow, text, sizeof text) == 5 && !memcmp(text, "first", 5),
          "A new file written");
    check(atomic_file_write(path, "second!", 7) && file_bytes(narrow, text, sizeof text) == 7 && !memcmp(text, "second!", 7),
          "A file replaced");
    for (g_fault = 1; g_fault <= 3; g_fault++) {
        char name[64];
        SetLastError(0);
        int ok = atomic_file_write(path, "third-version", 13);
        DWORD error = GetLastError();
        snprintf(name, sizeof name, "A fault %d: write reports failure with an error", g_fault);
        check(!ok && error != 0, name);
        snprintf(name, sizeof name, "A fault %d: the old file is intact", g_fault);
        check(file_bytes(narrow, text, sizeof text) == 7 && !memcmp(text, "second!", 7), name);
        snprintf(name, sizeof name, "A fault %d: no temporary file left", g_fault);
        check(temps_left() == 0, name);
    }
    g_fault = 0;
    {   /* a 40 MB file goes through the multi-piece write */
        size_t big = 40u << 20; char *data = (char *)malloc(big); LARGE_INTEGER size; WIN32_FILE_ATTRIBUTE_DATA info;
        memset(data, 0x5A, big);
        check(atomic_file_write(path, data, big) && GetFileAttributesExW(path, GetFileExInfoStandard, &info) &&
              info.nFileSizeLow == (DWORD)big, "A 40 MB file written whole");
        (void)size; free(data);
    }
    DeleteFileW(path);
}

/* ---------------- B ---------------- */
static const char defaults_text[] =
    "; MechAssault 2 settings\r\n[Display]\r\nWindowWidth=1280\r\nWindowHeight=720\r\nFullscreen=0\r\n\r\n[Input]\r\nKeyboard=1\r\n";

static void part_b(void)
{
    char ini[MAX_PATH], ref[MAX_PATH], bak[MAX_PATH], before[MAX_PATH];
    int ok;
    snprintf(ini, sizeof ini, "%s\\b.ini", dir);
    snprintf(ref, sizeof ref, "%s\\b-ref.ini", dir);
    snprintf(bak, sizeof bak, "%s\\b.ini.ma2bak", dir);
    snprintf(before, sizeof before, "%s\\b-before.ini", dir);
    put_text(ini, defaults_text, (long)strlen(defaults_text));
    put_text(ref, defaults_text, (long)strlen(defaults_text));

    /* one batch = the same bytes as the in-place writes */
    ma2_pc_ini_begin(ini);
    ma2_pc_ini_put(ini, "Display", "WindowWidth", "2560");
    ma2_pc_ini_put(ini, "Display", "RenderScale", NULL);          /* delete a key that is not there */
    ma2_pc_ini_begin(ini);                                        /* nested (ma2_pc_ini_batch inside save_settings) */
    ma2_pc_ini_put(ini, "Bots", "Red", "3");
    ok = ma2_pc_ini_end(ini);
    check(ok, "B nested end reports success");
    {   char now[512]; long n = file_bytes(ini, now, sizeof now);
        check(n == (long)strlen(defaults_text) && !memcmp(now, defaults_text, n), "B nothing reaches the file before the outer end"); }
    ma2_pc_ini_put(ini, "Input", "Keyboard", "0");
    ok = ma2_pc_ini_end(ini);
    WritePrivateProfileStringA("Display", "WindowWidth", "2560", ref);
    WritePrivateProfileStringA("Display", "RenderScale", NULL, ref);
    WritePrivateProfileStringA("Bots", "Red", "3", ref);
    WritePrivateProfileStringA("Input", "Keyboard", "0", ref);
    check(ok && same_file(ini, ref), "B batch: the file is byte for byte what in-place writes give");
    check(same_file(ini, bak), "B the last good copy (.ma2bak) follows the file");
    check(temps_left() == 0, "B no temporary file left");

    /* a single put outside a batch */
    check(ma2_pc_ini_put(ini, "Display", "Fullscreen", "1") && GetPrivateProfileIntA("Display", "Fullscreen", 9, ini) == 1,
          "B single put written");
    WritePrivateProfileStringA("Display", "Fullscreen", "1", ref);

    /* disk full on the third key of a batch: none of the batch reaches the file */
    CopyFileA(ini, before, FALSE);
    g_ini_writes = 0; g_ini_write_fail_at = 2;
    ma2_pc_ini_begin(ini);
    ma2_pc_ini_put(ini, "Display", "WindowWidth", "111");
    ma2_pc_ini_put(ini, "Display", "WindowHeight", "222");
    check(!ma2_pc_ini_put(ini, "Display", "Fullscreen", "0"), "B disk full: the failing put reports it");
    ma2_pc_ini_put(ini, "Input", "Keyboard", "1");
    ok = ma2_pc_ini_end(ini);
    g_ini_write_fail_at = -1;
    check(!ok && GetLastError() == ERROR_DISK_FULL, "B disk full: end reports failure (ERROR_DISK_FULL)");
    check(same_file(ini, before), "B disk full: the file keeps every old setting");
    check(temps_left() == 0, "B disk full: no temporary file left");

    /* flush or rename failing: the file is unchanged */
    for (g_fault = 2; g_fault <= 3; g_fault++) {
        check(!ma2_pc_ini_put(ini, "Display", "WindowWidth", "333") && same_file(ini, before),
              g_fault == 2 ? "B flush failure: file unchanged" : "B rename failure: file unchanged");
    }
    g_fault = 0;
    check(temps_left() == 0, "B faults: no temporary file left");

    /* a new file (no ini yet) is created by the first batch */
    DeleteFileA(ref);
    check(ma2_pc_ini_put(ref, "Display", "VSync", "1") && GetPrivateProfileIntA("Display", "VSync", 0, ref) == 1,
          "B a missing ini is created");
    DeleteFileA(ref); DeleteFileA(before);
    {   char refbak[MAX_PATH]; snprintf(refbak, sizeof refbak, "%s.ma2bak", ref); DeleteFileA(refbak); }
}

/* ---------------- C ---------------- */
#define C_KEYS 300
static int child(const char *ini, int atomic)
{
    for (int round = 1;; round++) {
        char value[16];
        snprintf(value, sizeof value, "%d", round);
        if (atomic) ma2_pc_ini_begin(ini);
        for (int k = 0; k < C_KEYS; k++) {
            char key[16]; snprintf(key, sizeof key, "Key%03d", k);
            if (atomic) ma2_pc_ini_put(ini, "Bindings", key, value);
            else WritePrivateProfileStringA("Bindings", key, value, ini);
        }
        if (atomic) ma2_pc_ini_end(ini);
    }
}
/* 1 = whole and from one save, 0 = whole but keys from different saves, -1 = damaged */
static int ini_consistent(const char *ini, int *round_out)
{
    wchar_t w[MAX_PATH]; int first = -2;
    MultiByteToWideChar(CP_ACP, 0, ini, -1, w, MAX_PATH);
    if (ma2_pc_ini_whole(w) != 1) return -1;
    for (int k = 0; k < C_KEYS; k++) {
        char key[16]; snprintf(key, sizeof key, "Key%03d", k);
        int v = (int)GetPrivateProfileIntA("Bindings", key, -1, ini);
        if (v < 0) return -1;
        if (first == -2) first = v; else if (v != first) return 0;
    }
    if (round_out) *round_out = first;
    return 1;
}
static void part_c(const char *self)
{
    for (int atomic = 1; atomic >= 0; atomic--) {
        char ini[MAX_PATH], cmd[MAX_PATH * 3];
        int whole = 0, mixed = 0, damaged = 0, newer = 0, rounds = 16;
        DWORD window = 2500;   /* kill within 40 ms .. window; widened below on a slow (loaded) machine */
        snprintf(ini, sizeof ini, "%s\\c%d.ini", dir, atomic);
        for (int r = 0; r < rounds; r++) {
            STARTUPINFOA si; PROCESS_INFORMATION pi; int round = 0, state;
            DWORD t0 = GetTickCount();
            put_text(ini, defaults_text, (long)strlen(defaults_text));
            {   /* a first whole save, so a kill before the first commit still has keys to compare */
                ma2_pc_ini_begin(ini);
                for (int k = 0; k < C_KEYS; k++) { char key[16]; snprintf(key, sizeof key, "Key%03d", k); ma2_pc_ini_put(ini, "Bindings", key, "0"); }
                ma2_pc_ini_end(ini);
            }
            if (r == 0 && (GetTickCount() - t0) * 3 > window)   /* one save took this long here: leave room for saves */
                window = (GetTickCount() - t0) * 3;           /* to complete between kills (the check below) */
            memset(&si, 0, sizeof si); si.cb = sizeof si;
            snprintf(cmd, sizeof cmd, "\"%s\" child \"%s\" %d", self, ini, atomic);
            if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
                check(0, "C child starts"); return;
            }
            Sleep(40 + rand() % window);
            TerminateProcess(pi.hProcess, 9);                         /* this test's own child only */
            WaitForSingleObject(pi.hProcess, 5000);
            CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
            state = ini_consistent(ini, &round);
            if (state == 1) { whole++; if (round > 0) newer++; }
            else if (state == 0) mixed++;
            else damaged++;
            {   char pattern[MAX_PATH]; WIN32_FIND_DATAA e; HANDLE h;  /* a killed save leaves its temp: remove it */
                snprintf(pattern, sizeof pattern, "%s\\c%d.ini.*.tmp", dir, atomic);
                h = FindFirstFileA(pattern, &e);
                if (h != INVALID_HANDLE_VALUE) {
                    do { char p[MAX_PATH]; snprintf(p, sizeof p, "%s\\%s", dir, e.cFileName); DeleteFileA(p); } while (FindNextFileA(h, &e));
                    FindClose(h);
                }
            }
        }
        printf("C %s: %d kills (within %lu ms): %d whole from one save (%d of them a newer save), %d mixed saves, %d damaged\n",
               atomic ? "atomic" : "in place (before)", rounds, (unsigned long)(40 + window), whole, newer, mixed, damaged);
        if (atomic) {
            check(whole == rounds, "C atomic: every kill leaves a whole file from one save");
            check(newer > 0, "C atomic: saves did complete between kills");
        }
        {   char p[MAX_PATH]; DeleteFileA(ini); snprintf(p, sizeof p, "%s.ma2bak", ini); DeleteFileA(p); }
    }
}

/* ---------------- D ---------------- */
static void part_d(void)
{
    char ini[MAX_PATH], bak[MAX_PATH], aside[MAX_PATH], defaults[MAX_PATH], got[MAX_PATH], zeros[4096];
    wchar_t w[MAX_PATH];
    snprintf(ini, sizeof ini, "%s\\d.ini", dir);
    snprintf(bak, sizeof bak, "%s\\d.ini.ma2bak", dir);
    snprintf(aside, sizeof aside, "%s\\d.ini.damaged", dir);
    snprintf(defaults, sizeof defaults, "%s\\d-defaults.ini", dir);
    MultiByteToWideChar(CP_ACP, 0, ini, -1, w, MAX_PATH);
    memset(zeros, 0, sizeof zeros);

    check(ma2_pc_ini_whole(w) == -1 && !ma2_pc_ini_repair(ini), "D absent: left alone");
    put_text(ini, defaults_text, (long)strlen(defaults_text));
    check(ma2_pc_ini_whole(w) == 1 && !ma2_pc_ini_repair(ini) && GetPrivateProfileIntA("Display", "WindowWidth", 0, ini) == 1280,
          "D whole: left alone");
    put_text(ini, "\xEF\xBB\xBF[Display]\r\nVSync=1\r\n", 21);
    check(ma2_pc_ini_whole(w) == 1, "D UTF-8 BOM before the first section: whole");
    put_text(ini, "\xFF\xFE[\0D\0]\0", 8);
    check(ma2_pc_ini_whole(w) == 1, "D UTF-16 file: whole");

    /* zero-filled (power cut after an unflushed in-place write) with a good copy */
    ma2_pc_ini_put(ini, "Display", "WindowWidth", "1");          /* creates a good .ma2bak */
    put_text(ini, defaults_text, (long)strlen(defaults_text));
    ma2_pc_ini_put(ini, "Display", "WindowWidth", "1920");
    put_text(ini, zeros, sizeof zeros);
    check(ma2_pc_ini_whole(w) == 0, "D zero-filled: damaged");
    check(ma2_pc_ini_repair(ini) && GetPrivateProfileIntA("Display", "WindowWidth", 0, ini) == 1920,
          "D zero-filled: restored from the last good copy");
    check(GetFileAttributesA(aside) != INVALID_FILE_ATTRIBUTES, "D the damaged file is kept aside");
    put_text(ini, "", 0);
    check(ma2_pc_ini_whole(w) == 0 && ma2_pc_ini_repair(ini) && GetPrivateProfileIntA("Display", "WindowWidth", 0, ini) == 1920,
          "D empty file: restored from the last good copy");
    put_text(ini, "WindowWidth=7\r\nVSync=1\r\n", 24);
    check(ma2_pc_ini_whole(w) == 0, "D text without a section: damaged");

    /* no good copy: removed, and ma2_pc_settings_path recreates it from the packaged defaults */
    DeleteFileA(bak);
    put_text(ini, zeros, 100);
    check(ma2_pc_ini_repair(ini) && GetFileAttributesA(ini) == INVALID_FILE_ATTRIBUTES, "D no good copy: the damaged file is removed");
    put_text(defaults, defaults_text, (long)strlen(defaults_text));
    put_text(ini, zeros, 100);
    _putenv_s("RECOMP_PC_SETTINGS_INI", ini);              /* getenv: the CRT environment */
    _putenv_s("RECOMP_FIRSTRUN_TEST", "1");
    _putenv_s("RECOMP_FIRSTRUN_HW", "vram=2048,ram=8192,cpus=8,battery=0,disk=ssd");
    check(ma2_pc_settings_path(defaults, got, sizeof got) && !strcmp(got, ini) &&
          GetPrivateProfileIntA("Display", "WindowHeight", 0, ini) > 0 && ma2_pc_ini_whole(w) == 1,
          "D through ma2_pc_settings_path: a damaged file with no copy is created again from the defaults");
    _putenv_s("RECOMP_PC_SETTINGS_INI", "");
    _putenv_s("RECOMP_FIRSTRUN_TEST", "");
    _putenv_s("RECOMP_FIRSTRUN_HW", "");
    DeleteFileA(ini); DeleteFileA(bak); DeleteFileA(aside); DeleteFileA(defaults);
}

/* ---------------- E ---------------- */
static void part_e(void)
{
    static const char graph[] =
        "[Params]\r\nNodes:\t  = 3\r\nQuadrants: = 0\r\n\r\n[Nodes]\r\n"
        " = 1 4 0 0.0 0.0 0.0 1 0\r\n = 2\r\n"
        " = 2 4 0 10.0 0.0 0.0 2 0\r\n = 1\r\n = 3\r\n"
        " = 3 4 0 20.0 0.0 0.0 1 0\r\n = 2\r\n\r\n[Quadrants]\r\n";
    wchar_t path[MAX_PATH]; char narrow[MAX_PATH], text[4096], before[4096];
    long n, m;
    Ma2Nav *nav = ma2_nav_load_text(graph, sizeof graph - 1), *again;
    _snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%s\\gen_00000000.map", wdir);
    snprintf(narrow, sizeof narrow, "%s\\gen_00000000.map", dir);
    check(nav && ma2_nav_node_count(nav) == 3, "E graph parsed");
    check(nav && ma2_nav_save_text(nav, path), "E graph saved");
    n = file_bytes(narrow, text, sizeof text - 1);
    if (n < 0) n = 0;
    text[n] = 0;
    again = ma2_nav_load_text(text, (size_t)n);
    check(again && ma2_nav_node_count(again) == 3, "E saved graph loads back whole");
    check(n > 15 && strstr(text, "\n[Quadrants]") && !strcmp(text + n - 13, "[Quadrants]\r\n"), "E [Quadrants] closes the file");
    check(temps_left() == 0, "E no temporary file left");
    {   /* a cut-short copy (as an older build could leave) lacks the closing [Quadrants] the loader checks */
        char cut[4096]; memcpy(cut, text, n / 2); cut[n / 2] = 0;
        check(!strstr(cut, "\n[Quadrants]"), "E a file cut short lacks [Quadrants]");
    }
    /* the file is read-only: the save fails and the old graph stays */
    memcpy(before, text, n); m = n;
    SetFileAttributesA(narrow, FILE_ATTRIBUTE_READONLY);
    check(!ma2_nav_save_text(nav, path), "E save over a read-only file reports failure");
    n = file_bytes(narrow, text, sizeof text);
    check(n == m && !memcmp(text, before, n) && temps_left() == 0, "E read-only: the old graph is intact, no temporary file");
    SetFileAttributesA(narrow, FILE_ATTRIBUTE_NORMAL);
    DeleteFileA(narrow);
    if (nav) ma2_nav_free(nav);
    if (again) ma2_nav_free(again);
}

int main(int argc, char **argv)
{
    char temp[MAX_PATH], self[MAX_PATH];
    if (argc == 4 && !strcmp(argv[1], "child")) return child(argv[2], atoi(argv[3]));
    GetTempPathA(sizeof temp, temp);
    snprintf(dir, sizeof dir, "%satomic_file_test_%lu", temp, GetCurrentProcessId());
    CreateDirectoryA(dir, NULL);
    MultiByteToWideChar(CP_ACP, 0, dir, -1, wdir, MAX_PATH);
    GetModuleFileNameA(NULL, self, sizeof self);
    srand(GetTickCount());
    part_a();
    part_b();
    part_c(self);
    part_d();
    part_e();
    RemoveDirectoryA(dir);
    printf("atomic_file_test: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
