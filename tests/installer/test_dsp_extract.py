"""Unit tests for kit/installer/dsp_extract.py.

Usage:
    py -3.13 -m unittest tests/installer/test_dsp_extract.py
"""
from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "kit" / "installer"))

import dsp_extract


class TestDspExtract(unittest.TestCase):
    def test_unknown_hash_skips_cleanly(self) -> None:
        blob = dsp_extract.build_ndsp_blob(
            superexec=b"\x00" * 1484,
            fx_raw=b"\x00" * 21100,
            dolby_raw=b"\x00" * 29036,
            cipher_seed=0x0102030405060708,
        )
        self.assertIsNone(blob)

    def test_cli_missing_files_skips_with_exit_zero(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            out = Path(td) / "out.ndsp"
            rc = dsp_extract.main(["--game-dir", td, "--out", str(out)])
            self.assertEqual(rc, 0)
            self.assertFalse(out.exists())

    def test_fnv1a_pram_deterministic(self) -> None:
        h1 = dsp_extract.fnv1a_pram([0] * 4096)
        h2 = dsp_extract.fnv1a_pram([])
        self.assertEqual(h1, h2)
        h3 = dsp_extract.fnv1a_pram([1])
        self.assertNotEqual(h1, h3)

    def test_lfsr_roundtrip_properties(self) -> None:
        lfsr = dsp_extract.StreamLfsr64(0x123456789ABCDEF0)
        iv1 = lfsr.derive_iv()
        iv2 = lfsr.derive_iv()
        self.assertEqual(len(iv1), 8)
        self.assertEqual(iv1, iv2)

    def test_dsp56_instruction_decoders(self) -> None:
        self.assertEqual(dsp_extract._dsp56_short_off(0x020594), 0)
        self.assertEqual(dsp_extract._dsp56_short_off(0x021594), 4)
        self.assertEqual(dsp_extract._dsp56_short_off(0x022DDE), 11)
        self.assertEqual(dsp_extract._dsp56_short_off(0x0265DE), 25)
        self.assertEqual(dsp_extract._dsp56_imm8(0x061F90), 31)
        self.assertEqual(dsp_extract._dsp56_imm6(0x015080), 16)
        self.assertEqual(dsp_extract._dsp56_bit5(0x0CC482), 2)


if __name__ == "__main__":
    unittest.main()
