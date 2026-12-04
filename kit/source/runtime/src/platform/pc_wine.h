/* Wine / Proton: the facts the runtime needs about running there.
 * Windows never takes a Wine path: pc_wine() is 0 there (Windows' ntdll has no wine_get_version).
 *
 * pc_wine_nice_hard(): the Linux RLIMIT_NICE hard limit of this process (read from Z:\proc\self\limits), or -1.
 * wineserver applies Windows thread priorities to Linux threads only when that limit is above 20 (or it runs as
 * root): server/thread.c apply_thread_priority. Otherwise SetThreadPriority succeeds and changes nothing. */
#ifndef PC_WINE_H
#define PC_WINE_H
#ifdef _WIN32
#include <windows.h>
#include <stdlib.h>
#include <string.h>

static __inline int pc_wine(void)
{
    static volatile LONG state = -1;
    LONG s = state;
    if (s < 0) {
        HMODULE nt = GetModuleHandleW(L"ntdll.dll");
        s = nt && GetProcAddress(nt, "wine_get_version") ? 1 : 0;
        InterlockedExchange(&state, s);
    }
    return (int)s;
}

static __inline int pc_wine_nice_hard(void)
{
    char text[4096], *line;
    DWORD got = 0;
    HANDLE f;
    if (!pc_wine()) return -1;
    f = CreateFileA("Z:\\proc\\self\\limits", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return -1;
    if (!ReadFile(f, text, sizeof(text) - 1, &got, NULL)) got = 0;
    CloseHandle(f);
    text[got] = 0;
    line = strstr(text, "Max nice priority");
    if (!line) return -1;
    line += strlen("Max nice priority");
    {   /* "Max nice priority   <soft>   <hard>": the second number (or "unlimited") */
        char *end;
        long soft, hard;
        while (*line == ' ') line++;
        if (!strncmp(line, "unlimited", 9)) return 40;
        soft = strtol(line, &end, 10);
        if (end == line) return -1;
        (void)soft;
        line = end;
        while (*line == ' ') line++;
        if (!strncmp(line, "unlimited", 9)) return 40;
        hard = strtol(line, &end, 10);
        return end == line ? -1 : (int)hard;
    }
}
#else
static __inline int pc_wine(void) { return 0; }
static __inline int pc_wine_nice_hard(void) { return -1; }
#endif
#endif
