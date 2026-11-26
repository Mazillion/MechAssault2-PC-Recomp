/*
 * Native GP/EP DSP runtime integration facade.
 *
 * Portable C99, zero platform headers, zero program-specific constants.
 */

#include "dsp_native.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void dsp_native_init(DspNativeCtx *ctx)
{
    if (!ctx) {
        return;
    }
    memset(ctx, 0, sizeof(*ctx));

    const char *sw = getenv("RECOMP_APU_NATIVE_DSP");
    ctx->enabled = (sw && *sw && atoi(sw) != 0);
    if (!ctx->enabled) {
        return;
    }

    const char *path = getenv("RECOMP_APU_DSP_PARAMS");
    if (!path || !*path) {
        path = "dsp_params.ndsp";
    }
    ctx->params_loaded = dsp_params_load_file(&ctx->params, path);
    if (ctx->params_loaded) {
        fprintf(stderr, "[APU-NATIVE] loaded DSP parameters from %s (%u GP stages, EP=%u)\n",
                path, ctx->params.gp_num_stages, ctx->params.ep.valid);
    } else {
        fprintf(stderr, "[APU-NATIVE] parameter file %s unavailable or invalid; using interpreter fallback\n",
                path);
    }
}

bool dsp_native_load_params_file(DspNativeCtx *ctx, const char *path)
{
    if (!ctx) {
        return false;
    }
    ctx->params_loaded = dsp_params_load_file(&ctx->params, path);
    ctx->gp_cached_hash = 0ull;
    ctx->gp_hash_matched = false;
    ctx->ep_cached_hash = 0ull;
    ctx->ep_hash_matched = false;
    return ctx->params_loaded;
}

bool dsp_native_load_params_buffer(DspNativeCtx *ctx, const uint8_t *buf, size_t len)
{
    if (!ctx) {
        return false;
    }
    ctx->params_loaded = dsp_params_load_buffer(&ctx->params, buf, len);
    ctx->gp_cached_hash = 0ull;
    ctx->gp_hash_matched = false;
    ctx->ep_cached_hash = 0ull;
    ctx->ep_hash_matched = false;
    return ctx->params_loaded;
}

void dsp_native_reset_gp(DspNativeCtx *ctx)
{
    if (!ctx) {
        return;
    }
    ctx->gp_cached_hash = 0ull;
    ctx->gp_hash_matched = false;
    ctx->gp_ring_subframe = 0u;
    memset(ctx->biquad_state, 0, sizeof(ctx->biquad_state));
    memset(ctx->comb_state, 0, sizeof(ctx->comb_state));
    memset(ctx->xtalk_state, 0, sizeof(ctx->xtalk_state));
    memset(ctx->decim_state, 0, sizeof(ctx->decim_state));
    for (uint32_t i = 0u; i < DSP_PARAMS_MAX_STAGES; i++) {
        dsp_reverb_reset(&ctx->reverb_state[i]);
    }
}

void dsp_native_reset_ep(DspNativeCtx *ctx)
{
    if (!ctx) {
        return;
    }
    ctx->ep_cached_hash = 0ull;
    ctx->ep_hash_matched = false;
}

bool dsp_native_gp_matches(DspNativeCtx *ctx, const uint32_t *pram, uint32_t pram_words)
{
    if (!ctx || !ctx->enabled || !ctx->params_loaded || !pram || pram_words == 0u) {
        return false;
    }
    uint64_t h = dsp56_fnv1a_pram(pram, pram_words);
    ctx->gp_cached_hash = h;
    ctx->gp_hash_matched = (h == ctx->params.gp_pram_fnv1a);
    return ctx->gp_hash_matched;
}

bool dsp_native_ep_matches(DspNativeCtx *ctx, const uint32_t *pram, uint32_t pram_words)
{
    if (!ctx || !ctx->enabled || !ctx->params_loaded || !ctx->params.ep.valid ||
        !pram || pram_words == 0u) {
        return false;
    }
    uint64_t h = dsp56_fnv1a_pram(pram, pram_words);
    ctx->ep_cached_hash = h;
    ctx->ep_hash_matched = (h == ctx->params.ep_pram_fnv1a);
    return ctx->ep_hash_matched;
}

static void gp_clear_doorbell(const DspParamSet *ps, DspMemView *mem)
{
    if (!mem || !mem->scratch_rw || ps->gp_doorbell_scratch_off == 0u) {
        return;
    }
    uint8_t cmd_bytes[4] = { 0, 0, 0, 0 };
    mem->scratch_rw(mem->scratch_opaque, cmd_bytes, ps->gp_doorbell_scratch_off, 4u, false);
    uint32_t cmd = (uint32_t)cmd_bytes[0] | ((uint32_t)cmd_bytes[1] << 8) |
                   ((uint32_t)cmd_bytes[2] << 16) | ((uint32_t)cmd_bytes[3] << 24);
    if (cmd != 0u) {
        uint8_t zero[4] = { 0, 0, 0, 0 };
        mem->scratch_rw(mem->scratch_opaque, zero, ps->gp_doorbell_scratch_off, 4u, true);
        if (ps->gp_doorbell_xram < mem->xram_size) {
            mem->xram[ps->gp_doorbell_xram] = 0u;
        }
    }
}

static void gp_dma_output_ring(DspNativeCtx *ctx, const DspParamSet *ps, DspMemView *mem)
{
    if (!mem || !mem->scratch_rw || ps->gp_ring_stride_bytes == 0u) {
        return;
    }
    uint8_t chunk[DSP_NATIVE_FRAME_SAMPLES * 4u];
    uint32_t sub_off = (ctx->gp_ring_subframe & 15u) * DSP_NATIVE_FRAME_SAMPLES * 4u;

    for (uint32_t ch = 0u; ch < DSP_PARAMS_RING_CHANS; ch++) {
        uint32_t bin = ps->gp_ring_mixbins[ch];
        uint32_t base_x = 0x1400u + bin * DSP_NATIVE_FRAME_SAMPLES;
        for (uint32_t i = 0u; i < DSP_NATIVE_FRAME_SAMPLES; i++) {
            uint32_t w = dsp_mem_read_x(mem, base_x + i) << 8;
            chunk[i * 4u + 0u] = (uint8_t)(w & 0xFFu);
            chunk[i * 4u + 1u] = (uint8_t)((w >> 8) & 0xFFu);
            chunk[i * 4u + 2u] = (uint8_t)((w >> 16) & 0xFFu);
            chunk[i * 4u + 3u] = (uint8_t)((w >> 24) & 0xFFu);
        }
        uint32_t dst = ps->gp_ring_base_addr + ch * ps->gp_ring_stride_bytes + sub_off;
        mem->scratch_rw(mem->scratch_opaque, chunk, dst, sizeof(chunk), true);
    }
    ctx->gp_ring_subframe = (ctx->gp_ring_subframe + 1u) & 15u;
}

bool dsp_native_run_gp_frame(DspNativeCtx *ctx,
                             const uint32_t *pram, uint32_t pram_words,
                             DspMemView *mem)
{
    if (!ctx || !mem || !ctx->enabled || !ctx->params_loaded) {
        return false;
    }
    if (!ctx->gp_hash_matched) {
        if (!dsp_native_gp_matches(ctx, pram, pram_words)) {
            return false;
        }
    }

    const DspParamSet *ps = &ctx->params;
    gp_clear_doorbell(ps, mem);

    for (uint32_t i = 0u; i < ps->gp_num_stages; i++) {
        const DspGpStage *st = &ps->stages[i];
        switch (st->kind) {
        case DSP_STAGE_SPLITTER:
            dsp_block_splitter(mem, &st->u.splitter, DSP_NATIVE_FRAME_SAMPLES);
            break;
        case DSP_STAGE_DUAL_BIQUAD:
            dsp_block_dual_biquad(mem, st, &ctx->biquad_state[i], DSP_NATIVE_FRAME_SAMPLES);
            break;
        case DSP_STAGE_COMB_DELAY:
            dsp_block_comb_delay(mem, st, &ctx->comb_state[i], DSP_NATIVE_FRAME_SAMPLES);
            break;
        case DSP_STAGE_MIX2TO1:
            dsp_block_mix2to1(mem, &st->u.mix2to1, DSP_NATIVE_FRAME_SAMPLES);
            break;
        case DSP_STAGE_FDN_REVERB:
            dsp_block_fdn_reverb(mem, st, ps, &ctx->reverb_state[i], DSP_NATIVE_FRAME_SAMPLES);
            break;
        case DSP_STAGE_XTALK:
            dsp_block_xtalk(mem, st, &ctx->xtalk_state[i], DSP_NATIVE_FRAME_SAMPLES);
            break;
        case DSP_STAGE_DECIMATOR:
            dsp_block_decimator(mem, st, &ctx->decim_state[i], DSP_NATIVE_FRAME_SAMPLES);
            break;
        default:
            return false;
        }
    }

    gp_dma_output_ring(ctx, ps, mem);
    return true;
}

bool dsp_native_run_ep_frame(DspNativeCtx *ctx,
                             uint32_t *pram, uint32_t pram_words,
                             DspMemView *mem,
                             dsp_fifo_write_fn fifo_write,
                             dsp_ep_snoop_fn snoop_cb,
                             void *cb_opaque)
{
    if (!ctx || !mem || !pram || !ctx->enabled || !ctx->params_loaded || !ctx->params.ep.valid) {
        return false;
    }
    if (!ctx->ep_hash_matched) {
        if (!dsp_native_ep_matches(ctx, pram, pram_words)) {
            return false;
        }
    }

    const DspEpParams *ep = &ctx->params.ep;
    uint32_t pl_on  = dsp_mem_read_x(mem, ep->config_xram_base + ep->config_pl_idx);
    uint32_t ac3_on = dsp_mem_read_x(mem, ep->config_xram_base + ep->config_ac3_idx);
    uint32_t mode   = dsp_mem_read_x(mem, ep->config_xram_base + ep->config_mode_idx);

    /* Only handle Stereo (mode==2) and Mono (mode==1) when PL/AC-3 are off.
     * Fall back to the interpreter for Pro Logic / AC-3. */
    if (pl_on != 0u || ac3_on != 0u || (mode != 1u && mode != 2u)) {
        return false;
    }

    if (!mem->scratch_rw || ep->ring_toc_pram_addr >= pram_words ||
        ep->pingpong_pram_addr >= pram_words) {
        return false;
    }

    uint32_t ring_base_words = pram[ep->ring_toc_pram_addr] & DSP56_MASK24;
    uint32_t pp_word_off = pram[ep->pingpong_pram_addr] & DSP56_MASK24;
    uint32_t ch_buf[DSP_PARAMS_EP_CHANS][DSP_EP_BLOCK_SAMPLES];
    uint8_t raw[DSP_EP_BLOCK_SAMPLES * 4u];

    for (uint32_t ch = 0u; ch < DSP_PARAMS_EP_CHANS; ch++) {
        uint32_t byte_addr = (ring_base_words + (ch << 9) + pp_word_off) * 4u;
        mem->scratch_rw(mem->scratch_opaque, raw, byte_addr, sizeof(raw), false);
        for (uint32_t i = 0u; i < DSP_EP_BLOCK_SAMPLES; i++) {
            uint32_t v = (uint32_t)raw[i * 4u + 0u] |
                         ((uint32_t)raw[i * 4u + 1u] << 8) |
                         ((uint32_t)raw[i * 4u + 2u] << 16) |
                         ((uint32_t)raw[i * 4u + 3u] << 24);
            ch_buf[ch][i] = (v >> 8) & DSP56_MASK24;
        }
    }

    /* Toggle ping-pong offset (bit 8: 0 <-> 0x100) for next EP frame. */
    pram[ep->pingpong_pram_addr] = (pp_word_off ^ 0x100u) & DSP56_MASK24;

    bool apply_pre = dsp_mem_read_x(mem, ep->config_xram_base + ep->config_prescale_idx) != 0u;
    uint32_t pre_gain = dsp_mem_read_x(mem, ep->config_xram_base + ep->config_prescale_gain_idx);

    const uint32_t *ptrs[DSP_PARAMS_EP_CHANS];
    for (uint32_t ch = 0u; ch < DSP_PARAMS_EP_CHANS; ch++) {
        ptrs[ch] = ch_buf[ch];
    }

    uint32_t out_l[DSP_EP_BLOCK_SAMPLES];
    uint32_t out_r[DSP_EP_BLOCK_SAMPLES];
    if (mode == 2u) {
        dsp_block_ep_stereo(ep, ptrs, out_l, out_r, apply_pre, pre_gain);
    } else {
        dsp_block_ep_mono(ep, ptrs, out_l, out_r, apply_pre, pre_gain);
    }

    DspEpMeterOut meter;
    dsp_block_ep_peak_rms(out_l, out_r, &meter);
    if (ep->peak_rms_pram_base + 3u < pram_words) {
        pram[ep->peak_rms_pram_base + 0u] = meter.peak_l & DSP56_MASK24;
        pram[ep->peak_rms_pram_base + 1u] = meter.peak_r & DSP56_MASK24;
        pram[ep->peak_rms_pram_base + 2u] = meter.rms_l & DSP56_MASK24;
        pram[ep->peak_rms_pram_base + 3u] = meter.rms_r & DSP56_MASK24;
    }

    /* Write outputs to EP XRAM and interleave for FIFO 0 + headroom snoop. */
    uint32_t snoop[DSP_EP_BLOCK_SAMPLES * 2u];
    uint8_t fifo_bytes[DSP_EP_BLOCK_SAMPLES * 2u * 2u];
    for (uint32_t i = 0u; i < DSP_EP_BLOCK_SAMPLES; i++) {
        dsp_mem_write_x(mem, ep->out_xram_l + i, out_l[i]);
        dsp_mem_write_x(mem, ep->out_xram_r + i, out_r[i]);
        snoop[i * 2u + 0u] = out_l[i] & DSP56_MASK24;
        snoop[i * 2u + 1u] = out_r[i] & DSP56_MASK24;
        uint16_t l16 = (uint16_t)(out_l[i] >> 8);
        uint16_t r16 = (uint16_t)(out_r[i] >> 8);
        fifo_bytes[i * 4u + 0u] = (uint8_t)(l16 & 0xFFu);
        fifo_bytes[i * 4u + 1u] = (uint8_t)((l16 >> 8) & 0xFFu);
        fifo_bytes[i * 4u + 2u] = (uint8_t)(r16 & 0xFFu);
        fifo_bytes[i * 4u + 3u] = (uint8_t)((r16 >> 8) & 0xFFu);
    }

    if (snoop_cb) {
        snoop_cb(cb_opaque, snoop);
    }
    if (fifo_write) {
        fifo_write(cb_opaque, fifo_bytes, 0u, sizeof(fifo_bytes));
    }
    return true;
}
