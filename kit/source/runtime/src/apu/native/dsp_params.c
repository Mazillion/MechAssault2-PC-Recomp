/*
 * Binary parameter file reader and validator for native DSP blocks.
 *
 * Portable C99, little-endian explicit decoding, no platform headers.
 */

#include "dsp_params.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct ByteReader {
    const uint8_t *p;
    size_t pos;
    size_t len;
    bool err;
} ByteReader;

static uint32_t br_u32(ByteReader *r)
{
    if (r->err || r->len - r->pos < 4u) {
        r->err = true;
        return 0u;
    }
    const uint8_t *b = r->p + r->pos;
    r->pos += 4u;
    return (uint32_t)b[0] |
           ((uint32_t)b[1] << 8) |
           ((uint32_t)b[2] << 16) |
           ((uint32_t)b[3] << 24);
}

static uint64_t br_u64(ByteReader *r)
{
    uint64_t lo = br_u32(r);
    uint64_t hi = br_u32(r);
    return lo | (hi << 32);
}

static void br_bytes(ByteReader *r, uint8_t *dst, size_t n)
{
    if (r->err || r->len - r->pos < n) {
        r->err = true;
        return;
    }
    memcpy(dst, r->p + r->pos, n);
    r->pos += n;
}

static void br_u32_array(ByteReader *r, uint32_t *dst, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        dst[i] = br_u32(r);
    }
}

static void read_stage(ByteReader *r, DspGpStage *st)
{
    memset(st, 0, sizeof(*st));
    st->kind         = br_u32(r);
    st->xram_base    = br_u32(r);
    st->yram_base    = br_u32(r);
    st->scratch_base = br_u32(r);
    st->scratch_size = br_u32(r);
    st->flags_init   = br_u32(r);

    switch (st->kind) {
    case DSP_STAGE_SPLITTER:
        st->u.splitter.in_addr   = br_u32(r);
        st->u.splitter.num_outs  = br_u32(r);
        st->u.splitter.overwrite = br_u32(r);
        br_u32_array(r, st->u.splitter.out_addrs, DSP_PARAMS_MAX_OUTS);
        br_u32_array(r, st->u.splitter.gains, DSP_PARAMS_MAX_OUTS);
        break;

    case DSP_STAGE_DUAL_BIQUAD:
        st->u.dual_biquad.in_addr      = br_u32(r);
        st->u.dual_biquad.out_addr     = br_u32(r);
        st->u.dual_biquad.pre_shift    = br_u32(r);
        st->u.dual_biquad.mid_gain     = br_u32(r);
        br_u32_array(r, st->u.dual_biquad.bq1, 5u);
        br_u32_array(r, st->u.dual_biquad.bq2, 5u);
        st->u.dual_biquad.stage1_scale = br_u32(r);
        st->u.dual_biquad.stage2_scale = br_u32(r);
        st->u.dual_biquad.out_scale    = br_u32(r);
        st->u.dual_biquad.accumulate   = br_u32(r);
        break;

    case DSP_STAGE_COMB_DELAY:
        st->u.comb_delay.in_addr    = br_u32(r);
        st->u.comb_delay.mod_addr   = br_u32(r);
        st->u.comb_delay.out_addr   = br_u32(r);
        st->u.comb_delay.delay_len  = br_u32(r);
        st->u.comb_delay.depth      = br_u32(r);
        st->u.comb_delay.wet_gain   = br_u32(r);
        st->u.comb_delay.dry_gain   = br_u32(r);
        st->u.comb_delay.fb_gain    = br_u32(r);
        st->u.comb_delay.accumulate = br_u32(r);
        break;

    case DSP_STAGE_MIX2TO1:
        st->u.mix2to1.in_a_addr  = br_u32(r);
        st->u.mix2to1.in_b_addr  = br_u32(r);
        st->u.mix2to1.out_addr   = br_u32(r);
        st->u.mix2to1.gain_a     = br_u32(r);
        st->u.mix2to1.gain_b     = br_u32(r);
        st->u.mix2to1.accumulate = br_u32(r);
        break;

    case DSP_STAGE_FDN_REVERB: {
        DspFdnReverbParams *rv = &st->u.fdn_reverb;
        rv->in_addr          = br_u32(r);
        br_u32_array(r, rv->out_addrs, 4u);
        rv->num_lines        = br_u32(r);
        br_u32_array(r, rv->line_offsets, DSP_PARAMS_MAX_LINES);
        br_u32_array(r, rv->line_lengths, DSP_PARAMS_MAX_LINES);
        rv->xram_pool_off    = br_u32(r);
        rv->xram_word_count  = br_u32(r);
        rv->ramp_frames      = br_u32(r);
        rv->ramp_factor      = br_u32(r);
        rv->out_shift        = br_u32(r);
        rv->input_scale      = br_u32(r);
        rv->elliptic_bypass  = br_u32(r);
        br_u32_array(r, rv->elliptic_coeffs, 10u);
        rv->flags_xram_off   = br_u32(r);
        rv->ramp_trigger_bit = br_u32(r);
        rv->input_lpf_off    = br_u32(r);
        rv->fdn_count        = br_u32(r);

        rv->scratch_base_off  = br_u32(r);
        rv->in_ptr_off        = br_u32(r);
        rv->out_ptr_off       = br_u32(r);
        rv->out_ch_off        = br_u32(r);
        rv->work_buf_off      = br_u32(r);
        rv->work_buf_count    = br_u32(r);
        rv->work_buf_stride   = br_u32(r);
        rv->line_tbl_off      = br_u32(r);
        rv->line_tbl_count    = br_u32(r);
        rv->elliptic_xram_off = br_u32(r);

        rv->desc_stride      = br_u32(r);
        rv->desc_words       = br_u32(r);
        rv->wr_desc_off      = br_u32(r);
        rv->wr_desc_ctrl     = br_u32(r);
        rv->wr_desc_count    = br_u32(r);
        rv->rd_desc_off      = br_u32(r);
        rv->rd_desc_ctrl     = br_u32(r);
        rv->rd_desc_count    = br_u32(r);
        rv->wr_dsp_ptr_off   = br_u32(r);
        rv->rd_dsp_ptr_off   = br_u32(r);
        rv->wr_buf_run_count = br_u32(r);
        for (uint32_t j = 0u; j < DSP_PARAMS_REV_WR_RUNS; j++) {
            rv->wr_buf_runs[j].xram_off = br_u32(r);
            rv->wr_buf_runs[j].count    = br_u32(r);
            rv->wr_buf_runs[j].step     = br_u32(r);
        }
        rv->rd_bind_shared_count = br_u32(r);
        rv->rd_bind_pair_lines   = br_u32(r);
        rv->rd_bind_pair_taps    = br_u32(r);
        rv->rd_bind_tail_count   = br_u32(r);

        rv->st_er0_tbl_off = br_u32(r);
        rv->st_er0_wr_off  = br_u32(r);
        rv->st_er0_rd_off  = br_u32(r);
        rv->st_er0_count   = br_u32(r);

        rv->st_er1_tbl_off  = br_u32(r);
        rv->st_er1_wr_off   = br_u32(r);
        rv->st_er1_rd_off   = br_u32(r);
        rv->st_er1_base_off = br_u32(r);
        rv->st_er1_count    = br_u32(r);

        rv->st_diff_tbl_off = br_u32(r);
        rv->st_diff_wr_off  = br_u32(r);
        rv->st_diff_rd_off  = br_u32(r);
        rv->st_diff_count   = br_u32(r);

        rv->st_stereo_wr_off    = br_u32(r);
        rv->st_stereo_rd_off    = br_u32(r);
        rv->st_stereo_delay_off = br_u32(r);
        rv->st_stereo_count     = br_u32(r);

        rv->dyn0_tbl_off       = br_u32(r);
        rv->dyn0_wr_off        = br_u32(r);
        rv->dyn0_rd_off        = br_u32(r);
        rv->dyn0_lines         = br_u32(r);
        rv->dyn0_taps_per_line = br_u32(r);

        rv->dyn1_tbl_off = br_u32(r);
        rv->dyn1_wr_off  = br_u32(r);
        rv->dyn1_rd_off  = br_u32(r);
        rv->dyn1_count   = br_u32(r);

        rv->ramp_tgt_off  = br_u32(r);
        rv->ramp_cur_off  = br_u32(r);
        rv->ramp_count    = br_u32(r);
        rv->ramp_step_off = br_u32(r);

        rv->xfade_mask_off       = br_u32(r);
        rv->xfade_phase_off      = br_u32(r);
        rv->xfade_step_off       = br_u32(r);
        rv->xfade_gain_off       = br_u32(r);
        rv->xfade_rd_off         = br_u32(r);
        rv->xfade_wr_off         = br_u32(r);
        rv->xfade_wr_inc_off     = br_u32(r);
        rv->xfade_tbl_off        = br_u32(r);
        rv->xfade_phase_mid      = br_u32(r);
        rv->xfade_phase_end      = br_u32(r);
        rv->xfade_fade_out_step  = br_u32(r);
        rv->xfade_fade_in_step   = br_u32(r);
        rv->xfade_init_gain      = br_u32(r);
        br_u32_array(r, rv->xfade_bits, DSP_PARAMS_REV_XF_BITS);
        rv->xfade_er1_tmp_off    = br_u32(r);
        rv->xfade_stereo_tmp_off = br_u32(r);

        rv->mix_gain_y0_off = br_u32(r);
        rv->mix_gain_y1_off = br_u32(r);

        rv->op_count = br_u32(r);
        if (rv->op_count > DSP_PARAMS_REV_MAX_OPS) {
            r->err = true;
            break;
        }
        for (uint32_t j = 0u; j < rv->op_count; j++) {
            rv->ops[j].kind      = br_u32(r);
            rv->ops[j].src_a     = br_u32(r);
            rv->ops[j].src_b     = br_u32(r);
            rv->ops[j].dst       = br_u32(r);
            rv->ops[j].param_off = br_u32(r);
        }

        rv->mix_pair_count = br_u32(r);
        if (rv->mix_pair_count > DSP_PARAMS_REV_MAX_MIX) {
            r->err = true;
            break;
        }
        for (uint32_t j = 0u; j < rv->mix_pair_count; j++) {
            rv->mix_pairs[j].gain_off    = br_u32(r);
            rv->mix_pairs[j].er_buf      = br_u32(r);
            rv->mix_pairs[j].fdn_buf     = br_u32(r);
            rv->mix_pairs[j].refl_buf    = br_u32(r);
            rv->mix_pairs[j].dst_buf_4ch = br_u32(r);
            rv->mix_pairs[j].dst_buf_2ch = br_u32(r);
        }

        rv->out_route_count = br_u32(r);
        rv->out_2ch_start   = br_u32(r);
        if (rv->out_route_count > DSP_PARAMS_REV_MAX_OUT ||
            rv->out_2ch_start > rv->out_route_count) {
            r->err = true;
            break;
        }
        for (uint32_t j = 0u; j < rv->out_route_count; j++) {
            rv->out_routes[j].src_buf     = br_u32(r);
            rv->out_routes[j].up_buf      = br_u32(r);
            rv->out_routes[j].out_ptr_off = br_u32(r);
        }
        break;
    }

    case DSP_STAGE_XTALK:
        st->u.xtalk.num_pairs      = br_u32(r);
        st->u.xtalk.delay_len      = br_u32(r);
        st->u.xtalk.iir_a1         = br_u32(r);
        st->u.xtalk.iir_b0         = br_u32(r);
        br_u32_array(r, st->u.xtalk.in_addrs, 4u);
        br_u32_array(r, st->u.xtalk.out_addrs, 4u);
        st->u.xtalk.flags_xram_off = br_u32(r);
        st->u.xtalk.enable_bit     = br_u32(r);
        break;

    case DSP_STAGE_DECIMATOR:
        st->u.decimator.in_addr        = br_u32(r);
        st->u.decimator.out_addr       = br_u32(r);
        st->u.decimator.ratio          = br_u32(r);
        st->u.decimator.gain_init      = br_u32(r);
        st->u.decimator.gain_xram_off  = br_u32(r);
        st->u.decimator.post_mul_count = br_u32(r);
        st->u.decimator.ring_bytes     = br_u32(r);
        break;

    default:
        r->err = true;
        break;
    }
}

static void read_ep(ByteReader *r, DspEpParams *ep)
{
    memset(ep, 0, sizeof(*ep));
    ep->valid = br_u32(r);
    br_u32_array(r, ep->stereo_l_coeffs, DSP_PARAMS_EP_CHANS);
    br_u32_array(r, ep->stereo_r_coeffs, DSP_PARAMS_EP_CHANS);
    br_u32_array(r, ep->mono_coeffs, DSP_PARAMS_EP_CHANS);
    ep->config_xram_base         = br_u32(r);
    ep->config_pl_idx            = br_u32(r);
    ep->config_ac3_idx           = br_u32(r);
    ep->config_mode_idx          = br_u32(r);
    ep->config_prescale_idx      = br_u32(r);
    ep->config_prescale_gain_idx = br_u32(r);
    ep->peak_rms_pram_base       = br_u32(r);
    ep->pingpong_pram_addr       = br_u32(r);
    ep->ring_toc_pram_addr       = br_u32(r);
    ep->out_xram_l               = br_u32(r);
    ep->out_xram_r               = br_u32(r);
    br_u32_array(r, ep->default_config, DSP_PARAMS_EP_CFG_WORDS);
}

bool dsp_params_validate(const DspParamSet *ps)
{
    if (!ps) {
        return false;
    }
    if (ps->magic != DSP_PARAMS_MAGIC || ps->version != DSP_PARAMS_VERSION) {
        return false;
    }
    if (ps->gp_num_stages > DSP_PARAMS_MAX_STAGES) {
        return false;
    }
    if (ps->xram_pool_count > DSP_PARAMS_MAX_XRAM) {
        return false;
    }
    for (uint32_t i = 0; i < ps->gp_num_stages; i++) {
        const DspGpStage *st = &ps->stages[i];
        switch (st->kind) {
        case DSP_STAGE_SPLITTER:
            if (st->u.splitter.num_outs > DSP_PARAMS_MAX_OUTS) {
                return false;
            }
            break;
        case DSP_STAGE_DUAL_BIQUAD:
        case DSP_STAGE_MIX2TO1:
            break;
        case DSP_STAGE_COMB_DELAY:
            if (st->u.comb_delay.delay_len == 0u || st->u.comb_delay.delay_len > 2048u) {
                return false;
            }
            break;
        case DSP_STAGE_XTALK:
            if (st->u.xtalk.num_pairs == 0u || st->u.xtalk.num_pairs > 2u) {
                return false;
            }
            if (st->u.xtalk.delay_len == 0u || st->u.xtalk.delay_len > 256u) {
                return false;
            }
            break;
        case DSP_STAGE_DECIMATOR:
            if (st->u.decimator.ratio == 0u || st->u.decimator.ratio > 32u) {
                return false;
            }
            break;
        case DSP_STAGE_FDN_REVERB: {
            const DspFdnReverbParams *rv = &st->u.fdn_reverb;
            if (rv->num_lines > DSP_PARAMS_MAX_LINES) {
                return false;
            }
            if (rv->xram_pool_off + rv->xram_word_count > ps->xram_pool_count) {
                return false;
            }
            if (rv->work_buf_count == 0u ||
                rv->work_buf_count > DSP_PARAMS_REV_MAX_WBUF) {
                return false;
            }
            if (rv->wr_buf_run_count > DSP_PARAMS_REV_WR_RUNS ||
                rv->desc_stride == 0u) {
                return false;
            }
            if (rv->op_count > DSP_PARAMS_REV_MAX_OPS ||
                rv->mix_pair_count > DSP_PARAMS_REV_MAX_MIX ||
                rv->out_route_count > DSP_PARAMS_REV_MAX_OUT ||
                rv->out_2ch_start > rv->out_route_count) {
                return false;
            }
            for (uint32_t j = 0u; j < rv->op_count; j++) {
                const DspReverbOp *op = &rv->ops[j];
                if (op->dst >= rv->work_buf_count) {
                    return false;
                }
                if ((op->kind == DSP_REV_OP_ADD || op->kind == DSP_REV_OP_SUM2 ||
                     op->kind == DSP_REV_OP_COPY || op->kind == DSP_REV_OP_MACR_ACC) &&
                    op->src_a >= rv->work_buf_count) {
                    return false;
                }
                if (op->kind == DSP_REV_OP_SUM2 && op->src_b >= rv->work_buf_count) {
                    return false;
                }
                if (op->kind == DSP_REV_OP_FDN_MAT &&
                    (op->src_a + rv->fdn_count > rv->work_buf_count ||
                     op->dst + rv->fdn_count > rv->work_buf_count)) {
                    return false;
                }
            }
            for (uint32_t j = 0u; j < rv->mix_pair_count; j++) {
                const DspReverbMixPair *mp = &rv->mix_pairs[j];
                if (mp->er_buf >= rv->work_buf_count ||
                    mp->fdn_buf >= rv->work_buf_count ||
                    mp->refl_buf >= rv->work_buf_count ||
                    mp->dst_buf_4ch >= rv->work_buf_count ||
                    mp->dst_buf_2ch >= rv->work_buf_count) {
                    return false;
                }
            }
            for (uint32_t j = 0u; j < rv->out_route_count; j++) {
                const DspReverbOutRoute *rt = &rv->out_routes[j];
                if (rt->src_buf >= rv->work_buf_count ||
                    rt->up_buf >= rv->work_buf_count) {
                    return false;
                }
            }
            break;
        }
        default:
            return false;
        }
    }
    return true;
}

bool dsp_params_load_buffer(DspParamSet *out, const uint8_t *buf, size_t len)
{
    if (!out || !buf || len < 96u) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    ByteReader r = { buf, 0u, len, false };

    out->magic         = br_u32(&r);
    out->version       = br_u32(&r);
    out->gp_pram_fnv1a = br_u64(&r);
    out->ep_pram_fnv1a = br_u64(&r);
    br_bytes(&r, out->gp_sha256, 32u);
    br_bytes(&r, out->ep_sha256, 32u);

    if (r.err || out->magic != DSP_PARAMS_MAGIC || out->version != DSP_PARAMS_VERSION) {
        return false;
    }

    out->gp_num_stages           = br_u32(&r);
    out->gp_ring_base_addr       = br_u32(&r);
    out->gp_ring_stride_bytes    = br_u32(&r);
    br_u32_array(&r, out->gp_ring_mixbins, DSP_PARAMS_RING_CHANS);
    out->gp_doorbell_xram        = br_u32(&r);
    out->gp_doorbell_scratch_off = br_u32(&r);

    if (r.err || out->gp_num_stages > DSP_PARAMS_MAX_STAGES) {
        return false;
    }

    for (uint32_t i = 0; i < out->gp_num_stages; i++) {
        read_stage(&r, &out->stages[i]);
        if (r.err) {
            return false;
        }
    }

    read_ep(&r, &out->ep);
    out->xram_pool_count = br_u32(&r);
    if (r.err || out->xram_pool_count > DSP_PARAMS_MAX_XRAM) {
        return false;
    }
    br_u32_array(&r, out->xram_pool, out->xram_pool_count);
    if (r.err) {
        return false;
    }

    return dsp_params_validate(out);
}

bool dsp_params_load_file(DspParamSet *out, const char *path)
{
    if (!out || !path || !*path) {
        return false;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        return false;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return false;
    }
    long sz = ftell(f);
    if (sz <= 0 || sz > 1024 * 1024) {
        fclose(f);
        return false;
    }
    rewind(f);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) {
        fclose(f);
        return false;
    }
    size_t got = fread(buf, 1u, (size_t)sz, f);
    fclose(f);
    bool ok = (got == (size_t)sz) && dsp_params_load_buffer(out, buf, got);
    free(buf);
    return ok;
}
