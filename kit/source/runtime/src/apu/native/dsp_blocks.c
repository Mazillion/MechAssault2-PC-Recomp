/*
 * Generic parameterised GP DSP building block implementations.
 *
 * Portable C99, exact DSP56300 fixed-point arithmetic via dsp56k_arith.h.
 */

#include "dsp_blocks.h"

#include <string.h>

void dsp_block_splitter(DspMemView *mem, const DspSplitterParams *p, uint32_t nsamples)
{
    if (!mem || !p || p->num_outs == 0u) {
        return;
    }
    uint32_t nout = p->num_outs;
    if (nout > DSP_PARAMS_MAX_OUTS) {
        nout = DSP_PARAMS_MAX_OUTS;
    }
    for (uint32_t ch = 0u; ch < nout; ch++) {
        uint32_t dst_base = p->out_addrs[ch];
        uint32_t gain = p->gains[ch] & DSP56_MASK24;
        for (uint32_t i = 0u; i < nsamples; i++) {
            uint32_t src = dsp_mem_read_x(mem, p->in_addr + i);
            dsp56_acc_t acc = dsp56_mul(src, gain, false);
            if (!p->overwrite) {
                uint32_t cur = dsp_mem_read_x(mem, dst_base + i);
                acc = dsp56_add(acc, dsp56_from_w24(cur));
            }
            uint32_t out = dsp56_read24(acc, DSP56_SCALE_NONE);
            dsp_mem_write_x(mem, dst_base + i, out);
        }
    }
}

void dsp_block_mix2to1(DspMemView *mem, const DspMix2To1Params *p, uint32_t nsamples)
{
    if (!mem || !p) {
        return;
    }
    uint32_t ga = p->gain_a & DSP56_MASK24;
    uint32_t gb = p->gain_b & DSP56_MASK24;
    for (uint32_t i = 0u; i < nsamples; i++) {
        uint32_t sa = dsp_mem_read_x(mem, p->in_a_addr + i);
        uint32_t sb = dsp_mem_read_x(mem, p->in_b_addr + i);
        dsp56_acc_t acc = dsp56_mul(sa, ga, false);
        acc = dsp56_mac(acc, sb, gb, false);
        if (p->accumulate) {
            uint32_t cur = dsp_mem_read_x(mem, p->out_addr + i);
            acc = dsp56_add(acc, dsp56_from_w24(cur));
        }
        uint32_t out = dsp56_read24(acc, DSP56_SCALE_NONE);
        dsp_mem_write_x(mem, p->out_addr + i, out);
    }
}

static dsp56_acc_t run_df1_biquad(uint32_t x0, const uint32_t c[5],
                                  uint32_t *xz1, uint32_t *xz2,
                                  uint32_t *yz1, uint32_t *yz2,
                                  uint32_t scale_mode, uint32_t *y_out)
{
    /* Direct-Form-I: y[n] = b0*x[n] + b1*x[n-1] + b2*x[n-2] + a1*y[n-1] + a2*y[n-2] */
    dsp56_acc_t acc = dsp56_mul(x0, c[0], false);
    acc = dsp56_mac(acc, *xz1, c[1], false);
    acc = dsp56_mac(acc, *xz2, c[2], false);
    acc = dsp56_mac(acc, *yz1, c[3], false);
    acc = dsp56_mac(acc, *yz2, c[4], false);

    uint32_t y0 = dsp56_read24(acc, scale_mode);
    *xz2 = *xz1;
    *xz1 = x0;
    *yz2 = *yz1;
    *yz1 = y0;
    if (y_out) {
        *y_out = y0;
    }
    return acc;
}

void dsp_block_dual_biquad(DspMemView *mem, const DspGpStage *st,
                           DspDualBiquadState *state, uint32_t nsamples)
{
    if (!mem || !st || !state) {
        return;
    }
    const DspDualBiquadParams *p = &st->u.dual_biquad;
    for (uint32_t i = 0u; i < nsamples; i++) {
        uint32_t x0 = dsp_mem_read_x(mem, p->in_addr + i);
        uint32_t y1 = 0u;
        run_df1_biquad(x0, p->bq1,
                       &state->x1_z1, &state->x1_z2,
                       &state->y1_z1, &state->y1_z2,
                       p->stage1_scale, &y1);

        dsp56_acc_t mid = dsp56_from_w24(y1);
        if (p->pre_shift > 0u) {
            mid = dsp56_asl(mid, (int)p->pre_shift);
        }
        uint32_t mid_w = dsp56_read24(mid, DSP56_SCALE_NONE);
        dsp56_acc_t gained = dsp56_mul(mid_w, p->mid_gain, false);
        uint32_t x2 = dsp56_read24(gained, DSP56_SCALE_NONE);

        uint32_t y2 = 0u;
        dsp56_acc_t acc2 = run_df1_biquad(x2, p->bq2,
                                          &state->x2_z1, &state->x2_z2,
                                          &state->y2_z1, &state->y2_z2,
                                          p->stage2_scale, &y2);

        if (p->accumulate) {
            uint32_t cur = dsp_mem_read_x(mem, p->out_addr + i);
            acc2 = dsp56_add(acc2, dsp56_from_w24(cur));
        }
        uint32_t out = dsp56_read24(acc2, p->out_scale);
        dsp_mem_write_x(mem, p->out_addr + i, out);
    }
}

void dsp_block_comb_delay(DspMemView *mem, const DspGpStage *st,
                          DspCombState *state, uint32_t nsamples)
{
    (void)state;
    if (!mem || !st) {
        return;
    }
    const DspCombDelayParams *p = &st->u.comb_delay;
    if (p->delay_len == 0u) {
        return;
    }
    uint32_t base = st->xram_base;
    uint32_t flags = dsp_mem_read_x(mem, base + 4u);
    uint32_t y_base = dsp_mem_read_x(mem, base + 2u);
    uint32_t y_size = dsp_mem_read_x(mem, base + 3u);
    if (y_size == 0u) {
        y_base = st->yram_base;
        y_size = p->delay_len;
    }
    if ((flags & 1u) == 0u) {
        dsp_mem_write_x(mem, base + 4u, flags | 1u);
        dsp_mem_write_x(mem, base + 10u, y_base);
        dsp_mem_write_x(mem, base + 11u, y_base + y_size);
        dsp_mem_write_x(mem, base + 12u, p->in_addr);
        dsp_mem_write_x(mem, base + 13u, p->mod_addr);
        dsp_mem_write_x(mem, base + 14u, p->out_addr);
    }
    uint32_t wr = dsp_mem_read_x(mem, base + 10u);
    uint32_t y_end = dsp_mem_read_x(mem, base + 11u);
    uint32_t in_addr = dsp_mem_read_x(mem, base + 12u);
    uint32_t mod_addr = dsp_mem_read_x(mem, base + 13u);
    uint32_t out_addr = dsp_mem_read_x(mem, base + 14u);
    uint32_t wet_gain = dsp_mem_read_x(mem, base + 8u);
    uint32_t depth = dsp_mem_read_x(mem, base + 9u);
    bool mix_out = (dsp_mem_read_x(mem, base + 4u) & 2u) != 0u;

    for (uint32_t i = 0u; i < nsamples; i++) {
        uint32_t dry = dsp_mem_read_x(mem, in_addr + i);
        uint32_t mod_s = dsp_mem_read_x(mem, mod_addr + i);

        dsp56_acc_t rd_acc = dsp56_mul(depth, mod_s, false);
        rd_acc = dsp56_sub(rd_acc, dsp56_from_w24(depth));
        rd_acc = dsp56_add(rd_acc, dsp56_from_w24(wr));
        int64_t rd_s = dsp56_sext56(rd_acc);
        int64_t end_s = dsp56_sext56(dsp56_from_w24(y_end));
        int64_t base_s = dsp56_sext56(dsp56_from_w24(y_base));
        if (rd_s > end_s) {
            rd_acc = dsp56_sub(rd_acc, dsp56_from_w24(y_size));
        } else if (rd_s < base_s) {
            rd_acc = dsp56_add(rd_acc, dsp56_from_w24(y_size));
        }
        uint32_t rd = dsp56_read24(rd_acc, DSP56_SCALE_NONE) & 0xFFFFu;

        uint32_t delayed = dsp_mem_read_y(mem, rd);
        dsp56_acc_t out_acc = dsp56_add(dsp56_mul(wet_gain, delayed, false),
                                        dsp56_from_w24(dry));

        dsp_mem_write_y(mem, wr, dry);
        wr = (wr + 1u) & 0xFFFFu;
        if (wr > y_end) {
            wr = y_base;
        }

        if (mix_out) {
            uint32_t cur = dsp_mem_read_x(mem, out_addr + i);
            out_acc = dsp56_add(out_acc, dsp56_from_w24(cur));
        }
        dsp_mem_write_x(mem, out_addr + i,
                        dsp56_read24(out_acc, DSP56_SCALE_NONE));
    }
    dsp_mem_write_x(mem, base + 10u, wr);
}

void dsp_block_xtalk(DspMemView *mem, const DspGpStage *st,
                     DspXtalkState *state, uint32_t nsamples)
{
    if (!mem || !st || !state) {
        return;
    }
    const DspXtalkParams *p = &st->u.xtalk;
    uint32_t flags = dsp_mem_read_x(mem, st->xram_base + p->flags_xram_off);
    bool enabled = (flags & (1u << p->enable_bit)) != 0u;
    uint32_t dlen = p->delay_len;
    if (dlen == 0u || dlen > 64u) {
        return;
    }

    for (uint32_t pair = 0u; pair < p->num_pairs && pair < 2u; pair++) {
        uint32_t in_l_addr  = p->in_addrs[pair * 2u];
        uint32_t in_r_addr  = p->in_addrs[pair * 2u + 1u];
        uint32_t out_l_addr = p->out_addrs[pair * 2u];
        uint32_t out_r_addr = p->out_addrs[pair * 2u + 1u];
        uint32_t pos = state->pos[pair];
        uint32_t fl  = state->iir_l[pair];
        uint32_t fr  = state->iir_r[pair];

        for (uint32_t i = 0u; i < nsamples; i++) {
            /* 1-pole IIR on delayed post-crossfeed channels (L->R and R->L). */
            dsp56_acc_t acc_r = dsp56_add(dsp56_mul(p->iir_a1, fl, false),
                                          dsp56_mul(p->iir_b0, state->delay_l[pair][pos], false));
            fl = dsp56_read24(acc_r, DSP56_SCALE_NONE);

            dsp56_acc_t acc_l = dsp56_add(dsp56_mul(p->iir_a1, fr, false),
                                          dsp56_mul(p->iir_b0, state->delay_r[pair][pos], false));
            fr = dsp56_read24(acc_l, DSP56_SCALE_NONE);

            uint32_t xl = dsp_mem_read_x(mem, in_l_addr + i);
            uint32_t xr = dsp_mem_read_x(mem, in_r_addr + i);

            acc_l = dsp56_add(acc_l, dsp56_from_w24(xl));
            acc_r = dsp56_add(acc_r, dsp56_from_w24(xr));

            state->delay_l[pair][pos] = dsp56_read24(acc_l, DSP56_SCALE_NONE);
            state->delay_r[pair][pos] = dsp56_read24(acc_r, DSP56_SCALE_NONE);

            if (!enabled) {
                acc_l = dsp56_from_w24(xl);
                acc_r = dsp56_from_w24(xr);
            }

            uint32_t cur_l = dsp_mem_read_x(mem, out_l_addr + i);
            uint32_t cur_r = dsp_mem_read_x(mem, out_r_addr + i);
            acc_l = dsp56_add(acc_l, dsp56_from_w24(cur_l));
            acc_r = dsp56_add(acc_r, dsp56_from_w24(cur_r));

            dsp_mem_write_x(mem, out_l_addr + i, dsp56_read24(acc_l, DSP56_SCALE_NONE));
            dsp_mem_write_x(mem, out_r_addr + i, dsp56_read24(acc_r, DSP56_SCALE_NONE));

            pos++;
            if (pos >= dlen) {
                pos = 0u;
            }
        }
        state->pos[pair]   = pos;
        state->iir_l[pair] = fl;
        state->iir_r[pair] = fr;
    }
}

void dsp_block_decimator(DspMemView *mem, const DspGpStage *st,
                         DspDecimState *state, uint32_t nsamples)
{
    if (!mem || !st || !state) {
        return;
    }
    const DspDecimatorParams *p = &st->u.decimator;
    if (p->ratio == 0u) {
        return;
    }
    uint32_t base = st->xram_base;
    uint32_t flags = dsp_mem_read_x(mem, base + 4u);
    if ((flags & 1u) == 0u) {
        dsp_mem_write_x(mem, base + 4u, flags | 1u);
        dsp_mem_write_x(mem, base + 16u, 1u);
    }
    uint32_t phase = dsp_mem_read_x(mem, base + 16u);
    uint32_t ratio = dsp_mem_read_x(mem, base + 7u);
    if (ratio == 0u) {
        ratio = p->ratio;
    }
    uint32_t gain = dsp_mem_read_x(mem, base + p->gain_xram_off);
    if (gain == 0u) {
        gain = p->gain_init;
    }

    uint8_t dma_buf[32 * 4];
    uint32_t out_count = 0u;

    for (uint32_t i = 0u; i < nsamples; i++) {
        uint32_t s = dsp_mem_read_x(mem, p->in_addr + i);
        if (phase >= ratio) {
            phase = 0u;
            dsp56_acc_t acc = dsp56_mul(s, gain, false);
            uint32_t s_trunc = dsp56_read24(acc, DSP56_SCALE_NONE);
            dsp56_acc_t add_term = dsp56_from_w24(s_trunc);
            for (uint32_t k = 0u; k < p->post_mul_count; k++) {
                acc = dsp56_add(acc, add_term);
            }
            uint32_t out = dsp56_read24(acc, DSP56_SCALE_NONE);
            dsp_mem_write_x(mem, p->out_addr + out_count, out);

            uint32_t w = out << 8;
            dma_buf[out_count * 4u + 0u] = (uint8_t)(w & 0xFFu);
            dma_buf[out_count * 4u + 1u] = (uint8_t)((w >> 8) & 0xFFu);
            dma_buf[out_count * 4u + 2u] = (uint8_t)((w >> 16) & 0xFFu);
            dma_buf[out_count * 4u + 3u] = (uint8_t)((w >> 24) & 0xFFu);
            out_count++;
        }
        phase++;
    }
    dsp_mem_write_x(mem, base + 16u, phase);

    if (out_count > 0u && mem->scratch_rw && p->ring_bytes >= 4u) {
        uint32_t bytes = out_count * 4u;
        uint32_t pos = state->ring_pos % p->ring_bytes;
        uint32_t first = p->ring_bytes - pos;
        if (first > bytes) {
            first = bytes;
        }
        mem->scratch_rw(mem->scratch_opaque, dma_buf,
                        st->scratch_base + pos, first, true);
        if (bytes > first) {
            mem->scratch_rw(mem->scratch_opaque, dma_buf + first,
                            st->scratch_base, bytes - first, true);
        }
        state->ring_pos = (pos + bytes) % p->ring_bytes;
    }
}
