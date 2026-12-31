/* 1.2.8 (from 2.0): included by apu_core.c. The Windows power mode query can take longer
 * than the entire playback queue. No audio state is shared with this thread. */
#ifndef APU_DIAG_H
#define APU_DIAG_H
#include <stdio.h>
#include <string.h>

static SRWLOCK s_diag_life = SRWLOCK_INIT, s_diag_sample = SRWLOCK_INIT;
static HANDLE s_diag_stop, s_diag_thread;
static char s_diag_text[160];

static void apu_diag_power(char *text, size_t size)
{
    char local[sizeof s_diag_text] = {0};
    if (TryAcquireSRWLockShared(&s_diag_sample)) {
        memcpy(local, s_diag_text, sizeof local);
        ReleaseSRWLockShared(&s_diag_sample);
    }
    snprintf(text, size, "%s", local[0] ? local : "pmode=unknown pplan=unknown mhz=unknown");
}

static DWORD WINAPI apu_diag_worker(void *unused)
{
    (void)unused;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    /* Prime once, then aim just ahead of each ordinary minute report.
     * Advance the deadline from the start, excluding query duration. */
    ULONGLONG next = GetTickCount64() + 58000;
    for (;;) {
        pc_power_state sample;
        char text[sizeof s_diag_text] = {0};
        pc_power_state_read(&sample);
        pc_power_state_text(&sample, text, sizeof text);
        AcquireSRWLockExclusive(&s_diag_sample);
        memcpy(s_diag_text, text, sizeof text);
        ReleaseSRWLockExclusive(&s_diag_sample);
        ULONGLONG now = GetTickCount64();
        if (now >= next) next = now + 60000;
        if (WaitForSingleObject(s_diag_stop, (DWORD)(next - now)) != WAIT_TIMEOUT) break;
        next += 60000;
    }
    return 0;
}

static int apu_diag_start(void)
{
    AcquireSRWLockExclusive(&s_diag_life);
    int ok = 0;
    if (!s_diag_thread) {
        AcquireSRWLockExclusive(&s_diag_sample);
        s_diag_text[0] = 0;
        ReleaseSRWLockExclusive(&s_diag_sample);
        s_diag_stop = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (s_diag_stop) {
            s_diag_thread = CreateThread(NULL, 0, apu_diag_worker, NULL, 0, NULL);
            if (s_diag_thread) ok = 1;
            else { CloseHandle(s_diag_stop); s_diag_stop = NULL; }
        }
    }
    ReleaseSRWLockExclusive(&s_diag_life);
    return ok;
}

/* Normal shutdown follows the audio join. A process exit can race it.
 * On timeout leave handles and static storage valid for a later join. */
static int apu_diag_stop(DWORD timeout_ms)
{
    ULONGLONG since = GetTickCount64();
    while (!TryAcquireSRWLockExclusive(&s_diag_life)) {
        if (GetTickCount64() - since >= timeout_ms) return 0;
        Sleep(1);
    }
    if (s_diag_thread) {
        SetEvent(s_diag_stop);
        ULONGLONG elapsed = GetTickCount64() - since;
        DWORD left = elapsed >= timeout_ms ? 0 : timeout_ms - (DWORD)elapsed;
        if (WaitForSingleObject(s_diag_thread, left) != WAIT_OBJECT_0) {
            ReleaseSRWLockExclusive(&s_diag_life);
            return 0;
        }
        CloseHandle(s_diag_thread);
        CloseHandle(s_diag_stop);
        s_diag_thread = s_diag_stop = NULL;
    }
    ReleaseSRWLockExclusive(&s_diag_life);
    return 1;
}
#endif
