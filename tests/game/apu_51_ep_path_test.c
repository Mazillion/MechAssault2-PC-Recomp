/*
 * Discrete 5.1 host output is mixed from the GP bins. The Gaming PC 5.1 smoke
 * test of PR #5 still ran the Dolby EP interpreter, which spun at P:$04AD..$04B4
 * until the 2,000,000-cycle frame budget, then underran.
 *
 * Stereo keeps the EP downmix. 5.1 must finish the EP frame without that
 * interpreter once native EP declines the surround/Dolby mode.
 */
#include <stdio.h>
#include <string.h>

#include "apu/apu_speakers.h"

static int g_failures;

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
        g_failures++; \
    } \
} while (0)

static void test_ep_interpreter_policy(void)
{
    CHECK(apu_speakers_need_ep_interpreter(0, 1) == 0,
          "stereo native EP hit does not need the interpreter");
    CHECK(apu_speakers_need_ep_interpreter(0, 0) == 1,
          "stereo native EP miss still uses the interpreter");
    CHECK(apu_speakers_need_ep_interpreter(1, 1) == 0,
          "5.1 native EP hit does not need the interpreter");
    CHECK(apu_speakers_need_ep_interpreter(1, 0) == 0,
          "5.1 native EP miss must not run the Dolby EP interpreter");
}

static void test_51_wave_order_stays_discrete(void)
{
    ApuOutputLayout layout = apu_speakers_resolve(APU_SPEAKERS_AUTO, 8);
    const float ring[6] = { 0.1f, 0.2f, 0.3f, 0.4f, 0.5f, 0.6f }; /* L C R Ls Rs LFE */
    float wave[6];

    CHECK(layout.used_51 == 1 && layout.channels == 6 && layout.speaker_mask == 0x3Fu,
          "Auto on an 8 ch endpoint is discrete 5.1");
    CHECK(layout.xbox_audio_flags == APU_XC_AUDIO_SURROUND,
          "5.1 reports XC_AUDIO surround PCM");
    memset(wave, 0, sizeof(wave));
    apu_speakers_map_ring_to_wave51(ring, wave);
    CHECK(wave[0] == 0.1f && wave[1] == 0.3f && wave[2] == 0.2f &&
          wave[3] == 0.6f && wave[4] == 0.4f && wave[5] == 0.5f,
          "5.1 WAVE order is FL FR C LFE RL RR");
}

static void test_stereo_layout_untouched(void)
{
    ApuOutputLayout stereo = apu_speakers_resolve(APU_SPEAKERS_STEREO, 8);
    CHECK(stereo.used_51 == 0 && stereo.channels == 2 &&
          stereo.xbox_audio_flags == APU_XC_AUDIO_STEREO,
          "SpeakerMode stereo stays 2 ch even on an 8 ch endpoint");
}

int main(void)
{
    test_ep_interpreter_policy();
    test_51_wave_order_stays_discrete();
    test_stereo_layout_untouched();
    if (g_failures) {
        fprintf(stderr, "apu_51_ep_path_test: %d failure(s)\n", g_failures);
        return 1;
    }
    printf("apu_51_ep_path_test: all checks passed\n");
    return 0;
}
