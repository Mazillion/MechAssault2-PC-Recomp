/*
 * Generic parameterised 2:1-decimated 4x4 FDN reverb + ramp sequencer.
 *
 * All delay line sizes, scratch offsets, LPF coefficients, matrix weights,
 * and ramp parameters come from DspFdnReverbParams and live XRAM state.
 */

#ifndef APU_NATIVE_DSP_REVERB_H
#define APU_NATIVE_DSP_REVERB_H

#include "dsp_blocks.h"

typedef struct DspFdnReverbState {
    uint32_t line_pos[DSP_PARAMS_MAX_LINES];
    uint32_t input_lpf_z;
    uint32_t early_lpf_z[5];
    uint32_t fdn_lpf_z[4];
    uint32_t ramp_remaining;
    bool     initialized;
} DspFdnReverbState;

void dsp_reverb_reset(DspFdnReverbState *state);
void dsp_block_fdn_reverb(DspMemView *mem, const DspGpStage *st,
                          const DspParamSet *ps, DspFdnReverbState *state,
                          uint32_t nsamples);

#endif /* APU_NATIVE_DSP_REVERB_H */
