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
                              uint32_t tbl_addr, uint32_t base_off, uint32_t n)
{
    for (uint32_t i = 0u; i < n; i++) {
        uint32_t d = dsp56_read24(
            dsp56_add(dsp56_from_w24(xram[tbl_addr + i]), dsp56_from_w24(base_off)),
            DSP56_SCALE_NONE);
        rev_set_tap(xram, wr_desc, rd_desc + i * 7u, d);
    }
}

static uint32_t rev_link_descs(uint32_t *xram, uint32_t start, uint32_t ctrl, uint32_t n)
{
    uint32_t prev = start;
    uint32_t cur = start;
    for (uint32_t i = 0u; i < n; i++) {
        xram[prev + 0u] = cur & DSP56_MASK24;
        xram[cur + 1u]  = ctrl & DSP56_MASK24;
        xram[cur + 2u]  = 16u;
        xram[cur + 4u]  = 0u;
        prev = cur;
        cur += 7u;
    }
    xram[prev + 0u] = 0x4000u;
    return cur;
}

static void rev_init_buffers(uint32_t *xram, uint32_t r5)
{
    uint32_t p = xram[r5 + 11u];
    for (uint32_t i = 0u; i < 31u; i++) {
        xram[r5 + 11u + i] = p & DSP56_MASK24;
        p = (p + 16u) & DSP56_MASK24;
    }
}

static void rev_update_dyn_taps(uint32_t *xram, uint32_t r5)
{
    uint32_t tbl = r5 + 0x4Cu;
    uint32_t wr  = r5 + 0xBDu;
    uint32_t rd  = r5 + 0x17Au;
    for (uint32_t i = 0u; i < 4u; i++) {
        rev_set_tap_batch(xram, wr + i * 7u, rd + i * 14u, tbl + i * 2u, 0u, 2u);
    }
    for (uint32_t i = 0u; i < 4u; i++) {
        rev_set_tap(xram, r5 + 0xF5u + i * 7u, r5 + 0x1CEu + i * 7u, xram[r5 + 0x9Bu + i]);
    }
}

static void rev_init_all(uint32_t *xram, uint32_t r5, const DspFdnReverbParams *p)
{
    uint32_t addr = xram[r5 + 0u];
    xram[r5 + 0x2Au] = addr;
    for (uint32_t i = 0u; i < 13u; i++) {
        addr = (addr + xram[r5 + 0x2Bu + i * 2u] + 1u) & DSP56_MASK24;
        xram[r5 + 0x2Cu + i * 2u] = addr;
    }

    for (uint32_t i = 0u; i < 10u; i++) {
        xram[r5 + 0xB3u + i] = p->elliptic_coeffs[i] & DSP56_MASK24;
    }

    rev_init_buffers(xram, r5);
    for (uint32_t i = 0u; i < 6u; i++) {
        xram[r5 + 0x1F8u + i] = xram[r5 + 0x63u + i];
    }
    xram[r5 + 526u] = DSP56_MASK24;
    xram[r5 + 511u] = 0u;
    xram[r5 + 510u] = 0u;

    uint32_t rd_start = rev_link_descs(xram, r5 + 0xBDu, 0x4BD2u, 14u);
    rev_link_descs(xram, rd_start, 0x4BD0u, 31u);

    uint32_t wpos = r5 + 0xC0u;
    xram[wpos] = xram[r5 + 11u]; wpos += 7u;
    uint32_t cur = xram[r5 + 25u];
    for (uint32_t i = 0u; i < 3u; i++) {
        xram[wpos] = cur; wpos += 7u; cur = (cur + 32u) & DSP56_MASK24;
    }
    cur = xram[r5 + 12u];
    for (uint32_t i = 0u; i < 8u; i++) {
        xram[wpos] = cur; wpos += 7u; cur = (cur + 16u) & DSP56_MASK24;
    }
    cur = xram[r5 + 20u];
    for (uint32_t i = 0u; i < 2u; i++) {
        xram[wpos] = cur; wpos += 7u; cur = (cur + 16u) & DSP56_MASK24;
    }

    uint32_t rpos = r5 + 0x122u;
    cur = xram[r5 + 11u];
    for (uint32_t i = 0u; i < 31u; i++) {
        xram[rpos] = cur; rpos += 7u; cur = (cur + 16u) & DSP56_MASK24;
    }

    uint32_t d = r5 + 0x11Fu;
    uint32_t line_tbl = r5 + 0x2Au;
    for (uint32_t i = 0u; i < 13u; i++) {
        xram[d + 5u] = xram[line_tbl];
        xram[d + 6u] = xram[line_tbl + 1u];
        d += 7u;
    }
    for (uint32_t i = 0u; i < 4u; i++) {
        uint32_t lb = xram[line_tbl++];
        uint32_t lm = xram[line_tbl++];
        for (uint32_t j = 0u; j < 2u; j++) {
            xram[d + 5u] = lb; xram[d + 6u] = lm; d += 7u;
        }
    }
    for (uint32_t i = 0u; i < 10u; i++) {
        xram[d + 5u] = xram[line_tbl++];
        xram[d + 6u] = xram[line_tbl++];
        d += 7u;
    }

    d = r5 + 0xBDu;
    line_tbl = r5 + 0x2Au;
    for (uint32_t i = 0u; i < 14u; i++) {
        xram[d + 5u] = xram[line_tbl++];
        xram[d + 6u] = xram[line_tbl++];
        d += 7u;
    }

    /* Bind static tap groups: early primary, early secondary, diffuser, stereo. */
    {
        uint32_t *base_x = &xram[r5];
        rev_set_tap_batch(xram, r5 + 0xBDu, r5 + 0x11Fu, r5 + 0x46u, 0u, 5u);
        rev_set_tap_batch(xram, r5 + 0xBDu, r5 + 0x142u, r5 + 0x93u, base_x[75u], 8u);
        uint32_t k;
        for (k = 0u; k < 4u; k++) {
            uint32_t wr_d = r5 + 0xD9u + k * 7u;
            uint32_t rd_d = r5 + 0x1B2u + k * 7u;
            rev_set_tap(xram, wr_d, rd_d, base_x[0x54u + k]);
        }
        uint32_t st_delay = base_x[88u];
        for (k = 0u; k < 2u; k++) {
            uint32_t wr_d = r5 + 0x111u + k * 7u;
            uint32_t rd_d = r5 + 0x1EAu + k * 7u;
            rev_set_tap(xram, wr_d, rd_d, st_delay);
        }
    }
    rev_update_dyn_taps(xram, r5);
}

static void rev_step_ramp(uint32_t *xram, uint32_t r5, const DspFdnReverbParams *p)
{
    uint32_t *st = &xram[r5];
    int32_t step_idx = dsp56_sext24(st[526u]);
    if (step_idx < 0) {
        return;
    }
    if ((uint32_t)step_idx == p->ramp_frames) {
        for (uint32_t i = 0u; i < 6u; i++) {
            st[0x1F8u + i] = st[0x63u + i];
        }
        st[526u] = DSP56_MASK24;
        return;
    }
    st[526u] = (uint32_t)(step_idx + 1) & DSP56_MASK24;
    for (uint32_t i = 0u; i < 6u; i++) {
        dsp56_acc_t cur = dsp56_from_w24(st[0x1F8u + i]);
        dsp56_acc_t tgt = dsp56_from_w24(st[0x63u + i]);
        uint32_t delta = dsp56_read24(dsp56_sub(cur, tgt), DSP56_SCALE_NONE);
        dsp56_acc_t scaled = dsp56_mul(p->ramp_factor, delta, false);
        st[0x1F8u + i] = dsp56_read24(dsp56_add(tgt, scaled), DSP56_SCALE_NONE);
    }
}

static void rev_step_crossfade(DspMemView *m, uint32_t r5)
{
    uint32_t *st = &m->xram[r5];
    uint32_t active_mask = st[510u];
    if (active_mask == 0u) {
        return;
    }
    uint32_t phase = st[511u];
    if (phase == 0u) {
        if (active_mask & 1u) {
            uint32_t p = (r5 + 0x46u) & DSP56_MASK24;
            st[517u] = p;
            st[515u] = (p + 0x77u) & DSP56_MASK24;
            st[514u] = (st[515u] + 0x62u) & DSP56_MASK24;
            st[516u] = 0u;
        } else if (active_mask & (1u << 5)) {
            uint32_t wr_base = (r5 + 0xBDu) & DSP56_MASK24;
            uint32_t rd_base = (wr_base + 0x85u) & DSP56_MASK24;
            uint32_t src_tbl = (rd_base - 0xAFu) & DSP56_MASK24;
            uint32_t dst_tbl = (src_tbl + 0x173u) & DSP56_MASK24;
            uint32_t er_base = st[75u];
            st[515u] = wr_base;
            st[514u] = rd_base;
            st[517u] = dst_tbl;
            st[516u] = 0u;
            for (uint32_t k = 0u; k < 8u; k++) {
                dsp56_acc_t sum = dsp56_add(dsp56_from_w24(m->xram[src_tbl + k]),
                                            dsp56_from_w24(er_base));
                m->xram[dst_tbl + k] = dsp56_read24(sum, DSP56_SCALE_NONE);
            }
        } else if (active_mask & (1u << 13)) {
            uint32_t p = (r5 + 0x54u) & DSP56_MASK24;
            st[517u] = p;
            st[515u] = (p + 0x85u) & DSP56_MASK24;
            st[514u] = (st[515u] + 0xD9u) & DSP56_MASK24;
            st[516u] = 7u;
        } else if (active_mask & (1u << 17)) {
            uint32_t wr_s = (r5 + 0x111u) & DSP56_MASK24;
            uint32_t rd_s = (wr_s + 0xD9u) & DSP56_MASK24;
            uint32_t tmp_s = (rd_s + 0x1Cu) & DSP56_MASK24;
            st[515u] = wr_s;
            st[514u] = rd_s;
            st[517u] = tmp_s;
            st[516u] = 7u;
            m->xram[tmp_s + 0u] = st[88u];
            m->xram[tmp_s + 1u] = st[88u];
        } else if (active_mask & (1u << 19)) {
            st[526u] = DSP56_MASK24;
            st[511u] = 0u;
            st[510u] = dsp56_read24(dsp56_asl(dsp56_from_w24(active_mask), 1), DSP56_SCALE_NONE);
            return;
        } else {
            st[514u] = (st[514u] + 7u) & DSP56_MASK24;
            st[515u] = (st[515u] + st[516u]) & DSP56_MASK24;
        }
        st[512u] = 0xFF0000u;
        st[513u] = 0x7F0000u;
    } else if (phase == 0x80u) {
        st[517u] = (st[517u] + 1u) & DSP56_MASK24;
        /* Match interpreter's unconditional clr a on IFcc. */
        rev_set_tap(m->xram, st[515u], st[514u], 0u);
        st[512u] = 0x010000u;
    } else if (phase == 0x100u) {
        st[511u] = 0u;
        st[510u] = dsp56_read24(dsp56_asl(dsp56_from_w24(active_mask), 1), DSP56_SCALE_NONE);
        return;
    }

    uint32_t target_desc = st[514u];
    uint32_t *samples = rev_xptr(m, m->xram[target_desc + 3u]);
    dsp56_acc_t gain_acc = dsp56_from_w24(st[513u]);
    dsp56_acc_t gain_step = dsp56_from_w24(st[512u]);
    for (uint32_t k = 0u; k < 16u; k++) {
        uint32_t w = dsp56_read24(gain_acc, DSP56_SCALE_NONE);
        samples[k] = dsp56_read24(dsp56_mul(w, samples[k], false), DSP56_SCALE_NONE);
        gain_acc = dsp56_add(gain_acc, gain_step);
    }
    st[513u] = dsp56_read24(gain_acc, DSP56_SCALE_NONE);
    st[511u] = dsp56_read24(dsp56_add(dsp56_from_w24(st[511u]), dsp56_from_w24(16u)),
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
    uint32_t *xram = mem->xram;
    uint32_t r5 = st->xram_base;

    /* One-time initialization if flags bit 0 is clear. */
    uint32_t flags = xram[r5 + p->flags_xram_off];
    if ((flags & 1u) == 0u) {
        xram[r5 + p->flags_xram_off] = flags | 1u;
        rev_init_all(xram, r5, p);
    }

    /* Check dynamic parameter update trigger flag. */
    flags = xram[r5 + p->flags_xram_off];
    if (flags & (1u << p->ramp_trigger_bit)) {
        xram[r5 + p->flags_xram_off] = flags & ~(1u << p->ramp_trigger_bit);
        rev_init_buffers(xram, r5);
        xram[r5 + 526u] = 0u;
        xram[r5 + 511u] = 0u;
        xram[r5 + 510u] = 1u;
        rev_update_dyn_taps(xram, r5);
    }

    /* Read 31 circular scratch taps into work buffers. */
    rev_run_dma_chain(mem, r5 + 0x11Fu);

    /* Input scale, 1-pole HF damping LPF, 2:1 decimation. */
    uint32_t *in_buf = rev_xptr(mem, xram[r5 + 5u]);
    vec16_scale(in_buf + 0u,  p->input_scale);
    vec16_scale(in_buf + 16u, p->input_scale);
    vec16_lpf1(in_buf + 0u,  &xram[r5 + p->input_lpf_a1_off]);
    vec16_lpf1(in_buf + 16u, &xram[r5 + p->input_lpf_a1_off]);
    for (uint32_t i = 0u; i < 16u; i++) {
        in_buf[i] = in_buf[i * 2u];
    }

    /* Advance gain smoother & tap crossfader. */
    rev_step_ramp(xram, r5, p);
    rev_step_crossfade(mem, r5);

    uint32_t *wbuf[31];
    for (uint32_t k = 0u; k < 31u; k++) {
        wbuf[k] = rev_xptr(mem, xram[r5 + 11u + k]);
    }

    /* Early reflections & short diffusers. */
    for (uint32_t i = 0u; i < 4u; i++) {
        vec16_add_inplace(wbuf[0], wbuf[1u + i]);
    }
    for (uint32_t i = 0u; i < 4u; i++) {
        vec16_macr_acc(wbuf[21u + i], wbuf[1u + i], xram[r5 + 0x8Fu + i]);
    }
    for (uint32_t ch = 0u; ch < 4u; ch++) {
        vec16_macr_acc(wbuf[5u + ch * 2u + 0u], wbuf[25u + ch], xram[r5 + 0x59u + ch * 2u + 0u]);
        vec16_macr_acc(wbuf[5u + ch * 2u + 1u], wbuf[25u + ch], xram[r5 + 0x59u + ch * 2u + 1u]);
    }

    vec16_sum2(wbuf[14], wbuf[15], wbuf[9]);
    vec16_sum2(wbuf[13], wbuf[16], wbuf[10]);
    vec16_add_inplace(wbuf[17], wbuf[9]);
    vec16_add_inplace(wbuf[18], wbuf[10]);
    vec16_add_inplace(wbuf[20], wbuf[9]);
    vec16_add_inplace(wbuf[19], wbuf[10]);

    vec16_sum2(wbuf[9], wbuf[10], wbuf[11]);
    vec16_scale(wbuf[11], xram[r5 + 98u]);
    vec16_scale(wbuf[9],  xram[r5 + 97u]);
    vec16_scale(wbuf[10], xram[r5 + 97u]);

    vec16_add_inplace(wbuf[29], wbuf[9]);
    vec16_add_inplace(wbuf[30], wbuf[10]);
    memcpy(wbuf[29], wbuf[9],  16u * sizeof(uint32_t));
    memcpy(wbuf[30], wbuf[10], 16u * sizeof(uint32_t));

    vec16_lpf1(wbuf[9],  &xram[r5 + 0x82u]);
    vec16_lpf1(wbuf[10], &xram[r5 + 0x85u]);
    vec16_lpf1(wbuf[14], &xram[r5 + 0x6Du]);
    vec16_lpf1(wbuf[16], &xram[r5 + 0x70u]);
    vec16_lpf1(wbuf[18], &xram[r5 + 0x73u]);

    /* 4x4 orthogonal FDN matrix (sliding 4-word window over 7 weights). */
    for (uint32_t ch = 0u; ch < 4u; ch++) {
        uint32_t woff = r5 + 0x8Bu - ch;
        for (uint32_t i = 0u; i < 16u; i++) {
            dsp56_acc_t acc = 0ull;
            for (uint32_t k = 0u; k < 4u; k++) {
                acc = dsp56_rnd(dsp56_mac(acc, xram[woff + k], wbuf[25u + k][i], false),
                                DSP56_SCALE_NONE);
            }
            wbuf[5u + ch][i] = dsp56_read24(acc, DSP56_SCALE_NONE);
        }
    }

    for (uint32_t ch = 0u; ch < 4u; ch++) {
        vec16_add_inplace(wbuf[11], wbuf[5u + ch]);
        vec16_lpf1(wbuf[5u + ch], &xram[r5 + 0x76u + ch * 3u]);
    }

    memcpy(wbuf[0], in_buf, 16u * sizeof(uint32_t));

    /* Output mix & 2:1 ZOH upsample accumulate onto output mixbins. */
    uint32_t out_ch = xram[r5 + 105u];
    uint32_t y0 = xram[r5 + 508u];
    uint32_t y1 = xram[r5 + 509u];
    int oshift = (int)p->out_shift;
    if (out_ch == 4u) {
        rev_mix_pair_4ch(&xram[r5 + 0x1F8u], wbuf[1], wbuf[25], wbuf[29], wbuf[21], y0, y1, oshift);
        rev_mix_pair_4ch(&xram[r5 + 0x1FAu], wbuf[3], wbuf[27], wbuf[30], wbuf[23], y0, y1, oshift);
    } else {
        rev_mix_single_2ch(&xram[r5 + 0x1F8u], wbuf[1], wbuf[25], wbuf[29], wbuf[21], y0, y1, oshift);
        rev_mix_single_2ch(&xram[r5 + 0x1FAu], wbuf[3], wbuf[27], wbuf[30], wbuf[22], y0, y1, oshift);
    }

    uint32_t *up = wbuf[27];
    uint32_t n_out = (out_ch == 4u) ? 4u : 2u;
    static const uint32_t out_order[4] = { 2u, 3u, 0u, 1u };
    for (uint32_t idx = (n_out == 4u ? 0u : 2u); idx < 4u; idx++) {
        uint32_t ch = out_order[idx];
        uint32_t *dst = rev_xptr(mem, xram[r5 + 7u + ch]);
        const uint32_t *src = wbuf[21u + ch];
        for (uint32_t i = 0u; i < 16u; i++) {
            up[i * 2u + 0u] = src[i];
            up[i * 2u + 1u] = src[i];
        }
        vec16_add_inplace(up + 0u,  dst + 0u);
        vec16_add_inplace(up + 16u, dst + 16u);
    }

    /* Write 14 updated delay lines back to circular scratch. */
    rev_run_dma_chain(mem, r5 + 0xBDu);
}
