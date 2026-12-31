/* 1.2.8 unit test: the Windows power reading for [HEALTH] runs on its own worker (kit/source/runtime/src/apu/apu_diag.h),
 * so the sound thread never waits 100-200 ms on PowerGetEffectiveOverlayScheme (report "X29AUDIOGAP").
 * The stored text before any reading, a reading filled in by the worker, a stop and a second start, and that
 * apu_core.c's [HEALTH] tick no longer calls the power functions itself. */
#include "../../kit/source/runtime/src/platform/pc_power_state.h"
#include "../../kit/source/runtime/src/apu/apu_diag.h"

static int checks, failures;
static void check(int ok, const char *what) { checks++; if (!ok) { failures++; printf("FAIL %s\n", what); } }

static int wait_filled(char *t, size_t n)
{
    for (int i = 0; i < 300; i++) { apu_diag_power(t, n); if (strstr(t, "mhz=") && !strstr(t, "pmode=unknown pplan=unknown mhz=unknown")) return 1; Sleep(10); }
    return 0;
}

int main(void)
{
    char t[160];
    apu_diag_power(t, sizeof t);
    check(!strcmp(t, "pmode=unknown pplan=unknown mhz=unknown"), "before the worker: unknown");
    check(apu_diag_start() == 1, "the worker starts");
    check(apu_diag_start() == 0, "a second start does not make a second worker");
    check(wait_filled(t, sizeof t), "the worker stores a reading within 3 s");
    check(!strncmp(t, "pmode=", 6) && strstr(t, " pplan=") != NULL, "the reading has the [HEALTH] form");
    check(apu_diag_stop(750) == 1, "the worker stops");
    check(apu_diag_stop(750) == 1, "a second stop is harmless");
    check(apu_diag_start() == 1, "the worker starts again");
    check(wait_filled(t, sizeof t), "and stores a reading again");
    check(apu_diag_stop(750) == 1, "and stops again");
    {   /* the sound thread's [HEALTH] tick only copies the stored text */
        char path[MAX_PATH]; snprintf(path, sizeof path, "%s", __FILE__);   /* ...\\tests\\game\\audio_diag_test.c */
        for (int up = 0; up < 3; up++) { char *c = strrchr(path, '\\'); if (!c) c = strrchr(path, '/'); if (c) *c = 0; }
        strncat(path, "\\kit\\source\\runtime\\src\\apu\\apu_core.c", sizeof path - strlen(path) - 1);
        FILE *f = fopen(path, "rb");
        static char src[1 << 21]; size_t n = f ? fread(src, 1, sizeof src - 1, f) : 0; if (f) fclose(f); src[n] = 0;
        check(n > 0, "apu_core.c found");
        const char *tick = strstr(src, "static void apu_health_tick(void)");
        const char *end = tick ? strstr(tick, "\n}") : NULL;
        check(tick && end, "the [HEALTH] tick found");
        if (tick && end) {
            char body[1 << 16]; size_t len = (size_t)(end - tick) < sizeof body - 1 ? (size_t)(end - tick) : sizeof body - 1;
            memcpy(body, tick, len); body[len] = 0;
            check(strstr(body, "pc_power_state_read") == NULL, "the tick no longer reads the power state itself");
            check(strstr(body, "apu_diag_power(") != NULL, "the tick copies the worker's text");
        }
        check(strstr(src, "apu_diag_start()") != NULL && strstr(src, "apu_diag_stop(750)") != NULL, "the worker is started and stopped");
    }
    printf("audio_diag_test: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
