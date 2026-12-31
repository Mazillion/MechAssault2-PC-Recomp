/* The three clocks that turn Windows' performance counter into micro- or nanoseconds, with a counter of the test's own:
 * the sound's (qemu_clock_get_us, apu_shim.h), the SDL pads' (sdlp_us, sdl_pads.c) and the graphics chip's
 * (qemu_clock_get_ns, qemu_shim.h). The counter runs from the start of Windows. They multiplied it first, so the product
 * left 64 bits (at 10 MHz: 9,223,372,036,854 counts, 10 days 16 h, for microseconds) and the time jumped far back: the
 * sound's thread then waited 21 days for its next block, and the pads kept their last state. */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
static struct {
    unsigned total, failed;
} test_report;

static void record_check(int passed, const char *description, const char *expression, int line)
{
    ++test_report.total;
    if (!passed) {
        ++test_report.failed;
        printf("FAIL line %d: %s [%s]\n", line, description, expression);
    }
}

#define check(condition, description) record_check(!!(condition), (description), #condition, __LINE__)

static int check_result(const char *name)
{
    printf("%s: %u checks, %u failures\n", name, test_report.total, test_report.failed);
    return test_report.failed != 0 || test_report.total == 0;
}

static LONGLONG fake_count, fake_freq = 10000000, sdlp_qpf;
static BOOL fake_qpc(LARGE_INTEGER *c) { c->QuadPart = fake_count; return TRUE; }
static BOOL fake_qpf(LARGE_INTEGER *f) { f->QuadPart = fake_freq; return TRUE; }
#define QueryPerformanceCounter fake_qpc
#define QueryPerformanceFrequency fake_qpf
#include "host_clock_overflow_test_slice.inc"

static int64_t sound_us(void) { return qemu_clock_get_us(1); }
static int64_t pads_us(void) { return sdlp_us(); }
static int64_t chip_ns(void) { return qemu_clock_get_ns(0); }

/* one millisecond is one millisecond across the count 'at', and the value itself is right to the unit */
static void across(const char *name, int64_t (*clock)(void), LONGLONG unit, LONGLONG at)
{
    char what[160];
    const LONGLONG half = fake_freq / 2000;      /* half a millisecond */
    const LONGLONG want = 2 * half * unit / fake_freq;   /* a millisecond in whole counts */
    LONGLONG step, before, after;
    fake_count = at - half; before = clock();
    fake_count = at + half; after = clock();
    step = after - before;
    snprintf(what, sizeof what, "%s: 1 ms across count %lld at %lld Hz, got %lld of %lld", name, at, fake_freq, step, want);
    check(step >= want - 1 && step <= want + 1, what);
    fake_count = at / fake_freq * fake_freq;     /* a whole second */
    snprintf(what, sizeof what, "%s: %lld whole seconds at %lld Hz", name, at / fake_freq, fake_freq);
    check(clock() == at / fake_freq * unit, what);
}

int main(void)
{
    static const LONGLONG hz[] = { 10000000, 3579545, 14318180, 1000000000 };   /* Windows 10/11, two older PCs, win32_compat.c */
    int i;
    for (i = 0; i < 4; i++) {
        const LONGLONG us_end = INT64_MAX / 1000000, ns_end = INT64_MAX / 1000000000, year = 366LL * 86400 * hz[i];
        fake_freq = sdlp_qpf = hz[i];
        across("sound", sound_us, 1000000, us_end);          /* 9,223,372,036,854 */
        across("pads", pads_us, 1000000, us_end);
        across("chip", chip_ns, 1000000000, ns_end);
        across("chip", chip_ns, 1000000000, us_end);
        across("sound, a year", sound_us, 1000000, year);
        across("pads, a year", pads_us, 1000000, year);
        across("chip, a year", chip_ns, 1000000000, year);
        across("sound, start", sound_us, 1000000, 3 * hz[i]);   /* and nothing changed early on */
        across("pads, start", pads_us, 1000000, 3 * hz[i]);
        across("chip, start", chip_ns, 1000000000, 3 * hz[i]);
    }
    sdlp_qpf = 0;
    check(sdlp_us() == 0, "pads: no frequency yet, no time");
    return check_result("host_clock_overflow_test");
}
