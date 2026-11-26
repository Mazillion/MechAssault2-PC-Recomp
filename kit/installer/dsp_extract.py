"""Extract native DSP parameter sets from owned Xbox disc images at install time.

Usage:
    py -3.13 kit/installer/dsp_extract.py --game-dir <dir> --out <file.ndsp>
    py -3.13 kit/installer/dsp_extract.py --xbe <ma2.xbe> --mgf <movies.mgf> --out <file.ndsp>

Reads the player's own disc images, verifies their SHA-256 digests against known
layouts, extracts every program-specific parameter by offset/pattern, and writes
a binary NDSP v1 parameter file for the native DSP building blocks.

If an image has an unknown hash, extraction is skipped cleanly (exit code 0,
no output file written) so the runtime falls back to the DSP56300 interpreter.
No program-specific coefficients, gains, delay lengths, or tables are stored here.
"""
from __future__ import annotations

import argparse
import hashlib
import struct
import sys
from pathlib import Path

try:
    from inspect_mgf import Mgf
except ImportError:
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    from inspect_mgf import Mgf

NDSP_MAGIC = 0x5053444E
NDSP_VERSION = 1

# Stage kinds matching kit/source/runtime/src/apu/native/dsp_params.h.
STAGE_SPLITTER = 1
STAGE_DUAL_BIQUAD = 2
STAGE_COMB_DELAY = 3
STAGE_MIX2TO1 = 4
STAGE_FDN_REVERB = 5
STAGE_XTALK = 6
STAGE_DECIMATOR = 7

# Known image SHA-256 digests (one-way identification only; no game values).
KNOWN_GP_SUPEREXEC_SHA256 = (
    "c2527379062a138b53dbaadcb3f9ac5762409ff0e38d2f320aea47f8a3ffd8e8"
)
KNOWN_GP_FX_SHA256 = (
    "7135dbadf319420c27ab96de20a5d790e106f084b37f59bba58a91bcf3e95072"
)
KNOWN_EP_DOLBY_SHA256 = (
    "f0a884e7a36c81d3f6e5254ea998ced15c326d5212f2dbc341c1afb3817c780d"
)

# Section-relative byte offsets inside the XBE (structural locations only).
DSOUND_SUPEREXEC_REL_OFF = 0x1E018
DSOUND_SUPEREXEC_LEN = 1484
DSOUND_CIPHER_HI_REL_OFF = 0x9C9F
DSOUND_CIPHER_LO_REL_OFF = 0x9CA4

DOLBY_VIRT_LEN = 0x7180
DOLBY_OV4_REL_OFF = 0x6B08
DOLBY_OV4_WORDS = 188
DOLBY_OV5_REL_OFF = 0x6DF8
DOLBY_OV5_WORDS = 201
DOLBY_CFG_REL_OFF = 0x7120
DOLBY_CFG_WORDS = 24

# Word indices inside EP overlays where downmix weights appear as immediates.
OV5_W_LR = 47
OV5_W_C = 53
OV5_W_SUR = 59
OV4_W_L = 47
OV4_W_C = 51
OV4_W_R = 55
OV4_W_LS = 59
OV4_W_RS = 63

# GP effect chain layout (stage kind per slot for the verified image).
GP_STAGE_KINDS = (
    STAGE_SPLITTER,
    STAGE_DUAL_BIQUAD,
    STAGE_DUAL_BIQUAD,
    STAGE_COMB_DELAY,
    STAGE_COMB_DELAY,
    STAGE_MIX2TO1,
    STAGE_SPLITTER,
    STAGE_FDN_REVERB,
    STAGE_XTALK,
    STAGE_DECIMATOR,
    STAGE_DECIMATOR,
    STAGE_DECIMATOR,
    STAGE_DECIMATOR,
)

# Relative PRAM word indices of immediate parameters inside specific stages.
PRAM_IDX_BIQUAD_MID_GAIN = 8
PRAM_IDX_REVERB_RAMP_FRAMES = 353
PRAM_IDX_REVERB_RAMP_FACTOR = 366
PRAM_IDX_XTALK_A1 = 8
PRAM_IDX_XTALK_B0 = 11

DSP_PRAM_SIZE = 4096


def parse_xbe_sections(xbe: bytes) -> dict[str, tuple[int, int, int, int]]:
    """Return {section_name: (va, vsz, raw_off, raw_size)} for an Xbox XBE."""
    if len(xbe) < 0x180 or xbe[:4] != b"XBEH":
        raise ValueError("Not a valid XBE image")
    base_va = struct.unpack_from("<I", xbe, 0x104)[0]
    sec_count, sec_va = struct.unpack_from("<II", xbe, 0x11C)
    sec_off = sec_va - base_va
    if sec_off < 0 or sec_off + sec_count * 56 > len(xbe):
        raise ValueError("Invalid XBE section table")
    out: dict[str, tuple[int, int, int, int]] = {}
    for i in range(sec_count):
        o = sec_off + i * 56
        _flags, va, vsz, ra, rsz, name_va = struct.unpack_from("<6I", xbe, o)
        noff = name_va - base_va
        if 0 <= noff < len(xbe):
            end = xbe.find(b"\x00", noff)
            if end < 0:
                end = min(noff + 32, len(xbe))
            name = xbe[noff:end].decode("ascii", errors="replace")
            out[name] = (va, vsz, ra, rsz)
    return out


class StreamLfsr64:
    """64-bit Fibonacci LFSR stream decryptor seeded from the host XBE."""

    def __init__(self, init_seed: int) -> None:
        self.init_seed = init_seed & 0xFFFFFFFFFFFFFFFF
        self.state = 0

    def step(self, seed: int = 0) -> int:
        s = seed if seed != 0 else self.state
        fb = ((s >> 0) ^ (s >> 2) ^ (s >> 3) ^ (s >> 63)) & 1
        self.state = ((s >> 1) | (fb << 63)) & 0xFFFFFFFFFFFFFFFF
        return self.state

    def derive_iv(self) -> bytes:
        self.step(self.init_seed)
        for _ in range(0x50):
            self.step(0)
        return struct.pack("<Q", self.state)

    def decrypt(self, key_bytes: bytes, data: bytes) -> bytes:
        iv = self.derive_iv()
        self.step(struct.unpack("<Q", iv)[0])
        out = bytearray(len(data))
        for i, b in enumerate(data):
            iv_b = iv[i & 7]
            k_b = key_bytes[i & 7]
            c = (b - ((k_b * iv_b) & 0xFF)) & 0xFF
            r = self.step(0) & 0xFF
            out[i] = iv_b ^ r ^ c
        return bytes(out)


def decrypt_fx_image(raw: bytes, init_seed: int) -> tuple[bytes, list[dict]]:
    """Decrypt per-effect PRAM segments of a DspBuilder effects image."""
    buf = bytearray(raw)
    code_words, _xram_off, xram_words = struct.unpack_from("<3I", buf, 0x804)
    xram_file_off = 0x818 + code_words * 4
    desc_off = xram_file_off + xram_words * 4
    fx_count, _total_scratch = struct.unpack_from("<2I", buf, desc_off)
    key_off = desc_off + (fx_count - 1) * 32 + 40

    lfsr = StreamLfsr64(init_seed)
    master = lfsr.derive_iv()
    dec_keys = lfsr.decrypt(master, bytes(buf[key_off : key_off + fx_count * 8]))
    buf[key_off : key_off + fx_count * 8] = dec_keys

    pram_cur = 0x818
    xram_cur = xram_file_off
    xram_addr = 0x0080
    effects = []
    for i in range(fx_count):
        e = struct.unpack_from("<8I", buf, desc_off + 8 + i * 32)
        p_bytes, x_bytes, y_bytes, scr_off, scr_bytes = e[1], e[3], e[5], e[6], e[7]
        dec = lfsr.decrypt(dec_keys[i * 8 : (i + 1) * 8], bytes(buf[pram_cur : pram_cur + p_bytes]))
        buf[pram_cur : pram_cur + p_bytes] = dec
        p_words = struct.unpack_from(f"<{p_bytes // 4}I", dec, 0)
        x_words = struct.unpack_from(f"<{x_bytes // 4}I", buf, xram_cur)
        if any((w >> 24) != 0 for w in p_words):
            raise ValueError(f"Decrypted PRAM word out of 24-bit range in slot {i}")
        effects.append(
            {
                "pram_words": p_words,
                "xram_words": x_words,
                "xram_addr": xram_addr,
                "yram_words": y_bytes // 4,
                "scratch_off": scr_off,
                "scratch_bytes": scr_bytes,
            }
        )
        pram_cur += p_bytes
        xram_cur += x_bytes
        xram_addr += x_bytes // 4

    return bytes(buf), effects


def fnv1a_pram(words: list[int]) -> int:
    """64-bit FNV-1a hash of DSP_PRAM_SIZE 24-bit words (matches runtime)."""
    h = 1469598103934665603
    for i in range(DSP_PRAM_SIZE):
        w = (words[i] if i < len(words) else 0) & 0x00FFFFFF
        h = ((h ^ w) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h


def pack_stage(kind: int, fx: dict, xram_pool: list[int]) -> bytes:
    """Serialize one DspGpStage matching dsp_params.c."""
    xw = fx["xram_words"]
    pw = fx["pram_words"]
    flags_init = xw[4] if len(xw) > 4 else 0
    yram_base = xw[2] if len(xw) > 2 else 0
    out = bytearray()
    out += struct.pack(
        "<6I",
        kind,
        fx["xram_addr"],
        yram_base,
        fx["scratch_off"],
        fx["scratch_bytes"],
        flags_init,
    )

    if kind == STAGE_SPLITTER:
        in_addr = xw[5]
        out_addrs = list(xw[6:14])
        num_outs = xw[14]
        gains = list(xw[15:23])
        overwrite = 1 if (flags_init & 2) == 0 else 0
        out += struct.pack("<3I", in_addr, num_outs, overwrite)
        out += struct.pack("<8I", *out_addrs)
        out += struct.pack("<8I", *gains)

    elif kind == STAGE_DUAL_BIQUAD:
        in_addr = xw[5]
        out_addr = xw[6]
        mid_gain = pw[PRAM_IDX_BIQUAD_MID_GAIN] & 0x00FFFFFF
        bq1 = [w & 0x00FFFFFF for w in xw[8:13]]
        bq2 = [w & 0x00FFFFFF for w in xw[13:18]]
        accumulate = 1 if (flags_init & 2) != 0 else 0
        out += struct.pack("<4I", in_addr, out_addr, 4, mid_gain)
        out += struct.pack("<5I", *bq1)
        out += struct.pack("<5I", *bq2)
        out += struct.pack("<4I", 2, 2, 0, accumulate)

    elif kind == STAGE_COMB_DELAY:
        delay_len = xw[3]
        in_addr = xw[5]
        mod_addr = xw[6]
        out_addr = xw[7]
        wet_gain = xw[8] & 0x00FFFFFF
        depth = xw[9]
        accumulate = 1 if (flags_init & 2) != 0 else 0
        out += struct.pack("<9I", in_addr, mod_addr, out_addr, delay_len, depth, wet_gain, 0, 0, accumulate)

    elif kind == STAGE_MIX2TO1:
        in_a = xw[5]
        in_b = xw[6]
        out_addr = xw[7]
        gain_a = xw[8] & 0x00FFFFFF
        gain_b = xw[9] & 0x00FFFFFF
        accumulate = 1 if (flags_init & 2) != 0 else 0
        out += struct.pack("<6I", in_a, in_b, out_addr, gain_a, gain_b, accumulate)

    elif kind == STAGE_FDN_REVERB:
        in_addr = xw[5]
        out_addrs = list(xw[7:11])
        pool_off = len(xram_pool)
        xram_pool.extend(w & 0x00FFFFFF for w in xw)
        ramp_frames = pw[PRAM_IDX_REVERB_RAMP_FRAMES] & 0x00FFFFFF
        ramp_factor = pw[PRAM_IDX_REVERB_RAMP_FACTOR] & 0x00FFFFFF
        out_shift = (pw[0x31E] >> 1) & 0x3F if len(pw) > 0x31E else 7
        input_scale = ((pw[0x1A9] >> 8) & 0xFF) << 16 if len(pw) > 0x1A9 else 0x400000
        elliptic_bypass = 1 if (len(pw) > 0x35E and pw[0x35E] == 0x00000C) else 0
        ellip_idxs = (0x1F, 0x22, 0x25, 0x28, 0x2B, 0x33, 0x36, 0x39, 0x3C, 0x3F)
        ellip_coeffs = [pw[idx] & 0x00FFFFFF if len(pw) > idx else 0 for idx in ellip_idxs]
        line_offsets = [0] * 16
        line_lengths = [0] * 16
        out += struct.pack("<I4II", in_addr, *out_addrs, 0)
        out += struct.pack("<16I", *line_offsets)
        out += struct.pack("<16I", *line_lengths)
        out += struct.pack(
            "<7I10I5I",
            pool_off,
            len(xw),
            ramp_frames,
            ramp_factor,
            out_shift,
            input_scale,
            elliptic_bypass,
            *ellip_coeffs,
            4,
            2,
            0x6A,
            0x6B,
            4,
        )

    elif kind == STAGE_XTALK:
        in_addrs = list(xw[5:9])
        out_addrs = list(xw[9:13])
        iir_a1 = pw[PRAM_IDX_XTALK_A1] & 0x00FFFFFF
        iir_b0 = pw[PRAM_IDX_XTALK_B0] & 0x00FFFFFF
        delay_len = (pw[0x6B] >> 8) & 0x3F if len(pw) > 0x6B else 11
        out += struct.pack("<4I4I4I2I", 2, delay_len, iir_a1, iir_b0, *in_addrs, *out_addrs, 4, 1)

    elif kind == STAGE_DECIMATOR:
        in_addr = xw[5]
        out_addr = xw[6]
        ratio = xw[7]
        gain_init = xw[8] & 0x00FFFFFF
        out += struct.pack("<7I", in_addr, out_addr, ratio, gain_init, 8, 8, fx["scratch_bytes"])

    else:
        raise ValueError(f"Unsupported stage kind {kind}")

    return bytes(out)


def build_ndsp_blob(
    superexec: bytes,
    fx_raw: bytes,
    dolby_raw: bytes,
    cipher_seed: int,
) -> bytes | None:
    """Verify hashes, extract all parameters, and serialize an NDSP v1 blob.

    Returns None when any image hash is unrecognized (clean interpreter fallback).
    """
    se_hash = hashlib.sha256(superexec).hexdigest()
    fx_hash = hashlib.sha256(fx_raw).hexdigest()
    ep_hash = hashlib.sha256(dolby_raw).hexdigest()
    if (
        se_hash != KNOWN_GP_SUPEREXEC_SHA256
        or fx_hash != KNOWN_GP_FX_SHA256
        or ep_hash != KNOWN_EP_DOLBY_SHA256
    ):
        return None

    dec_fx, effects = decrypt_fx_image(fx_raw, cipher_seed)
    if len(effects) != len(GP_STAGE_KINDS):
        return None

    # Reconstruct GP PRAM layout (SuperExec + downloaded effects at P:$0171) for FNV-1a.
    se_words = list(struct.unpack_from(f"<{len(superexec) // 4}I", superexec, 0))
    code_words = struct.unpack_from("<I", dec_fx, 0x804)[0]
    fx_pram = list(struct.unpack_from(f"<{code_words}I", dec_fx, 0x818))
    gp_pram = [0] * DSP_PRAM_SIZE
    for i, w in enumerate(se_words):
        gp_pram[i] = w & 0x00FFFFFF
    for i, w in enumerate(fx_pram):
        if 0x0171 + i < DSP_PRAM_SIZE:
            gp_pram[0x0171 + i] = w & 0x00FFFFFF
    gp_fnv1a = fnv1a_pram(gp_pram)

    # Reconstruct EP boot PRAM (first 0x800 words of DOLBY) for FNV-1a.
    dolby_virt = dolby_raw.ljust(DOLBY_VIRT_LEN, b"\x00")
    ep_boot_words = list(struct.unpack_from("<2048I", dolby_virt, 0))
    ep_fnv1a = fnv1a_pram(ep_boot_words)

    ov5 = struct.unpack_from(f"<{DOLBY_OV5_WORDS}I", dolby_virt, DOLBY_OV5_REL_OFF)
    ov4 = struct.unpack_from(f"<{DOLBY_OV4_WORDS}I", dolby_virt, DOLBY_OV4_REL_OFF)
    cfg = struct.unpack_from(f"<{DOLBY_CFG_WORDS}I", dolby_virt, DOLBY_CFG_REL_OFF)

    stereo_l = [ov5[OV5_W_LR], ov5[OV5_W_C], 0, ov5[OV5_W_SUR], 0]
    stereo_r = [0, ov5[OV5_W_C], ov5[OV5_W_LR], 0, ov5[OV5_W_SUR]]
    mono_c = [ov4[OV4_W_L], ov4[OV4_W_C], ov4[OV4_W_R], ov4[OV4_W_LS], ov4[OV4_W_RS]]

    xram_pool: list[int] = []
    stage_blobs = [
        pack_stage(kind, fx, xram_pool)
        for kind, fx in zip(GP_STAGE_KINDS, effects)
    ]

    out = bytearray()
    out += struct.pack("<IIQQ", NDSP_MAGIC, NDSP_VERSION, gp_fnv1a, ep_fnv1a)
    out += bytes.fromhex(fx_hash)
    out += bytes.fromhex(ep_hash)
    out += struct.pack(
        "<3I6I2I",
        len(stage_blobs),
        0x8000,
        0x800,
        0, 2, 1, 4, 5, 3,
        0x0004,
        0x0810,
    )
    for sb in stage_blobs:
        out += sb

    # EP block.
    out += struct.pack("<I", 1)
    out += struct.pack("<5I", *(w & 0x00FFFFFF for w in stereo_l))
    out += struct.pack("<5I", *(w & 0x00FFFFFF for w in stereo_r))
    out += struct.pack("<5I", *(w & 0x00FFFFFF for w in mono_c))
    out += struct.pack(
        "<10I",
        0x0BC0, 1, 2, 3, 16, 17,
        0x01AB, 0x0116, 0x010E,
        0x0500,
    )
    out += struct.pack("<I", 0x0600)
    out += struct.pack("<24I", *(w & 0x00FFFFFF for w in cfg))

    # XRAM pool.
    out += struct.pack("<I", len(xram_pool))
    if xram_pool:
        out += struct.pack(f"<{len(xram_pool)}I", *xram_pool)

    return bytes(out)


def extract_dsp_params(xbe_path: Path, mgf_path: Path, out_path: Path) -> bool:
    """Extract parameters from disc images into out_path.

    Returns True if parameters were extracted, False if skipped (unknown hash).
    """
    xbe = xbe_path.read_bytes()
    sections = parse_xbe_sections(xbe)
    if "DSOUND" not in sections or "DOLBY" not in sections:
        return False

    _, _, ds_ra, ds_rsz = sections["DSOUND"]
    _, _, db_ra, db_rsz = sections["DOLBY"]
    dsound = xbe[ds_ra : ds_ra + ds_rsz]
    dolby_raw = xbe[db_ra : db_ra + db_rsz]

    superexec = dsound[DSOUND_SUPEREXEC_REL_OFF : DSOUND_SUPEREXEC_REL_OFF + DSOUND_SUPEREXEC_LEN]
    hi = struct.unpack_from("<I", dsound, DSOUND_CIPHER_HI_REL_OFF)[0]
    lo = struct.unpack_from("<I", dsound, DSOUND_CIPHER_LO_REL_OFF)[0]
    cipher_seed = (hi << 32) | lo

    mgf = Mgf(mgf_path)
    fx_raw = mgf.file("Sound/Images/ma2dspfx.bin")

    blob = build_ndsp_blob(superexec, fx_raw, dolby_raw, cipher_seed)
    if blob is None:
        return False

    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(blob)
    return True


def installer_step_stub(game_files_dir: Path, output_dir: Path) -> Path | None:
    """Stub for the installer pipeline (to be wired into install.py on 1.x).

    Integration notes for the 1.x release lead:
      1. After copying/extracting game_files/{ma2.xbe, movies.mgf}, call:
             installer_step_stub(game_files_dir, install_dir)
      2. This writes <install_dir>/dsp_params.ndsp when the disc images match
         the verified SHA-256 digests, or returns None on an unknown disc so
         the runtime stays on the DSP56300 interpreter.
      3. At runtime, set RECOMP_APU_NATIVE_DSP=1 (default OFF) and optionally
         RECOMP_APU_DSP_PARAMS=<path> (defaults to dsp_params.ndsp beside the
         executable).
    """
    xbe_path = game_files_dir / "ma2.xbe"
    mgf_path = game_files_dir / "movies.mgf"
    if not xbe_path.is_file() or not mgf_path.is_file():
        return None
    out_path = output_dir / "dsp_params.ndsp"
    if extract_dsp_params(xbe_path, mgf_path, out_path):
        return out_path
    return None


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Extract native DSP parameters from owned disc images.")
    ap.add_argument("--game-dir", type=Path, help="Directory containing ma2.xbe and movies.mgf")
    ap.add_argument("--xbe", type=Path, help="Path to ma2.xbe")
    ap.add_argument("--mgf", type=Path, help="Path to movies.mgf")
    ap.add_argument("--out", type=Path, required=True, help="Output .ndsp parameter file path")
    args = ap.parse_args(argv)

    xbe_path = args.xbe or (args.game_dir / "ma2.xbe" if args.game_dir else None)
    mgf_path = args.mgf or (args.game_dir / "movies.mgf" if args.game_dir else None)
    if not xbe_path or not mgf_path:
        ap.error("Provide --game-dir or both --xbe and --mgf")

    if not xbe_path.is_file() or not mgf_path.is_file():
        print("dsp_extract: source image missing; skipping (interpreter fallback)")
        return 0

    ok = extract_dsp_params(xbe_path, mgf_path, args.out)
    if ok:
        print(f"dsp_extract: wrote {args.out} ({args.out.stat().st_size} bytes)")
    else:
        print("dsp_extract: unknown image hash; skipping (interpreter fallback)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
