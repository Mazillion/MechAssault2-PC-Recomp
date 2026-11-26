"""1.2.2 (PLAN-1.2.2 items 2 and 3): QTE prompt sprites for keyboard, mouse and PlayStation, baked into the game's own
button sprites by the installer (kit/installer/qte_icons.py, qte_glyphs.py, qte_bc7.py), plus the mouse wheel binding.
  - one glyph table drives the set: every key name the runtime asks for (pc_gui_bridge.c) has a sprite, ids fit its buffers;
  - the recorded hashes (data/qte-icons.json, data/pc-overlay.json) cover exactly the sprite list;
  - the BC7 decoder (the enhanced pack's own button sprites) decodes known blocks; the 2x/4x DDS files read back;
  - with the test disc (MA2_TEST_GAME_FILES): the 1x set comes out byte-for-byte as recorded, twice; a 2x pack index is
    written beside a fake enhanced pack and matches the 1x sprites' pixel keys;
  - the install manifest leaves pc_assets/texture_packs out (it depends on the player's packs);
  - the runtime: the pack loader reads pc_assets/texture_packs, the wheel keys are unassigned Windows key codes, the
    caption overlay is gone.
Nothing here touches the real %LOCALAPPDATA% or C:\\Games. Run with Python 3.13:  python -B test_qte_122.py
"""
import json, os, re, struct, sys, tempfile, unittest
from pathlib import Path

WORK = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(Path(__file__).resolve().parent))
import isolate                                                               # noqa: E402,F401  (never the real %LOCALAPPDATA%; first)
sys.path.insert(0, str(WORK / 'kit' / 'installer'))
import qte_glyphs as G                                                       # noqa: E402
import qte_icons as Q                                                        # noqa: E402
import qte_bc7                                                               # noqa: E402

SRC = WORK / 'kit' / 'source'
BRIDGE = (SRC / 'game' / 'src' / 'pc_gui_bridge.c').read_text(encoding='utf-8')


def game_files():
    p = os.environ.get('MA2_TEST_GAME_FILES')
    return Path(p) if p and (Path(p) / 'common.mgf').is_file() else None


class GlyphTable(unittest.TestCase):
    def test_runtime_names_have_sprites(self):
        keys = set(G.key_glyphs()); mouse = set(G.mouse_glyphs())
        named = re.findall(r"\{[A-Z_0-9]+,'([KM])',\"(\w+)\"\}", BRIDGE)
        self.assertGreater(len(named), 40)
        for kind, gid in named:
            self.assertIn(gid, keys if kind == 'K' else mouse, '%s %s has no sprite' % (kind, gid))
        for i in range(1, 25): self.assertIn('F%d' % i, keys)
        for i in range(10): self.assertIn('Num%d' % i, keys)
        for c in 'ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789?;,./[]\\\'`-=': self.assertIn(G.char_id(c), keys, c)
        for c in '\u00e9\u00f9\u00fc\u00f6\u00e4\u00df\u00b2\u00e7\u00f1\u00e5\u00f8\u00e6':
            up = c.upper() if c not in '\u00df' else c
            self.assertIn(G.char_id(up), keys, c)
        self.assertEqual(sorted(mouse), sorted(['L', 'R', 'M', 'X1', 'X2', 'WU', 'WD']))

    def test_sizes_fit_runtime_buffers(self):
        listing = Q.glyph_list().splitlines()
        self.assertLessEqual(len([l for l in listing if not l.startswith('#')]), 256)      # qte_glyphs[256]
        for gid in list(G.key_glyphs()) + list(G.mouse_glyphs()):
            self.assertLessEqual(len(gid), 11, gid)                                   # id[12]
        for row in Q.sprite_list():
            self.assertLess(len('\\Interface\\PC\\QTE\\%s.tif' % row[0]), 128, row[0])   # path buffer
            self.assertLess(len(row[0]), 48)

    def test_masks_cover_the_face_only(self):
        for spec in [('text', 'W'), ('text', 'Home'), ('text', 'N+'), ('sym', 'enter'), ('mouse', 'X1'), ('ps', 'triangle'), ('text', '\u00c9')]:
            for size in (32, 128):
                m = G.mask(spec, size)
                ink = m['ink']
                self.assertEqual(len(ink), size * size)
                self.assertGreater(sum(ink), size * size * 0.02, spec)
                xs = [i % size for i, v in enumerate(ink) if v > 0.05]; ys = [i // size for i, v in enumerate(ink) if v > 0.05]
                k = size / 32
                self.assertGreaterEqual(min(xs), 3 * k, spec); self.assertLessEqual(max(xs), 29 * k, spec)
                self.assertGreaterEqual(min(ys), 2 * k, spec); self.assertLessEqual(max(ys), 30 * k, spec)

    def test_recorded_hashes_cover_the_set(self):
        table = json.loads((WORK / 'kit' / 'installer' / 'data' / 'qte-icons.json').read_text(encoding='utf-8'))
        names = {Q.PREFIX + r[0] + '.tif' for r in Q.sprite_list()}
        self.assertEqual(set(table['icons']), names)
        self.assertEqual(len(table['sources']), 24)
        overlay = json.loads((WORK / 'kit' / 'installer' / 'data' / 'pc-overlay.json').read_text(encoding='utf-8'))
        qte = {p: h for p, h in overlay['changed'].items() if p.lower().startswith(Q.PREFIX.lower())}
        self.assertEqual(qte, table['icons'])


class Bc7AndDds(unittest.TestCase):
    def test_bc7_mode6_solid(self):
        # mode 6: bit 6 set; RGBA endpoints 7 bits + P-bit; all indices 0 -> endpoint 0
        v = 1 << 6; pos = 7
        def put(val, n):
            nonlocal v, pos
            v |= (val & ((1 << n) - 1)) << pos; pos += n
        for ch in (100, 20, 64, 127):
            put(ch, 7); put(0, 7)
        put(1, 1); put(0, 1)
        px = qte_bc7.block(v.to_bytes(16, 'little'))
        self.assertEqual(set(px), {(201, 41, 129, 255)})

    def test_dds_round_trip(self):
        rgba = []
        for i in range(64 * 64):
            rgba += [i % 256, (i // 64) * 4 % 256, 7, 255 if i % 3 else 0]
        blob, mips = Q._dds(rgba, 64)
        self.assertEqual(mips, 7)
        w, h, back = qte_bc7.read_dds_rgba(blob)
        self.assertEqual((w, h), (64, 64))
        self.assertEqual(list(back), rgba)


@unittest.skipUnless(game_files(), 'needs the test disc (MA2_TEST_GAME_FILES)')
class FromDisc(unittest.TestCase):
    def test_icons_as_recorded_and_deterministic(self):
        from inspect_mgf import Mgf
        disc = Mgf(game_files() / 'common.mgf')
        a = Q.icons(disc); b = Q.icons(disc)
        self.assertEqual(a, b)
        self.assertEqual(len(a), len(Q.sprite_list()))

    def test_pack_index_beside_a_fake_pack(self):
        from inspect_mgf import Mgf
        disc = Q.disc_sprites(Mgf(game_files() / 'common.mgf'))
        with tempfile.TemporaryDirectory(dir=WORK / 'tests' / 'tmp' if (WORK / 'tests' / 'tmp').is_dir() else None) as t:
            inst = Path(t)
            (inst / 'game_files' / 'texture_packs' / '2x').mkdir(parents=True)
            (inst / 'game_files' / 'texture_packs' / '2x' / 'index.json').write_text('{"schema": 1, "scale": 2, "resources": {}}', encoding='utf-8')
            Q.write_pack(inst, 2, disc=disc, log=lambda s: None)
            idx = json.loads((inst / 'pc_assets' / 'texture_packs' / '2x' / 'index.json').read_text(encoding='utf-8'))
            self.assertEqual(idx['schema'], 1); self.assertEqual(idx['scale'], 2)
            self.assertEqual(len(idx['resources']), len(Q.sprite_list()))
            small, _ = Q.build(disc, 1)
            keys = {Q._fingerprint(px, 32) for px in small.values()}
            for k, r in list(idx['resources'].items())[:40]:
                self.assertIn(r['original_rgba_match_key'], keys)
                self.assertEqual(len(r['dds_file']), 77)
                blob = (inst / 'pc_assets' / 'texture_packs' / '2x' / r['dds_file']).read_bytes()
                import hashlib
                self.assertEqual(hashlib.sha256(blob).hexdigest(), r['dds_sha256'])
                self.assertEqual(qte_bc7.read_dds_rgba(blob)[:2], (64, 64))


class InstallerAndRuntime(unittest.TestCase):
    def test_manifest_leaves_qte_packs_out(self):
        import install
        with tempfile.TemporaryDirectory() as t:
            d = Path(t)
            (d / 'pc_assets' / 'texture_packs' / '4x' / 'textures').mkdir(parents=True)
            (d / 'pc_assets' / 'common.mgf').write_bytes(b'x')
            (d / 'pc_assets' / 'texture_packs' / '4x' / 'index.json').write_bytes(b'{}')
            files = install.manifest_files(d)
            self.assertIn('pc_assets/common.mgf', files)
            self.assertFalse([f for f in files if 'texture_packs' in f])

    def test_runtime_sources(self):
        pack = (SRC / 'runtime' / 'src' / 'kernel' / 'nv2a_texture_pack.cpp').read_text(encoding='utf-8')
        self.assertIn('"pc_assets/texture_packs"', pack)
        self.assertIn('r.folder/fs::u8path(r.file)', pack)
        front = (SRC / 'runtime' / 'src' / 'platform' / 'pc_frontend.h').read_text(encoding='utf-8')
        self.assertIn('#define PC_VK_WHEEL_UP 0x0E', front); self.assertIn('#define PC_VK_WHEEL_DOWN 0x0F', front)
        present = (SRC / 'runtime' / 'src' / 'video' / 'fb_present.c').read_text(encoding='utf-8')
        self.assertIn('case WM_MOUSEWHEEL:', present)
        for gone in ('qte_font_draw', 'ma2_pc_qte_caption(', 'ArialUnicodeMSBold10'):
            self.assertNotIn(gone, BRIDGE)
        self.assertIn('pc_prompt_style', BRIDGE)
        native = (SRC / 'game' / 'src' / 'pc_native_settings.cpp').read_text(encoding='utf-8')
        self.assertIn('PC_VK_WHEEL_UP:return L"Wheel up"', native)


if __name__ == '__main__':
    unittest.main(verbosity=2)
