/* Wine / Proton: the facts the runtime needs about running there.
 * Windows never takes a Wine path: pc_wine() is 0 there (Windows' ntdll has no wine_get_version). */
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

#else
static __inline int pc_wine(void) { return 0; }
#endif
#endif
