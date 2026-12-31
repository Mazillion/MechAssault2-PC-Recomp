"""1.2.8 (report PD4GMM): a radar icon whose picture is empty is left out instead of crashing the game.

Checks that the patch set asks before the picture is drawn (MovieSpriteInstance_RenderFrame, sub_000B25F0), that the radar's
shutdown (sub_00203BD1) lets its icons forget the pictures it deletes, and the helpers with their test hook.
"""
import json, os, sys, unittest
from pathlib import Path
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import isolate                                             # noqa: E402,F401  (never the real %LOCALAPPDATA%\MechAssault2)

KIT = Path(__file__).resolve().parents[2] / 'kit'


class EmptyPicture(unittest.TestCase):
    def lines(self, chunk):
        return [l.strip() for op in json.loads((KIT / 'patches' / 'diff' / chunk).read_text(encoding='utf-8')) for l in op[2] if isinstance(l, str)]

    def test_both_hooks_are_in_the_patch_set(self):
        draw = [l for l in self.lines('recomp_0018.c.json') if l.startswith('if (ma2_movie_frame_empty(esi, ebp)) goto loc_000B269E;')]
        self.assertEqual(len(draw), 1)
        self.assertIn('int ma2_movie_frame_empty(uint32_t inst, uint32_t entry);', self.lines('recomp_0018.c.json'))
        self.assertEqual(len([l for l in self.lines('recomp_0053.c.json') if l.startswith('ma2_radar_icons_forget(edi);')]), 1)
        self.assertIn('void ma2_radar_icons_forget(uint32_t radar);', self.lines('recomp_0053.c.json'))

    def test_the_helpers(self):
        src = (KIT / 'source' / 'game' / 'src' / 'recomp_manual.c').read_text(encoding='utf-8')
        fn = src[src.index('int ma2_movie_frame_empty(uint32_t inst, uint32_t entry)'):][:1400]
        self.assertIn('getenv("RECOMP_TEST_EMPTY_PICTURE")', fn)
        self.assertLess(fn.index('return 0;'), fn.index('return 1;'))
        self.assertIn('void ma2_radar_icons_forget(uint32_t radar)', src)
        self.assertIn('#include "ma2_empty_picture.h"', src)


if __name__ == '__main__':
    unittest.main()
