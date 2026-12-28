#ifndef APU_SPEAKERS_H
#define APU_SPEAKERS_H

#include <math.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

enum ApuSpeakerMode { APU_SPEAKERS_AUTO = 0, APU_SPEAKERS_STEREO = 1, APU_SPEAKERS_51 = 2 };

typedef struct ApuOutputLayout {
    int channels;          /* 2 or 6 */
    unsigned speaker_mask; /* 0x3 stereo, 0x3F SPEAKER_5POINT1 */
    unsigned xbox_audio_flags; /* 0 stereo, 0x00000002 surround. Never set AC3/DTS bits. */
    int used_51;           /* 1 if discrete 5.1 is active */
} ApuOutputLayout;

#define APU_SPEAKER_MASK_STEREO 0x3u
#define APU_SPEAKER_MASK_51     0x3Fu
#define APU_XC_AUDIO_STEREO     0x00000000u
#define APU_XC_AUDIO_SURROUND   0x00000002u

#define APU_HEADROOM_GAIN    0.25f
#define APU_HEADROOM_RESTORE 4.0f
#define APU_HEADROOM_CEILING 0.99f
#define APU_HEADROOM_RELEASE 2.083e-4f /* ~100 ms */
#define APU_HEADROOM_LOOKAHEAD 32

typedef struct ApuHeadroomLimiter {
    float delay[APU_HEADROOM_LOOKAHEAD * 6];
    float window[APU_HEADROOM_LOOKAHEAD * 2];
    float gain;
    int primed;
    int channels;
} ApuHeadroomLimiter;

static inline enum ApuSpeakerMode apu_speakers_parse(int value)
{
    if (value == APU_SPEAKERS_STEREO) return APU_SPEAKERS_STEREO;
    if (value == APU_SPEAKERS_51) return APU_SPEAKERS_51;
    return APU_SPEAKERS_AUTO;
}

static inline ApuOutputLayout apu_speakers_resolve(enum ApuSpeakerMode mode, int device_channels)
{
    ApuOutputLayout layout;
    int want_51 = 0;
    if (mode == APU_SPEAKERS_51) want_51 = 1;
    else if (mode == APU_SPEAKERS_AUTO) want_51 = device_channels >= 6;
    if (want_51 && device_channels >= 6) {
        layout.channels = 6;
        layout.speaker_mask = APU_SPEAKER_MASK_51;
        layout.xbox_audio_flags = APU_XC_AUDIO_SURROUND;
        layout.used_51 = 1;
    } else {
        layout.channels = 2;
        layout.speaker_mask = APU_SPEAKER_MASK_STEREO;
        layout.xbox_audio_flags = APU_XC_AUDIO_STEREO;
        layout.used_51 = 0;
    }
    return layout;
}

/* GP ring {L, C, R, Ls, Rs, LFE} -> WAVEFORMATEXTENSIBLE 5.1 {FL, FR, FC, LFE, BL, BR}. */
static inline void apu_speakers_map_ring_to_wave51(const float ring[6], float wave[6])
{
    wave[0] = ring[0];
    wave[1] = ring[2];
    wave[2] = ring[1];
    wave[3] = ring[5];
    wave[4] = ring[3];
    wave[5] = ring[4];
}

/* ITU-style 5.1 to stereo. LFE is omitted so a silent LFE bin cannot lift the stereo pair. */
static inline void apu_speakers_downmix51_to_stereo(const float wave[6], float stereo[2])
{
    const float side = 0.70710678118f;
    stereo[0] = wave[0] + side * wave[2] + side * wave[4];
    stereo[1] = wave[1] + side * wave[2] + side * wave[5];
}

static inline void apu_headroom_limiter_init(ApuHeadroomLimiter *st, int channels)
{
    memset(st, 0, sizeof(*st));
    st->channels = channels < 1 ? 1 : (channels > 6 ? 6 : channels);
    st->gain = 1.0f;
}

/* Linked lookahead limiter for `frames` interleaved samples. `restore` multiplies by 4
 * when the GP was fed at 0.25. Stereo EP output keeps using headroom_output. */
static inline void apu_headroom_limit_block(ApuHeadroomLimiter *st, float *in, int16_t *out,
                                           int frames, int channels, int restore)
{
    int chn = channels < 1 ? 1 : (channels > 6 ? 6 : channels);
    float scale = restore ? APU_HEADROOM_RESTORE : 1.0f;
    int blocks, c, i, j, ch;
    if (!st->primed) {
        for (i = 0; i < APU_HEADROOM_LOOKAHEAD * 2; i++) st->window[i] = 1.0f;
        st->gain = 1.0f;
        st->channels = chn;
        st->primed = 1;
    }
    blocks = frames / APU_HEADROOM_LOOKAHEAD;
    for (c = 0; c < blocks; c++) {
        float *block = in + c * APU_HEADROOM_LOOKAHEAD * chn;
        for (i = 0; i < APU_HEADROOM_LOOKAHEAD; i++) {
            float p = 0.0f;
            for (ch = 0; ch < chn; ch++) {
                float x = block[i * chn + ch] * scale;
                if (!isfinite(x)) x = 0.0f;
                block[i * chn + ch] = x;
                p = fmaxf(p, fabsf(x));
            }
            st->window[APU_HEADROOM_LOOKAHEAD + i] = p > APU_HEADROOM_CEILING ? APU_HEADROOM_CEILING / p : 1.0f;
        }
        for (i = 0; i < APU_HEADROOM_LOOKAHEAD; i++) {
            float target = 1.0f;
            for (j = 0; j <= APU_HEADROOM_LOOKAHEAD; j++) {
                float need = st->window[i + j];
                target = fminf(target, need + (1.0f - need) * ((float)j / (float)APU_HEADROOM_LOOKAHEAD));
            }
            st->gain = fminf(target, st->gain + (1.0f - st->gain) * APU_HEADROOM_RELEASE);
            for (ch = 0; ch < chn; ch++) {
                float y = st->delay[i * chn + ch] * st->gain * 32767.0f;
                if (y > 32767.0f) y = 32767.0f;
                if (y < -32768.0f) y = -32768.0f;
                out[(c * APU_HEADROOM_LOOKAHEAD + i) * chn + ch] = (int16_t)lrintf(y);
            }
        }
        memcpy(st->delay, block, (size_t)APU_HEADROOM_LOOKAHEAD * (size_t)chn * sizeof(float));
        memmove(st->window, st->window + APU_HEADROOM_LOOKAHEAD,
                APU_HEADROOM_LOOKAHEAD * sizeof(st->window[0]));
    }
}

void apu_speakers_store(ApuOutputLayout layout);
ApuOutputLayout apu_speakers_get(void);
void apu_speakers_set_mode(int mode);
int apu_speakers_mode(void);

/* Stereo PCM comes from the EP. Discrete 5.1 PCM is mixed from the GP bins, so
 * the Dolby EP interpreter is unused and must not run after a native-EP miss. */
static inline int apu_speakers_need_ep_interpreter(int used_51, int native_ep_handled)
{
    if (native_ep_handled) return 0;
    return used_51 ? 0 : 1;
}

#ifdef __cplusplus
}
#endif

#endif /* APU_SPEAKERS_H */
