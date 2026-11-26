/*
 * Unit tests for portable native DSP56300 arithmetic, parameter loader,
 * generic GP/EP building blocks, and hash-gated runtime fallback.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "apu/native/dsp56k_arith.h"
#include "apu/native/dsp_params.h"
#include "apu/native/dsp_blocks.h"
#include "apu/native/dsp_reverb.h"
#include "apu/native/dsp_ep_mix.h"
#include "apu/native/dsp_native.h"

static int g_failures = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
        g_failures++; \
    } \
} while (0)

static void test_arith(void)
{
    /* Sign extension & masking */
    CHECK(dsp56_sext24(0x7FFFFFu) == 8388607, "sext24 max pos");
    CHECK(dsp56_sext24(0x800000u) == -8388608, "sext24 max neg");
    CHECK(dsp56_sext24(0xFFFFFFu) == -1, "sext24 -1");
    CHECK(dsp56_mask24(-1) == 0xFFFFFFu, "mask24 -1");

    /* Fractional multiply: 0.5 * 0.5 = 0.25 -> 0x400000 * 0x400000 -> 0x200000 in A1 */
    dsp56_acc_t p = dsp56_mul(0x400000u, 0x400000u, false);
    CHECK(dsp56_read24(p, DSP56_SCALE_NONE) == 0x200000u, "0.5 * 0.5 == 0.25");

    /* Negated multiply */
    dsp56_acc_t pn = dsp56_mul(0x400000u, 0x400000u, true);
    CHECK(dsp56_read24(pn, DSP56_SCALE_NONE) == 0xE00000u, "-(0.5 * 0.5) == -0.25");

    /* Convergent round-to-even (0.5 LSB ties to even) */
    dsp56_acc_t tie_even = dsp56_from_parts(0x00u, 0x000002u, 0x800000u);
    CHECK(dsp56_read24(dsp56_rnd(tie_even, DSP56_SCALE_NONE), DSP56_SCALE_NONE) == 0x000002u,
          "rnd tie to even (2.5 -> 2)");
    dsp56_acc_t tie_odd = dsp56_from_parts(0x00u, 0x000003u, 0x800000u);
    CHECK(dsp56_read24(dsp56_rnd(tie_odd, DSP56_SCALE_NONE), DSP56_SCALE_NONE) == 0x000004u,
          "rnd tie to even (3.5 -> 4)");

    /* Saturation on read24 */
    dsp56_acc_t over_pos = dsp56_add(dsp56_from_w24(0x600000u), dsp56_from_w24(0x600000u));
    CHECK(dsp56_read24(over_pos, DSP56_SCALE_NONE) == 0x7FFFFFu, "positive saturation");
    dsp56_acc_t over_neg = dsp56_add(dsp56_from_w24(0x900000u), dsp56_from_w24(0x900000u));
    CHECK(dsp56_read24(over_neg, DSP56_SCALE_NONE) == 0x800000u, "negative saturation");

    /* S1=1 scaling up (<< 1) */
    dsp56_acc_t half = dsp56_from_w24(0x200000u);
    CHECK(dsp56_read24(half, DSP56_SCALE_UP) == 0x400000u, "S1=1 scale up");

    /* Circular modulo addressing (m_reg=10 -> modulo 11, aligned block 0..10) */
    uint16_t r = 10u;
    r = dsp56_mod_advance(r, 1, 10u);
    CHECK(r == 0u, "modulo 11 wrap forward");
    r = dsp56_mod_advance(r, -1, 10u);
    CHECK(r == 10u, "modulo 11 wrap backward");
}

static void test_blocks_and_ep(void)
{
    uint32_t xram[1024];
    uint32_t yram[512];
    uint32_t mixbuf[1024];
    memset(xram, 0, sizeof(xram));
    memset(yram, 0, sizeof(yram));
    memset(mixbuf, 0, sizeof(mixbuf));

    DspMemView mem = { xram, 1024u, yram, 512u, mixbuf, 1024u, NULL, NULL };

    /* Fill synthetic input at mixbin 0 (X:$1400) with 0x200000 (0.25) */
    for (uint32_t i = 0; i < DSP_NATIVE_FRAME_SAMPLES; i++) {
        dsp_mem_write_x(&mem, 0x1400u + i, 0x200000u);
    }

    /* Test splitter: 1-to-2 with gain 0.5 (0x400000), overwrite mode */
    DspSplitterParams sp;
    memset(&sp, 0, sizeof(sp));
    sp.in_addr = 0x1400u;
    sp.num_outs = 2u;
    sp.overwrite = 1u;
    sp.out_addrs[0] = 0x0100u;
    sp.out_addrs[1] = 0x0120u;
    sp.gains[0] = 0x400000u;
    sp.gains[1] = 0x400000u;
    dsp_block_splitter(&mem, &sp, DSP_NATIVE_FRAME_SAMPLES);
    CHECK(dsp_mem_read_x(&mem, 0x0100u) == 0x100000u, "splitter out0 == 0.125");
    CHECK(dsp_mem_read_x(&mem, 0x0120u) == 0x100000u, "splitter out1 == 0.125");

    /* Test mix2to1: 0.5*out0 + 0.5*out1 -> 0x0140 */
    DspMix2To1Params mx;
    memset(&mx, 0, sizeof(mx));
    mx.in_a_addr = 0x0100u;
    mx.in_b_addr = 0x0120u;
    mx.out_addr = 0x0140u;
    mx.gain_a = 0x400000u;
    mx.gain_b = 0x400000u;
    mx.accumulate = 0u;
    dsp_block_mix2to1(&mem, &mx, DSP_NATIVE_FRAME_SAMPLES);
    CHECK(dsp_mem_read_x(&mem, 0x0140u) == 0x100000u, "mix2to1 == 0.125");

    /* Test EP stereo downmix + Peak/RMS */
    DspEpParams ep;
    memset(&ep, 0, sizeof(ep));
    ep.valid = 1u;
    ep.stereo_l_coeffs[0] = 0x7FFFFFu; /* L */
    ep.stereo_l_coeffs[1] = 0x400000u; /* 0.5*C */
    ep.stereo_r_coeffs[2] = 0x7FFFFFu; /* R */
    ep.stereo_r_coeffs[1] = 0x400000u; /* 0.5*C */

    uint32_t ch[5][DSP_EP_BLOCK_SAMPLES];
    memset(ch, 0, sizeof(ch));
    for (uint32_t i = 0; i < DSP_EP_BLOCK_SAMPLES; i++) {
        ch[0][i] = 0x200000u; /* L = 0.25 */
        ch[1][i] = 0x200000u; /* C = 0.25 */
        ch[2][i] = 0x100000u; /* R = 0.125 */
    }
    const uint32_t *ptrs[5] = { ch[0], ch[1], ch[2], ch[3], ch[4] };
    uint32_t out_l[DSP_EP_BLOCK_SAMPLES], out_r[DSP_EP_BLOCK_SAMPLES];
    dsp_block_ep_stereo(&ep, ptrs, out_l, out_r, false, 0u);
    /* L_out ~= 0.25 + 0.125 = 0.375 (0x300000); R_out ~= 0.125 + 0.125 = 0.25 (0x200000) */
    CHECK(out_l[0] == 0x300000u, "EP stereo L == 0.375");
    CHECK(out_r[0] == 0x200000u, "EP stereo R == 0.250");

    DspEpMeterOut meter;
    dsp_block_ep_peak_rms(out_l, out_r, &meter);
    CHECK(meter.peak_l == 0x300000u, "EP meter peak_l");
    CHECK(meter.peak_r == 0x200000u, "EP meter peak_r");
    CHECK(meter.rms_l == DSP56_MAX24, "EP meter rms_l matches interpreter IFcc behavior");
    CHECK(meter.rms_r == DSP56_MAX24, "EP meter rms_r matches interpreter IFcc behavior");
}

static void test_hash_fallback(void)
{
    DspNativeCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.enabled = true;
    ctx.params_loaded = true;
    ctx.params.magic = DSP_PARAMS_MAGIC;
    ctx.params.version = DSP_PARAMS_VERSION;
    ctx.params.gp_pram_fnv1a = 0x123456789ABCDEF0ull;
    ctx.params.ep_pram_fnv1a = 0xFEDCBA9876543210ull;
    ctx.params.ep.valid = 1u;

    uint32_t fake_pram[64];
    memset(fake_pram, 0, sizeof(fake_pram));
    CHECK(!dsp_native_gp_matches(&ctx, fake_pram, 64u), "GP unknown hash rejected");
    CHECK(!dsp_native_ep_matches(&ctx, fake_pram, 64u), "EP unknown hash rejected");

    /* When hash matches, selection succeeds */
    uint64_t h = dsp56_fnv1a_pram(fake_pram, 64u);
    ctx.params.gp_pram_fnv1a = h;
    CHECK(dsp_native_gp_matches(&ctx, fake_pram, 64u), "GP matching hash accepted");

    /* Default disabled context never matches */
    ctx.enabled = false;
    CHECK(!dsp_native_gp_matches(&ctx, fake_pram, 64u), "Disabled context always falls back");
}

int main(void)
{
    test_arith();
    test_blocks_and_ep();
    test_hash_fallback();
    if (g_failures == 0) {
        printf("dsp_native_test: all checks passed\n");
        return 0;
    }
    fprintf(stderr, "dsp_native_test: %d failure(s)\n", g_failures);
    return 1;
}
