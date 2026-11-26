/*
 * Generic parameterised GP DSP building block implementations.
 *
 * Portable C99, exact DSP56300 fixed-point arithmetic via dsp56k_arith.h.
 * Every mutable gain, coefficient, delay length, and routing pointer is read
 * from live XRAM at its extracted offset on each frame.
 */

#include "dsp_blocks.h"

#include <string.h>

void dsp_block_splitter(DspMemView *mem, const DspGpStage *st, uint32_t nsamples)
{
    if (!mem || !st) {
        return;
    }
    const DspSplitterParams *p = &st->u.splitter;
    uint32_t base = st->xram_base;
    uint32_t flags = dsp_mem_read_x(mem, base + p->flags_off);
    if ((flags & 1u) == 0u) {
        flags |= 1u;
        dsp_mem_write_x(mem, base + p->flags_off, flags);
    }
    uint32_t nout = dsp_mem_read_x(mem, base + p->num_outs_off);
    if (nout == 0u) {
        return;
    }
    if (nout > DSP_PARAMS_MAX_OUTS) {
        nout = DSP_PARAMS_MAX_OUTS;
    }
    uint32_t in_addr = dsp_mem_read_x(mem, base + p->in_addr_off);
    bool accumulate = (flags & (1u << p->mix_bit)) != 0u;

    for (uint32_t ch = 0u; ch < nout; ch++) {
        uint32_t dst_base = dsp_mem_read_x(mem, base + p->out_addrs_off + ch);
        uint32_t gain = dsp_mem_read_x(mem, base + p->gains_off + ch) & DSP56_MASK24;
        for (uint32_t i = 0u; i < nsamples; i++) {
            uint32_t src = dsp_mem_read_x(mem, in_addr + i);
            dsp56_acc_t acc = dsp56_mul(src, gain, false);
            if (accumulate) {
                uint32_t cur = dsp_mem_read_x(mem, dst_base + i);
                acc = dsp56_add(acc, dsp56_from_w24(cur));
            }
            uint32_t out = dsp56_read24(acc, DSP56_SCALE_NONE);
            dsp_mem_write_x(mem, dst_base + i, out);
        }
    }
}

void dsp_block_mix2to1(DspMemView *mem, const DspGpStage *st, uint32_t nsamples)
{
    if (!mem || !st) {
        return;
    }
    const DspMix2To1Params *p = &st->u.mix2to1;
    uint32_t base = st->xram_base;
    uint32_t flags = dsp_mem_read_x(mem, base + p->flags_off);
    if ((flags & 1u) == 0u) {
        flags |= 1u;
        dsp_mem_write_x(mem, base + p->flags_off, flags);
    }
    uint32_t in_a_addr = dsp_mem_read_x(mem, base + p->in_a_off);
    uint32_t in_b_addr = dsp_mem_read_x(mem, base + p->in_b_off);
    uint32_t out_addr  = dsp_mem_read_x(mem, base + p->out_off);
    uint32_t ga = dsp_mem_read_x(mem, base + p->gain_a_off) & DSP56_MASK24;
    uint32_t gb = dsp_mem_read_x(mem, base + p->gain_b_off) & DSP56_MASK24;
    bool accumulate = (flags & (1u << p->mix_bit)) != 0u;

    for (uint32_t i = 0u; i < nsamples; i++) {
        uint32_t sa = dsp_mem_read_x(mem, in_a_addr + i);
        uint32_t sb = dsp_mem_read_x(mem, in_b_addr + i);
        dsp56_acc_t acc = dsp56_mul(sa, ga, false);
        acc = dsp56_mac(acc, sb, gb, false);
        if (accumulate) {
            uint32_t cur = dsp_mem_read_x(mem, out_addr + i);
            acc = dsp56_add(acc, dsp56_from_w24(cur));
        }
        uint32_t out = dsp56_read24(acc, DSP56_SCALE_NONE);
        dsp_mem_write_x(mem, out_addr + i, out);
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
    uint32_t base = st->xram_base;
    uint32_t flags = dsp_mem_read_x(mem, base + p->flags_off);
    if ((flags & 1u) == 0u) {
        flags |= 1u;
        dsp_mem_write_x(mem, base + p->flags_off, flags);
        dsp_mem_write_x(mem, base + p->mid_gain_off, p->mid_gain_init & DSP56_MASK24);
    }

    uint32_t in_addr  = dsp_mem_read_x(mem, base + p->in_addr_off);
    uint32_t out_addr = dsp_mem_read_x(mem, base + p->out_addr_off);
    uint32_t mid_gain = dsp_mem_read_x(mem, base + p->mid_gain_off) & DSP56_MASK24;
    bool accumulate   = (flags & (1u << p->mix_bit)) != 0u;

    uint32_t bq1[5];
    uint32_t bq2[5];
    for (uint32_t k = 0u; k < 5u; k++) {
        bq1[k] = dsp_mem_read_x(mem, base + p->bq1_off + k) & DSP56_MASK24;
        bq2[k] = dsp_mem_read_x(mem, base + p->bq2_off + k) & DSP56_MASK24;
    }

    for (uint32_t i = 0u; i < nsamples; i++) {
        uint32_t x0 = dsp_mem_read_x(mem, in_addr + i);
        uint32_t y1 = 0u;
        run_df1_biquad(x0, bq1,
                       &state->x1_z1, &state->x1_z2,
                       &state->y1_z1, &state->y1_z2,
                       p->stage1_scale, &y1);

        dsp56_acc_t mid = dsp56_from_w24(y1);
        if (p->pre_shift > 0u) {
            mid = dsp56_asl(mid, (int)p->pre_shift);
        }
        uint32_t mid_w = dsp56_read24(mid, DSP56_SCALE_NONE);
        dsp56_acc_t gained = dsp56_mul(mid_w, mid_gain, false);
        uint32_t x2 = dsp56_read24(gained, DSP56_SCALE_NONE);

        uint32_t y2 = 0u;
        dsp56_acc_t acc2 = run_df1_biquad(x2, bq2,
                                          &state->x2_z1, &state->x2_z2,
                                          &state->y2_z1, &state->y2_z2,
                                          p->stage2_scale, &y2);

        if (accumulate) {
            uint32_t cur = dsp_mem_read_x(mem, out_addr + i);
            acc2 = dsp56_add(acc2, dsp56_from_w24(cur));
        }
        uint32_t out = dsp56_read24(acc2, p->out_scale);
        dsp_mem_write_x(mem, out_addr + i, out);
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
    uint32_t base = st->xram_base;
    uint32_t flags = dsp_mem_read_x(mem, base + p->flags_off);
    uint32_t y_base = dsp_mem_read_x(mem, base + p->y_base_off);
    uint32_t y_size = dsp_mem_read_x(mem, base + p->y_size_off);
    if (y_size == 0u) {
        return;
    }
    if ((flags & 1u) == 0u) {
        flags |= 1u;
        dsp_mem_write_x(mem, base + p->flags_off, flags);
        dsp_mem_write_x(mem, base + p->wr_off, y_base);
        dsp_mem_write_x(mem, base + p->y_end_off, y_base + y_size);
        dsp_mem_write_x(mem, base + p->in_ptr_off, dsp_mem_read_x(mem, base + p->in_src_off));
        dsp_mem_write_x(mem, base + p->mod_ptr_off, dsp_mem_read_x(mem, base + p->mod_src_off));
        dsp_mem_write_x(mem, base + p->out_ptr_off, dsp_mem_read_x(mem, base + p->out_src_off));
    }
    uint32_t wr       = dsp_mem_read_x(mem, base + p->wr_off);
    uint32_t y_end    = dsp_mem_read_x(mem, base + p->y_end_off);
    uint32_t in_addr  = dsp_mem_read_x(mem, base + p->in_ptr_off);
    uint32_t mod_addr = dsp_mem_read_x(mem, base + p->mod_ptr_off);
    uint32_t out_addr = dsp_mem_read_x(mem, base + p->out_ptr_off);
    uint32_t wet_gain = dsp_mem_read_x(mem, base + p->wet_gain_off);
    uint32_t depth    = dsp_mem_read_x(mem, base + p->depth_off);
    bool mix_out      = (flags & (1u << p->mix_bit)) != 0u;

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
        uint32_t next_wr = (wr + 1u) & 0xFFFFu;
        wr = (next_wr > y_end) ? y_base : next_wr;

        uint32_t dst_addr = out_addr + i;
        if (mix_out) {
            out_acc = dsp56_add(out_acc, dsp56_from_w24(dsp_mem_read_x(mem, dst_addr)));
        }
        dsp_mem_write_x(mem, dst_addr, dsp56_read24(out_acc, DSP56_SCALE_NONE));
    }
    dsp_mem_write_x(mem, base + p->wr_off, wr);
}

void dsp_block_xtalk(DspMemView *mem, const DspGpStage *st,
                     DspXtalkState *state, uint32_t nsamples)
{
    if (!mem || !st || !state) {
        return;
    }
    const DspXtalkParams *p = &st->u.xtalk;
    uint32_t base = st->xram_base;
    uint32_t flags = dsp_mem_read_x(mem, base + p->flags_xram_off);
    if ((flags & 1u) == 0u) {
        flags |= 1u;
        dsp_mem_write_x(mem, base + p->flags_xram_off, flags);
        dsp_mem_write_x(mem, base + p->iir_a1_off, p->iir_a1_init & DSP56_MASK24);
        dsp_mem_write_x(mem, base + p->iir_b0_off, p->iir_b0_init & DSP56_MASK24);
    }
    bool enabled = (flags & (1u << p->enable_bit)) != 0u;
    uint32_t iir_a1 = dsp_mem_read_x(mem, base + p->iir_a1_off) & DSP56_MASK24;
    uint32_t iir_b0 = dsp_mem_read_x(mem, base + p->iir_b0_off) & DSP56_MASK24;
    uint32_t dlen = p->delay_len;
    if (dlen == 0u || dlen > 64u) {
        return;
    }

    for (uint32_t pair = 0u; pair < p->num_pairs && pair < 2u; pair++) {
        uint32_t in_l_addr  = dsp_mem_read_x(mem, base + p->in_addrs_off + pair * 2u);
        uint32_t in_r_addr  = dsp_mem_read_x(mem, base + p->in_addrs_off + pair * 2u + 1u);
        uint32_t out_l_addr = dsp_mem_read_x(mem, base + p->out_addrs_off + pair * 2u);
        uint32_t out_r_addr = dsp_mem_read_x(mem, base + p->out_addrs_off + pair * 2u + 1u);
        uint32_t pos = state->pos[pair];
        uint32_t fl  = state->iir_l[pair];
        uint32_t fr  = state->iir_r[pair];

        for (uint32_t i = 0u; i < nsamples; i++) {
            /* 1-pole IIR on delayed post-crossfeed channels (L->R and R->L). */
            dsp56_acc_t acc_r = dsp56_add(dsp56_mul(iir_a1, fl, false),
                                          dsp56_mul(iir_b0, state->delay_l[pair][pos], false));
            fl = dsp56_read24(acc_r, DSP56_SCALE_NONE);

            dsp56_acc_t acc_l = dsp56_add(dsp56_mul(iir_a1, fr, false),
                                          dsp56_mul(iir_b0, state->delay_r[pair][pos], false));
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
    uint32_t base = st->xram_base;
    uint32_t flags = dsp_mem_read_x(mem, base + p->flags_off);
    if ((flags & 1u) == 0u) {
        dsp_mem_write_x(mem, base + p->flags_off, flags | 1u);
        dsp_mem_write_x(mem, base + p->phase_off, 1u);
    }
    uint32_t in_addr  = dsp_mem_read_x(mem, base + p->in_addr_off);
    uint32_t out_addr = dsp_mem_read_x(mem, base + p->out_addr_off);
    uint32_t phase    = dsp_mem_read_x(mem, base + p->phase_off);
    uint32_t ratio    = dsp_mem_read_x(mem, base + p->ratio_off);
    uint32_t gain     = dsp_mem_read_x(mem, base + p->gain_xram_off) & DSP56_MASK24;
    if (ratio == 0u) {
        return;
    }

    uint8_t dma_buf[32 * 4];
    uint32_t out_count = 0u;

    for (uint32_t i = 0u; i < nsamples; i++) {
        uint32_t s = dsp_mem_read_x(mem, in_addr + i);
        if (phase >= ratio) {
            phase = 0u;
            dsp56_acc_t acc = dsp56_mul(s, gain, false);
            uint32_t s_trunc = dsp56_read24(acc, DSP56_SCALE_NONE);
            dsp56_acc_t add_term = dsp56_from_w24(s_trunc);
            for (uint32_t k = 0u; k < p->post_mul_count; k++) {
                acc = dsp56_add(acc, add_term);
            }
            uint32_t out = dsp56_read24(acc, DSP56_SCALE_NONE);
            dsp_mem_write_x(mem, out_addr + out_count, out);

            uint32_t w = out << 8;
            dma_buf[out_count * 4u + 0u] = (uint8_t)(w & 0xFFu);
            dma_buf[out_count * 4u + 1u] = (uint8_t)((w >> 8) & 0xFFu);
            dma_buf[out_count * 4u + 2u] = (uint8_t)((w >> 16) & 0xFFu);
            dma_buf[out_count * 4u + 3u] = (uint8_t)((w >> 24) & 0xFFu);
            out_count++;
        }
        phase++;
    }
    dsp_mem_write_x(mem, base + p->phase_off, phase);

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
