#include "apu_speakers.h"

static ApuOutputLayout g_layout = {
    2, APU_SPEAKER_MASK_STEREO, APU_XC_AUDIO_STEREO, 0
};
static int g_mode = APU_SPEAKERS_AUTO;

void apu_speakers_store(ApuOutputLayout layout)
{
    g_layout = layout;
}

ApuOutputLayout apu_speakers_get(void)
{
    return g_layout;
}

void apu_speakers_set_mode(int mode)
{
    g_mode = (int)apu_speakers_parse(mode);
}

int apu_speakers_mode(void)
{
    return g_mode;
}
