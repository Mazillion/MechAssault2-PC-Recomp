#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "apu_speakers.h"

static int g_failures;

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
        g_failures++; \
    } \
} while (0)

static void test_parse(void)
{
    CHECK(apu_speakers_parse(0) == APU_SPEAKERS_AUTO, "parse 0 -> Auto");
    CHECK(apu_speakers_parse(1) == APU_SPEAKERS_STEREO, "parse 1 -> Stereo");
    CHECK(apu_speakers_parse(2) == APU_SPEAKERS_51, "parse 2 -> 5.1");
    CHECK(apu_speakers_parse(-1) == APU_SPEAKERS_AUTO, "parse -1 -> Auto");
    CHECK(apu_speakers_parse(3) == APU_SPEAKERS_AUTO, "parse 3 -> Auto");
    CHECK(apu_speakers_parse(99) == APU_SPEAKERS_AUTO, "parse 99 -> Auto");
}

static void test_resolve(void)
{
    ApuOutputLayout a2 = apu_speakers_resolve(APU_SPEAKERS_AUTO, 2);
    ApuOutputLayout a6 = apu_speakers_resolve(APU_SPEAKERS_AUTO, 6);
    ApuOutputLayout a8 = apu_speakers_resolve(APU_SPEAKERS_AUTO, 8);
    ApuOutputLayout f2 = apu_speakers_resolve(APU_SPEAKERS_51, 2);
    ApuOutputLayout s8 = apu_speakers_resolve(APU_SPEAKERS_STEREO, 8);
    ApuOutputLayout s2 = apu_speakers_resolve(APU_SPEAKERS_STEREO, 2);
    ApuOutputLayout r6 = apu_speakers_resolve(APU_SPEAKERS_51, 6);

    CHECK(a2.channels == 2 && a2.used_51 == 0 && a2.speaker_mask == 0x3u, "Auto+2ch -> stereo");
    CHECK(a6.channels == 6 && a6.used_51 == 1 && a6.speaker_mask == 0x3Fu, "Auto+6ch -> 5.1");
    CHECK(a8.channels == 6 && a8.used_51 == 1 && a8.speaker_mask == 0x3Fu, "Auto+8ch -> 5.1");
    CHECK(f2.channels == 2 && f2.used_51 == 0, "5.1 request + 2ch -> stereo fallback");
    CHECK(s8.channels == 2 && s8.used_51 == 0, "Stereo request stays stereo on 8ch");
    CHECK(s2.channels == 2 && s2.used_51 == 0, "Stereo request stays stereo on 2ch");
    CHECK(r6.channels == 6 && r6.used_51 == 1, "5.1 request + 6ch -> 5.1");

    CHECK(a2.xbox_audio_flags == 0, "stereo layout XC_AUDIO 0");
    CHECK(a6.xbox_audio_flags == 0x2u, "5.1 layout XC_AUDIO 0x2");
    CHECK(f2.xbox_audio_flags == 0, "fallback layout XC_AUDIO 0");
    CHECK((a6.xbox_audio_flags & ~0x2u) == 0, "5.1 flags never set AC3/DTS bits");
}

static void test_map_ring(void)
{
    const float ring[6] = { 1.f, 2.f, 3.f, 4.f, 5.f, 6.f }; /* L C R Ls Rs LFE */
    float wave[6];
    memset(wave, 0, sizeof(wave));
    apu_speakers_map_ring_to_wave51(ring, wave);
    CHECK(wave[0] == 1.f, "WAVE FL from ring L");
    CHECK(wave[1] == 3.f, "WAVE FR from ring R");
    CHECK(wave[2] == 2.f, "WAVE FC from ring C");
    CHECK(wave[3] == 6.f, "WAVE LFE from ring LFE");
    CHECK(wave[4] == 4.f, "WAVE BL from ring Ls");
    CHECK(wave[5] == 5.f, "WAVE BR from ring Rs");
}

static void test_downmix(void)
{
    float wave[6] = { 1.f, 0.f, 0.f, 0.f, 0.f, 0.f };
    float stereo[2] = { 9.f, 9.f };
    apu_speakers_downmix51_to_stereo(wave, stereo);
    CHECK(fabsf(stereo[0] - 1.f) < 1e-6f, "FL-only downmix left is FL");
    CHECK(fabsf(stereo[1]) < 1e-6f, "FL-only downmix right near 0");
}

static void fill_block(float *buf, int frames, int ch, float v)
{
    int i;
    for (i = 0; i < frames * ch; i++) buf[i] = v;
}

static void test_limiter(void)
{
    ApuHeadroomLimiter st;
    float in[64 * 6];
    int16_t out[64 * 6];
    int i, ch;
    float g0, g1;

    apu_headroom_limiter_init(&st, 6);
    fill_block(in, 64, 6, 0.5f);
    apu_headroom_limit_block(&st, in, out, 64, 6, 0);
    for (i = 32; i < 64; i++) {
        for (ch = 0; ch < 6; ch++) {
            CHECK(abs((int)out[i * 6 + ch] - (int)lrintf(0.5f * 32767.0f)) <= 1,
                  "peak 0.5 leaves gain 1");
        }
    }

    apu_headroom_limiter_init(&st, 6);
    memset(in, 0, sizeof(in));
    for (i = 0; i < 64; i++) {
        in[i * 6 + 0] = 2.0f;
        for (ch = 1; ch < 6; ch++) in[i * 6 + ch] = 1.0f;
    }
    apu_headroom_limit_block(&st, in, out, 64, 6, 0);
    g0 = ((float)out[63 * 6 + 0] / 32767.0f) / 2.0f;
    CHECK(abs((int)out[63 * 6 + 0]) <= (int)lrintf(0.99f * 32767.0f) + 2,
          "limited peak sits at or under the 0.99 ceiling");
    for (ch = 1; ch < 6; ch++) {
        g1 = (float)out[63 * 6 + ch] / 32767.0f;
        CHECK(abs((int)lrintf((float)out[63 * 6 + 0] * 0.5f) - (int)out[63 * 6 + ch]) <= 3,
              "peak 2.0 attenuates all channels by the same gain");
        CHECK(fabsf(g0 - g1) <= 1e-3f * fmaxf(fabsf(g0), 1e-6f),
              "linked gain ratios match within 1e-3");
    }
    CHECK(abs((int)out[63 * 6 + 0]) < (int)lrintf(2.0f * 32767.0f) - 1000,
          "peak 2.0 is attenuated");
}

int main(void)
{
    test_parse();
    test_resolve();
    test_map_ring();
    test_downmix();
    test_limiter();
    if (g_failures) {
        fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    printf("apu_speakers_test: all checks passed\n");
    return 0;
}
