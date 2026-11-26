/*
 * Generic binary parameter set schema for native DSP building blocks.
 *
 * All program-specific coefficients, routing addresses, delay lengths,
 * gains, and initial state tables are extracted at install time from
 * the user's disc images and loaded at runtime from this format.
 * No program-specific constants live in this code.
 */

#ifndef APU_NATIVE_DSP_PARAMS_H
#define APU_NATIVE_DSP_PARAMS_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define DSP_PARAMS_MAGIC        0x5053444Eu /* "NDSP" little-endian */
#define DSP_PARAMS_VERSION      1u
#define DSP_PARAMS_MAX_STAGES   24u
#define DSP_PARAMS_MAX_OUTS     8u
#define DSP_PARAMS_MAX_LINES    16u
#define DSP_PARAMS_MAX_XRAM     4096u
#define DSP_PARAMS_EP_CHANS     5u
#define DSP_PARAMS_EP_CFG_WORDS 24u
#define DSP_PARAMS_RING_CHANS   6u

typedef enum DspStageKind {
    DSP_STAGE_NONE        = 0,
    DSP_STAGE_SPLITTER    = 1,
    DSP_STAGE_DUAL_BIQUAD = 2,
    DSP_STAGE_COMB_DELAY  = 3,
    DSP_STAGE_MIX2TO1     = 4,
    DSP_STAGE_FDN_REVERB  = 5,
    DSP_STAGE_XTALK       = 6,
    DSP_STAGE_DECIMATOR   = 7
} DspStageKind;

typedef struct DspSplitterParams {
    uint32_t in_addr;
    uint32_t num_outs;
    uint32_t overwrite;
    uint32_t out_addrs[DSP_PARAMS_MAX_OUTS];
    uint32_t gains[DSP_PARAMS_MAX_OUTS];
} DspSplitterParams;

typedef struct DspDualBiquadParams {
    uint32_t in_addr;
    uint32_t out_addr;
    uint32_t pre_shift;
    uint32_t mid_gain;
    uint32_t bq1[5];
    uint32_t bq2[5];
    uint32_t stage1_scale;
    uint32_t stage2_scale;
    uint32_t out_scale;
    uint32_t accumulate;
} DspDualBiquadParams;

typedef struct DspCombDelayParams {
    uint32_t in_addr;
    uint32_t mod_addr;
    uint32_t out_addr;
    uint32_t delay_len;
    uint32_t depth;
    uint32_t wet_gain;
    uint32_t dry_gain;
    uint32_t fb_gain;
    uint32_t accumulate;
} DspCombDelayParams;

typedef struct DspMix2To1Params {
    uint32_t in_a_addr;
    uint32_t in_b_addr;
    uint32_t out_addr;
    uint32_t gain_a;
    uint32_t gain_b;
    uint32_t accumulate;
} DspMix2To1Params;

typedef struct DspXtalkParams {
    uint32_t num_pairs;
    uint32_t delay_len;
    uint32_t iir_a1;
    uint32_t iir_b0;
    uint32_t in_addrs[4];
    uint32_t out_addrs[4];
    uint32_t flags_xram_off;
    uint32_t enable_bit;
} DspXtalkParams;

typedef struct DspDecimatorParams {
    uint32_t in_addr;
    uint32_t out_addr;
    uint32_t ratio;
    uint32_t gain_init;
    uint32_t gain_xram_off;
    uint32_t post_mul_count;
    uint32_t ring_bytes;
} DspDecimatorParams;

typedef struct DspFdnReverbParams {
    uint32_t in_addr;
    uint32_t out_addrs[4];
    uint32_t num_lines;
    uint32_t line_offsets[DSP_PARAMS_MAX_LINES];
    uint32_t line_lengths[DSP_PARAMS_MAX_LINES];
    uint32_t xram_pool_off;
    uint32_t xram_word_count;
    uint32_t ramp_frames;
    uint32_t ramp_factor;
    uint32_t out_shift;
    uint32_t input_scale;
    uint32_t elliptic_bypass;
    uint32_t elliptic_coeffs[10];
    uint32_t flags_xram_off;
    uint32_t ramp_trigger_bit;
    uint32_t input_lpf_a1_off;
    uint32_t input_lpf_b0_off;
    uint32_t fdn_count;
} DspFdnReverbParams;

typedef struct DspGpStage {
    uint32_t kind;
    uint32_t xram_base;
    uint32_t yram_base;
    uint32_t scratch_base;
    uint32_t scratch_size;
    uint32_t flags_init;
    union {
        DspSplitterParams   splitter;
        DspDualBiquadParams dual_biquad;
        DspCombDelayParams  comb_delay;
        DspMix2To1Params    mix2to1;
        DspXtalkParams      xtalk;
        DspDecimatorParams  decimator;
        DspFdnReverbParams  fdn_reverb;
    } u;
} DspGpStage;

typedef struct DspEpParams {
    uint32_t valid;
    uint32_t stereo_l_coeffs[DSP_PARAMS_EP_CHANS];
    uint32_t stereo_r_coeffs[DSP_PARAMS_EP_CHANS];
    uint32_t mono_coeffs[DSP_PARAMS_EP_CHANS];
    uint32_t config_xram_base;
    uint32_t config_pl_idx;
    uint32_t config_ac3_idx;
    uint32_t config_mode_idx;
    uint32_t config_prescale_idx;
    uint32_t config_prescale_gain_idx;
    uint32_t peak_rms_pram_base;
    uint32_t pingpong_pram_addr;
    uint32_t ring_toc_pram_addr;
    uint32_t out_xram_l;
    uint32_t out_xram_r;
    uint32_t default_config[DSP_PARAMS_EP_CFG_WORDS];
} DspEpParams;

typedef struct DspParamSet {
    uint32_t magic;
    uint32_t version;
    uint64_t gp_pram_fnv1a;
    uint64_t ep_pram_fnv1a;
    uint8_t  gp_sha256[32];
    uint8_t  ep_sha256[32];

    uint32_t gp_num_stages;
    uint32_t gp_ring_base_addr;
    uint32_t gp_ring_stride_bytes;
    uint32_t gp_ring_mixbins[DSP_PARAMS_RING_CHANS];
    uint32_t gp_doorbell_xram;
    uint32_t gp_doorbell_scratch_off;

    DspGpStage stages[DSP_PARAMS_MAX_STAGES];
    DspEpParams ep;

    uint32_t xram_pool_count;
    uint32_t xram_pool[DSP_PARAMS_MAX_XRAM];
} DspParamSet;

bool dsp_params_load_buffer(DspParamSet *out, const uint8_t *buf, size_t len);
bool dsp_params_load_file(DspParamSet *out, const char *path);
bool dsp_params_validate(const DspParamSet *ps);

#endif /* APU_NATIVE_DSP_PARAMS_H */
