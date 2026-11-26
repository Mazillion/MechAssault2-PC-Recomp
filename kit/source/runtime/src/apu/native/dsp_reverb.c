/*
 * Generic parameterised 2:1-decimated 4x4 FDN reverb + ramp sequencer.
 *
 * Portable C99, exact DSP56300 fixed-point arithmetic via dsp56k_arith.h.
 * Zero program-specific constants: all coefficients, scales, ramp counts,
 * shifts, and memory layouts come from DspFdnReverbParams and live XRAM.
 */

#include "dsp_reverb.h"

#include <string.h>

void dsp_reverb_reset(DspFdnReverbState *state)
{
    if (state) {
        memset(state, 0, sizeof(*state));
    }
}

static uint32_t *rev_xptr(DspMemView *m, uint32_t addr)
{
    addr &= 0xFFFFu;
    if (addr >= 0x1400u && addr < 0x1400u + m->mixbuf_size) {
        return &m->mixbuf[addr - 0x1400u];
    }
    if (addr >= 0x0C00u && addr < 0x0C00u + m->mixbuf_size) {
        return &m->mixbuf[addr - 0x0C00u];
    }
    return &m->xram[addr & (m->xram_size - 1u)];
}

/* Circular 24-bit scratch DMA list runner (format=2, 4-byte LE words). */
static void rev_run_dma_chain(DspMemView *m, uint32_t head_addr)
{
    if (!m->scratch_rw) {
        return;
    }
    uint32_t cur = head_addr & DSP56_MASK24;
    uint8_t io_buf[64];

    while ((cur & 0x4000u) == 0u) {
        uint32_t idx = cur & 0x3FFFu;
        uint32_t next_node = m->xram[idx + 0u];
        uint32_t ctrl      = m->xram[idx + 1u];
        uint32_t words     = m->xram[idx + 2u];
        uint32_t dsp_off   = m->xram[idx + 3u];
        uint32_t scr_off   = m->xram[idx + 4u];
        uint32_t scr_base  = m->xram[idx + 5u];
        uint32_t scr_len   = m->xram[idx + 6u] + 1u;

        cur = next_node;
        bool to_scratch = (ctrl & 0x2u) != 0u;
        bool writeback  = (ctrl & 0x10u) != 0u;
        uint32_t *dsp_buf = rev_xptr(m, dsp_off);
        uint32_t rem_bytes = words * 4u;
        uint32_t sample_pos = 0u;

        if (scr_off >= scr_len) {
            scr_off = 0u;
        }

        while (rem_bytes > 0u) {
            uint32_t avail = scr_len - scr_off;
            uint32_t chunk = (rem_bytes < avail) ? rem_bytes : avail;
            if (chunk > sizeof(io_buf)) {
                chunk = (uint32_t)sizeof(io_buf);
            }
            uint32_t nwords = chunk >> 2;

            if (to_scratch) {
                for (uint32_t k = 0u; k < nwords; k++) {
                    uint32_t v = dsp_buf[sample_pos + k] & DSP56_MASK24;
                    io_buf[k * 4u + 0u] = (uint8_t)(v & 0xFFu);
                    io_buf[k * 4u + 1u] = (uint8_t)((v >> 8) & 0xFFu);
                    io_buf[k * 4u + 2u] = (uint8_t)((v >> 16) & 0xFFu);
                    io_buf[k * 4u + 3u] = 0u;
                }
                m->scratch_rw(m->scratch_opaque, io_buf, scr_base + scr_off, chunk, true);
            } else {
                m->scratch_rw(m->scratch_opaque, io_buf, scr_base + scr_off, chunk, false);
                for (uint32_t k = 0u; k < nwords; k++) {
                    uint32_t v = (uint32_t)io_buf[k * 4u + 0u] |
                                 ((uint32_t)io_buf[k * 4u + 1u] << 8) |
                                 ((uint32_t)io_buf[k * 4u + 2u] << 16);
                    dsp_buf[sample_pos + k] = v & DSP56_MASK24;
                }
            }

            sample_pos += nwords;
            scr_off += chunk;
            if (scr_off >= scr_len) {
                scr_off = 0u;
            }
            rem_bytes -= chunk;
        }

        if (writeback) {
            m->xram[idx + 4u] = scr_off & DSP56_MASK24;
        }
    }
}

static void vec16_scale(uint32_t *buf, uint32_t gain)
{
    for (uint32_t i = 0u; i < 16u; i++) {
        buf[i] = dsp56_read24(dsp56_mul(buf[i], gain, false), DSP56_SCALE_NONE);
    }
}

static void vec16_macr_acc(const uint32_t *src, uint32_t *dst, uint32_t gain)
{
    for (uint32_t i = 0u; i < 16u; i++) {
        dsp56_acc_t a = dsp56_mac(dsp56_from_w24(dst[i]), src[i], gain, false);
        dst[i] = dsp56_read24(dsp56_rnd(a, DSP56_SCALE_NONE), DSP56_SCALE_NONE);
    }
}

static void vec16_add_inplace(const uint32_t *src, uint32_t *dst)
{
    for (uint32_t i = 0u; i < 16u; i++) {
        dsp56_acc_t a = dsp56_add(dsp56_from_w24(dst[i]), dsp56_from_w24(src[i]));
        dst[i] = dsp56_read24(a, DSP56_SCALE_NONE);
    }
}

static void vec16_sum2(const uint32_t *s0, const uint32_t *s1, uint32_t *dst)
{
    for (uint32_t i = 0u; i < 16u; i++) {
        dsp56_acc_t a = dsp56_add(dsp56_from_w24(s1[i]), dsp56_from_w24(s0[i]));
        dst[i] = dsp56_read24(a, DSP56_SCALE_NONE);
    }
}

static void vec16_lpf1(uint32_t *buf, uint32_t *lpf_state)
{
    uint32_t z  = lpf_state[0];
    uint32_t a1 = lpf_state[1];
    uint32_t b0 = lpf_state[2];
    for (uint32_t i = 0u; i < 16u; i++) {
        dsp56_acc_t acc = dsp56_add(dsp56_mul(a1, z, false), dsp56_mul(b0, buf[i], false));
        z = dsp56_read24(acc, DSP56_SCALE_NONE);
        buf[i] = z;
    }
    lpf_state[0] = z;
}

static void rev_set_tap(uint32_t *xram, uint32_t wr_desc, uint32_t rd_desc, uint32_t delay)
{
    dsp56_acc_t acc = dsp56_sub(dsp56_from_w24(xram[wr_desc + 4u]), dsp56_from_w24(delay));
    /* Clear lower 4 bits of MSP (16-byte DMA alignment). */
    acc &= 0x00FFFFFFF0FFFFFFull;
    dsp56_acc_t ring_sz = dsp56_add(dsp56_from_w24(xram[wr_desc + 6u]), dsp56_from_w24(1u));
    while (dsp56_sext56(acc) < 0) {
        acc = dsp56_add(acc, ring_sz);
    }
    xram[rd_desc + 4u] = dsp56_read24(acc, DSP56_SCALE_NONE);
}

static void rev_set_tap_batch(uint32_t *xram, uint32_t wr_desc, uint32_t rd_desc,
                              uint32_t tbl_addr, uint32_t base_off,
                              uint32_t n, uint32_t desc_stride)
{
    for (uint32_t i = 0u; i < n; i++) {
        uint32_t d = dsp56_read24(
            dsp56_add(dsp56_from_w24(xram[tbl_addr + i]), dsp56_from_w24(base_off)),
            DSP56_SCALE_NONE);
        rev_set_tap(xram, wr_desc, rd_desc + i * desc_stride, d);
    }
}

static uint32_t rev_link_descs(uint32_t *xram, uint32_t start, uint32_t ctrl,
                               uint32_t n, uint32_t words, uint32_t stride)
{
    uint32_t prev = start;
    uint32_t cur = start;
    for (uint32_t i = 0u; i < n; i++) {
        xram[prev + 0u] = cur & DSP56_MASK24;
        xram[cur + 1u]  = ctrl & DSP56_MASK24;
        xram[cur + 2u]  = words & DSP56_MASK24;
        xram[cur + 4u]  = 0u;
        prev = cur;
        cur += stride;
    }
    xram[prev + 0u] = 0x4000u;
    return cur;
}

static void rev_init_buffers(uint32_t *xram, uint32_t r5, const DspFdnReverbParams *p)
{
    uint32_t *tbl = &xram[r5 + p->work_buf_off];
    uint32_t addr = tbl[0];
    for (uint32_t idx = 0u; idx < p->work_buf_count; idx++) {
        tbl[idx] = addr & DSP56_MASK24;
        addr = (addr + p->work_buf_stride) & DSP56_MASK24;
    }
}

static void rev_update_dyn_taps(uint32_t *xram, uint32_t r5, const DspFdnReverbParams *p)
{
    uint32_t stride = p->desc_stride;
    uint32_t rd_step = p->dyn0_taps_per_line * stride;
    for (uint32_t line = 0u; line < p->dyn0_lines; line++) {
        rev_set_tap_batch(xram,
                          r5 + p->dyn0_wr_off + line * stride,
                          r5 + p->dyn0_rd_off + line * rd_step,
                          r5 + p->dyn0_tbl_off + line * p->dyn0_taps_per_line,
                          0u, p->dyn0_taps_per_line, stride);
    }
    for (uint32_t idx = 0u; idx < p->dyn1_count; idx++) {
        uint32_t delay = xram[r5 + p->dyn1_tbl_off + idx];
        rev_set_tap(xram,
                    r5 + p->dyn1_wr_off + idx * stride,
                    r5 + p->dyn1_rd_off + idx * stride,
                    delay);
    }
}

static void rev_init_all(uint32_t *xram, uint32_t r5, const DspFdnReverbParams *p)
{
    uint32_t stride = p->desc_stride;
    uint32_t *base = &xram[r5];

    /* Partition circular scratch into contiguous delay lines. */
    uint32_t addr = base[p->scratch_base_off];
    base[p->line_tbl_off] = addr;
    for (uint32_t idx = 1u; idx < p->line_tbl_count; idx++) {
        uint32_t prev_mask = base[p->line_tbl_off + (idx - 1u) * 2u + 1u];
        addr = (addr + prev_mask + 1u) & DSP56_MASK24;
        base[p->line_tbl_off + idx * 2u] = addr;
    }

    for (uint32_t idx = 0u; idx < 10u; idx++) {
        base[p->elliptic_xram_off + idx] = p->elliptic_coeffs[idx] & DSP56_MASK24;
    }

    rev_init_buffers(xram, r5, p);

    for (uint32_t idx = 0u; idx < p->ramp_count; idx++) {
        base[p->ramp_cur_off + idx] = base[p->ramp_tgt_off + idx];
    }
    base[p->ramp_step_off]   = DSP56_MASK24;
    base[p->xfade_phase_off] = 0u;
    base[p->xfade_mask_off]  = 0u;

    uint32_t rd_start = rev_link_descs(xram, r5 + p->wr_desc_off, p->wr_desc_ctrl,
                                       p->wr_desc_count, p->desc_words, stride);
    rev_link_descs(xram, rd_start, p->rd_desc_ctrl,
                   p->rd_desc_count, p->desc_words, stride);

    /* Assign DSP work-buffer addresses to write descriptors. */
    uint32_t wpos = r5 + p->wr_dsp_ptr_off;
    for (uint32_t run = 0u; run < p->wr_buf_run_count; run++) {
        const DspReverbWrBufRun *rg = &p->wr_buf_runs[run];
        uint32_t buf_addr = base[rg->xram_off];
        for (uint32_t k = 0u; k < rg->count; k++) {
            xram[wpos] = buf_addr;
            wpos += stride;
            buf_addr = (buf_addr + rg->step) & DSP56_MASK24;
        }
    }

    /* Assign DSP work-buffer addresses to read descriptors. */
    uint32_t rpos = r5 + p->rd_dsp_ptr_off;
    uint32_t rbuf = base[p->work_buf_off];
    for (uint32_t k = 0u; k < p->rd_desc_count; k++) {
        xram[rpos] = rbuf;
        rpos += stride;
        rbuf = (rbuf + p->work_buf_stride) & DSP56_MASK24;
    }

    /* Bind read descriptors to scratch delay-line bases and masks. */
    uint32_t d = r5 + p->rd_desc_off;
    uint32_t line_tbl = r5 + p->line_tbl_off;
    for (uint32_t k = 0u; k < p->rd_bind_shared_count; k++) {
        xram[d + 5u] = xram[line_tbl];
        xram[d + 6u] = xram[line_tbl + 1u];
        d += stride;
    }
    for (uint32_t k = 0u; k < p->rd_bind_pair_lines; k++) {
        uint32_t lb = xram[line_tbl++];
        uint32_t lm = xram[line_tbl++];
        for (uint32_t t = 0u; t < p->rd_bind_pair_taps; t++) {
            xram[d + 5u] = lb;
            xram[d + 6u] = lm;
            d += stride;
        }
    }
    for (uint32_t k = 0u; k < p->rd_bind_tail_count; k++) {
        xram[d + 5u] = xram[line_tbl++];
        xram[d + 6u] = xram[line_tbl++];
        d += stride;
    }

    /* Bind write descriptors 1-to-1 to scratch delay lines. */
    d = r5 + p->wr_desc_off;
    line_tbl = r5 + p->line_tbl_off;
    for (uint32_t k = 0u; k < p->wr_desc_count; k++) {
        xram[d + 5u] = xram[line_tbl++];
        xram[d + 6u] = xram[line_tbl++];
        d += stride;
    }

    /* Bind static tap groups: early primary, early secondary, diffuser, stereo. */
    rev_set_tap_batch(xram, r5 + p->st_er0_wr_off, r5 + p->st_er0_rd_off,
                      r5 + p->st_er0_tbl_off, 0u, p->st_er0_count, stride);
    rev_set_tap_batch(xram, r5 + p->st_er1_wr_off, r5 + p->st_er1_rd_off,
                      r5 + p->st_er1_tbl_off, base[p->st_er1_base_off],
                      p->st_er1_count, stride);
    for (uint32_t k = 0u; k < p->st_diff_count; k++) {
        rev_set_tap(xram,
                    r5 + p->st_diff_wr_off + k * stride,
                    r5 + p->st_diff_rd_off + k * stride,
                    base[p->st_diff_tbl_off + k]);
    }
    uint32_t st_delay = base[p->st_stereo_delay_off];
    for (uint32_t k = 0u; k < p->st_stereo_count; k++) {
        rev_set_tap(xram,
                    r5 + p->st_stereo_wr_off + k * stride,
                    r5 + p->st_stereo_rd_off + k * stride,
                    st_delay);
    }

    rev_update_dyn_taps(xram, r5, p);
}

static void rev_step_ramp(uint32_t *xram, uint32_t r5, const DspFdnReverbParams *p)
{
    uint32_t *st = &xram[r5];
    int32_t step_idx = dsp56_sext24(st[p->ramp_step_off]);
    if (step_idx < 0) {
        return;
    }
    if ((uint32_t)step_idx == p->ramp_frames) {
        for (uint32_t i = 0u; i < p->ramp_count; i++) {
            st[p->ramp_cur_off + i] = st[p->ramp_tgt_off + i];
        }
        st[p->ramp_step_off] = DSP56_MASK24;
        return;
    }
    st[p->ramp_step_off] = (uint32_t)(step_idx + 1) & DSP56_MASK24;
    for (uint32_t i = 0u; i < p->ramp_count; i++) {
        dsp56_acc_t cur = dsp56_from_w24(st[p->ramp_cur_off + i]);
        dsp56_acc_t tgt = dsp56_from_w24(st[p->ramp_tgt_off + i]);
        uint32_t delta = dsp56_read24(dsp56_sub(cur, tgt), DSP56_SCALE_NONE);
        dsp56_acc_t scaled = dsp56_mul(p->ramp_factor, delta, false);
        st[p->ramp_cur_off + i] = dsp56_read24(dsp56_add(tgt, scaled), DSP56_SCALE_NONE);
    }
}

static void rev_step_crossfade(DspMemView *m, uint32_t r5, const DspFdnReverbParams *p)
{
    uint32_t *st = &m->xram[r5];
    uint32_t active_mask = st[p->xfade_mask_off];
    if (active_mask == 0u) {
        return;
    }
    uint32_t phase = st[p->xfade_phase_off];
    if (phase == 0u) {
        if (active_mask & (1u << p->xfade_bits[0])) {
            st[p->xfade_tbl_off]    = (r5 + p->st_er0_tbl_off) & DSP56_MASK24;
            st[p->xfade_wr_off]     = (r5 + p->st_er0_wr_off) & DSP56_MASK24;
            st[p->xfade_rd_off]     = (r5 + p->st_er0_rd_off) & DSP56_MASK24;
            st[p->xfade_wr_inc_off] = 0u;
        } else if (active_mask & (1u << p->xfade_bits[1])) {
            uint32_t src_tbl = (r5 + p->st_er1_tbl_off) & DSP56_MASK24;
            uint32_t dst_tbl = (r5 + p->xfade_er1_tmp_off) & DSP56_MASK24;
            uint32_t er_base = st[p->st_er1_base_off];
            st[p->xfade_wr_off]     = (r5 + p->st_er1_wr_off) & DSP56_MASK24;
            st[p->xfade_rd_off]     = (r5 + p->st_er1_rd_off) & DSP56_MASK24;
            st[p->xfade_tbl_off]    = dst_tbl;
            st[p->xfade_wr_inc_off] = 0u;
            for (uint32_t k = 0u; k < p->st_er1_count; k++) {
                dsp56_acc_t sum = dsp56_add(dsp56_from_w24(m->xram[src_tbl + k]),
                                            dsp56_from_w24(er_base));
                m->xram[dst_tbl + k] = dsp56_read24(sum, DSP56_SCALE_NONE);
            }
        } else if (active_mask & (1u << p->xfade_bits[2])) {
            st[p->xfade_tbl_off]    = (r5 + p->st_diff_tbl_off) & DSP56_MASK24;
            st[p->xfade_wr_off]     = (r5 + p->st_diff_wr_off) & DSP56_MASK24;
            st[p->xfade_rd_off]     = (r5 + p->st_diff_rd_off) & DSP56_MASK24;
            st[p->xfade_wr_inc_off] = p->desc_stride & DSP56_MASK24;
        } else if (active_mask & (1u << p->xfade_bits[3])) {
            uint32_t tmp_s = (r5 + p->xfade_stereo_tmp_off) & DSP56_MASK24;
            st[p->xfade_wr_off]     = (r5 + p->st_stereo_wr_off) & DSP56_MASK24;
            st[p->xfade_rd_off]     = (r5 + p->st_stereo_rd_off) & DSP56_MASK24;
            st[p->xfade_tbl_off]    = tmp_s;
            st[p->xfade_wr_inc_off] = p->desc_stride & DSP56_MASK24;
            for (uint32_t k = 0u; k < p->st_stereo_count; k++) {
                m->xram[tmp_s + k] = st[p->st_stereo_delay_off];
            }
        } else if (active_mask & (1u << p->xfade_bits[4])) {
            st[p->ramp_step_off]   = DSP56_MASK24;
            st[p->xfade_phase_off] = 0u;
            st[p->xfade_mask_off]  = dsp56_read24(dsp56_asl(dsp56_from_w24(active_mask), 1),
                                                  DSP56_SCALE_NONE);
            return;
        } else {
            st[p->xfade_rd_off] = (st[p->xfade_rd_off] + p->desc_stride) & DSP56_MASK24;
            st[p->xfade_wr_off] = (st[p->xfade_wr_off] + st[p->xfade_wr_inc_off]) & DSP56_MASK24;
        }
        st[p->xfade_step_off] = p->xfade_fade_out_step & DSP56_MASK24;
        st[p->xfade_gain_off] = p->xfade_init_gain & DSP56_MASK24;
    } else if (phase == p->xfade_phase_mid) {
        st[p->xfade_tbl_off] = (st[p->xfade_tbl_off] + 1u) & DSP56_MASK24;
        /* Match interpreter's unconditional clr a on IFcc. */
        rev_set_tap(m->xram, st[p->xfade_wr_off], st[p->xfade_rd_off], 0u);
        st[p->xfade_step_off] = p->xfade_fade_in_step & DSP56_MASK24;
    } else if (phase == p->xfade_phase_end) {
        st[p->xfade_phase_off] = 0u;
        st[p->xfade_mask_off]  = dsp56_read24(dsp56_asl(dsp56_from_w24(active_mask), 1),
                                              DSP56_SCALE_NONE);
        return;
    }

    uint32_t target_desc = st[p->xfade_rd_off];
    uint32_t *samples = rev_xptr(m, m->xram[target_desc + 3u]);
    dsp56_acc_t gain_acc  = dsp56_from_w24(st[p->xfade_gain_off]);
    dsp56_acc_t gain_step = dsp56_from_w24(st[p->xfade_step_off]);
    for (uint32_t k = 0u; k < p->work_buf_stride; k++) {
        uint32_t w = dsp56_read24(gain_acc, DSP56_SCALE_NONE);
        samples[k] = dsp56_read24(dsp56_mul(w, samples[k], false), DSP56_SCALE_NONE);
        gain_acc = dsp56_add(gain_acc, gain_step);
    }
    st[p->xfade_gain_off]  = dsp56_read24(gain_acc, DSP56_SCALE_NONE);
    st[p->xfade_phase_off] = dsp56_read24(
        dsp56_add(dsp56_from_w24(st[p->xfade_phase_off]), dsp56_from_w24(p->work_buf_stride)),
        DSP56_SCALE_NONE);
}

static void rev_mix_pair_4ch(const uint32_t *gains, const uint32_t *er,
                             const uint32_t *fdn, const uint32_t *refl,
                             uint32_t *dst, uint32_t y0, uint32_t y1, int shift)
{
    uint32_t g0 = gains[0], g1 = gains[1];
    uint32_t y1h = dsp56_read24(dsp56_asr_emu(dsp56_from_w24(y1), 1), DSP56_SCALE_NONE);
    for (uint32_t i = 0u; i < 16u; i++) {
        dsp56_acc_t b = dsp56_mul(er[16u + i], g1, false);
        dsp56_acc_t a = dsp56_mul(er[i], g0, false);
        /* Match interpreter's emu_macr_p_x1_y0_b (no rounding on B's FDN MAC). */
        b = dsp56_mac(b, fdn[16u + i], y0, false);
        a = dsp56_rnd(dsp56_mac(a, fdn[i], y0, false), DSP56_SCALE_NONE);
        b = dsp56_rnd(dsp56_mac(b, y1h, refl[i], false), DSP56_SCALE_NONE);
        a = dsp56_rnd(dsp56_mac(a, y1h, refl[i], false), DSP56_SCALE_NONE);
        dst[16u + i] = dsp56_read24(dsp56_asl(b, shift), DSP56_SCALE_NONE);
        dst[i]       = dsp56_read24(dsp56_asl(a, shift), DSP56_SCALE_NONE);
    }
}

static void rev_mix_single_2ch(const uint32_t *gains, const uint32_t *er,
                               const uint32_t *fdn, const uint32_t *refl,
                               uint32_t *dst, uint32_t y0, uint32_t y1, int shift)
{
    uint32_t g0 = gains[0], g1 = gains[1];
    for (uint32_t i = 0u; i < 16u; i++) {
        dsp56_acc_t a = dsp56_mul(er[16u + i], g1, false);
        a = dsp56_rnd(dsp56_mac(a, er[i], g0, false), DSP56_SCALE_NONE);
        a = dsp56_rnd(dsp56_mac(a, fdn[16u + i], y0, false), DSP56_SCALE_NONE);
        a = dsp56_rnd(dsp56_mac(a, fdn[i], y0, false), DSP56_SCALE_NONE);
        a = dsp56_rnd(dsp56_mac(a, y1, refl[i], false), DSP56_SCALE_NONE);
        dst[i] = dsp56_read24(dsp56_asl(a, shift), DSP56_SCALE_NONE);
    }
}

void dsp_block_fdn_reverb(DspMemView *mem, const DspGpStage *st,
                          const DspParamSet *ps, DspFdnReverbState *state,
                          uint32_t nsamples)
{
    (void)ps;
    (void)state;
    if (!mem || !st || nsamples < 32u) {
        return;
    }
    const DspFdnReverbParams *p = &st->u.fdn_reverb;
    if (p->work_buf_count < 31u || p->work_buf_count > DSP_PARAMS_REV_MAX_WBUF) {
        return;
    }
    uint32_t *xram = mem->xram;
    uint32_t r5 = st->xram_base;
    uint32_t *base = &xram[r5];

    /* One-time initialization if flags bit 0 is clear. */
    uint32_t flags = base[p->flags_xram_off];
    if ((flags & 1u) == 0u) {
        base[p->flags_xram_off] = flags | 1u;
        rev_init_all(xram, r5, p);
    }

    /* Check dynamic parameter update trigger flag. */
    flags = base[p->flags_xram_off];
    if (flags & (1u << p->ramp_trigger_bit)) {
        base[p->flags_xram_off] = flags & ~(1u << p->ramp_trigger_bit);
        rev_init_buffers(xram, r5, p);
        base[p->ramp_step_off]   = 0u;
        base[p->xfade_phase_off] = 0u;
        base[p->xfade_mask_off]  = 1u;
        rev_update_dyn_taps(xram, r5, p);
    }

    /* Read circular scratch taps into work buffers. */
    rev_run_dma_chain(mem, r5 + p->rd_desc_off);

    /* Input scale, 1-pole HF damping LPF, 2:1 decimation. */
    uint32_t *in_buf = rev_xptr(mem, base[p->in_ptr_off]);
    vec16_scale(in_buf + 0u,  p->input_scale);
    vec16_scale(in_buf + 16u, p->input_scale);
    vec16_lpf1(in_buf + 0u,  &base[p->input_lpf_off]);
    vec16_lpf1(in_buf + 16u, &base[p->input_lpf_off]);
    for (uint32_t i = 0u; i < 16u; i++) {
        in_buf[i] = in_buf[i * 2u];
    }

    /* Advance gain smoother & tap crossfader. */
    rev_step_ramp(xram, r5, p);
    rev_step_crossfade(mem, r5, p);

    uint32_t *wbuf[DSP_PARAMS_REV_MAX_WBUF];
    for (uint32_t k = 0u; k < p->work_buf_count; k++) {
        wbuf[k] = rev_xptr(mem, base[p->work_buf_off + k]);
    }

    /* Early reflections & short diffusers. */
    uint32_t n_fdn = p->fdn_count;
    for (uint32_t i = 0u; i < n_fdn; i++) {
        vec16_add_inplace(wbuf[0], wbuf[1u + i]);
    }
    for (uint32_t i = 0u; i < n_fdn; i++) {
        vec16_macr_acc(wbuf[21u + i], wbuf[1u + i], base[p->diff_fb_off + i]);
    }
    for (uint32_t ch = 0u; ch < n_fdn; ch++) {
        vec16_macr_acc(wbuf[5u + ch * 2u + 0u], wbuf[25u + ch],
                       base[p->er_gain_off + ch * 2u + 0u]);
        vec16_macr_acc(wbuf[5u + ch * 2u + 1u], wbuf[25u + ch],
                       base[p->er_gain_off + ch * 2u + 1u]);
    }

    vec16_sum2(wbuf[14], wbuf[15], wbuf[9]);
    vec16_sum2(wbuf[13], wbuf[16], wbuf[10]);
    vec16_add_inplace(wbuf[17], wbuf[9]);
    vec16_add_inplace(wbuf[18], wbuf[10]);
    vec16_add_inplace(wbuf[20], wbuf[9]);
    vec16_add_inplace(wbuf[19], wbuf[10]);

    vec16_sum2(wbuf[9], wbuf[10], wbuf[11]);
    vec16_scale(wbuf[11], base[p->er_to_fdn_gain_off]);
    vec16_scale(wbuf[9],  base[p->late_scale_off]);
    vec16_scale(wbuf[10], base[p->late_scale_off]);

    vec16_add_inplace(wbuf[29], wbuf[9]);
    vec16_add_inplace(wbuf[30], wbuf[10]);
    memcpy(wbuf[29], wbuf[9],  16u * sizeof(uint32_t));
    memcpy(wbuf[30], wbuf[10], 16u * sizeof(uint32_t));

    vec16_lpf1(wbuf[9],  &base[p->stereo_lpf0_off]);
    vec16_lpf1(wbuf[10], &base[p->stereo_lpf1_off]);
    for (uint32_t i = 0u; i < p->er_lpf_count; i++) {
        vec16_lpf1(wbuf[14u + i * 2u], &base[p->er_lpf_off + i * p->lpf_stride]);
    }

    /* 4x4 orthogonal FDN matrix (sliding 4-word window over 7 weights). */
    for (uint32_t ch = 0u; ch < n_fdn; ch++) {
        const uint32_t *weights = &base[p->fdn_mat_off - ch];
        for (uint32_t i = 0u; i < 16u; i++) {
            dsp56_acc_t acc = 0ull;
            for (uint32_t k = 0u; k < n_fdn; k++) {
                acc = dsp56_rnd(dsp56_mac(acc, weights[k], wbuf[25u + k][i], false),
                                DSP56_SCALE_NONE);
            }
            wbuf[5u + ch][i] = dsp56_read24(acc, DSP56_SCALE_NONE);
        }
    }

    for (uint32_t ch = 0u; ch < n_fdn; ch++) {
        vec16_add_inplace(wbuf[11], wbuf[5u + ch]);
        vec16_lpf1(wbuf[5u + ch], &base[p->fdn_lpf_off + ch * p->lpf_stride]);
    }

    memcpy(wbuf[0], in_buf, 16u * sizeof(uint32_t));

    /* Output mix & 2:1 ZOH upsample accumulate onto output mixbins. */
    uint32_t out_ch = base[p->out_ch_off];
    uint32_t y0 = base[p->mix_gain_y0_off];
    uint32_t y1 = base[p->mix_gain_y1_off];
    int oshift = (int)p->out_shift;
    if (out_ch == 4u) {
        rev_mix_pair_4ch(&base[p->mix_gain_pair0_off], wbuf[1], wbuf[25], wbuf[29], wbuf[21],
                         y0, y1, oshift);
        rev_mix_pair_4ch(&base[p->mix_gain_pair1_off], wbuf[3], wbuf[27], wbuf[30], wbuf[23],
                         y0, y1, oshift);
    } else {
        rev_mix_single_2ch(&base[p->mix_gain_pair0_off], wbuf[1], wbuf[25], wbuf[29], wbuf[21],
                           y0, y1, oshift);
        rev_mix_single_2ch(&base[p->mix_gain_pair1_off], wbuf[3], wbuf[27], wbuf[30], wbuf[22],
                           y0, y1, oshift);
    }

    uint32_t *up = wbuf[27];
    uint32_t start_idx = (out_ch == 4u) ? 0u : 2u;
    static const uint32_t out_order[4] = { 2u, 3u, 0u, 1u };
    for (uint32_t idx = start_idx; idx < 4u; idx++) {
        uint32_t ch = out_order[idx];
        uint32_t *dst = rev_xptr(mem, base[p->out_ptr_off + ch]);
        const uint32_t *src = wbuf[21u + ch];
        for (uint32_t i = 0u; i < 16u; i++) {
            up[i * 2u + 0u] = src[i];
            up[i * 2u + 1u] = src[i];
        }
        vec16_add_inplace(up + 0u,  dst + 0u);
        vec16_add_inplace(up + 16u, dst + 16u);
    }

    /* Write updated delay lines back to circular scratch. */
    rev_run_dma_chain(mem, r5 + p->wr_desc_off);
}
