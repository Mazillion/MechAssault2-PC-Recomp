"""1.2.8 (report TOPJMO): Microsoft's compiler itself crashed (C1001 in xhash) and the installer reported an error in the source.
Run with the kit's Python:  python -B test_v128_compiler_crash.py
"""
import os, sys, unittest
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import isolate                                             # noqa: E402  (never the real %LOCALAPPDATA%\MechAssault2; first, before any installer import)
from test_v114 import Base, BuildRecovery                  # noqa: E402
import install, gui, gui_legacy                            # noqa: E402

NINJA = 'CMake + Ninja'
C1001 = [r'C:\Program Files\MSVC\14.52\include\xhash(1210): fatal error C1001: Internal compiler error.', 'ninja: build stopped: subcommand failed.']


class Classify(unittest.TestCase):
    def test_crash_is_told_apart_from_a_source_error(self):
        C = install.classify
        self.assertEqual(C(C1001, NINJA), 'compiler_crash')
        self.assertEqual(C(['LINK : fatal error LNK1000: Internal error during IMAGE::BuildImage'], NINJA), 'compiler_crash')
        for code in ('-1073741819', '-1073741795', '-1073740791', '-1073741571', '-1073740940'):   # 0xC0000005 1D 409 FD 374
            self.assertEqual(C(['FAILED: [code=%s] game/CMakeFiles/x.dir/recomp_0001.c.obj' % code, 'ninja: build stopped'], NINJA),
                             'compiler_crash', code)
        # a real error beside it, or an ordinary failure code: not a crash
        self.assertNotEqual(C(C1001 + ['recomp_0002.c(5): error C2065: undeclared identifier'], NINJA), 'compiler_crash')
        self.assertNotEqual(C(['FAILED: [code=2] x.obj', 'ninja: build stopped'], NINJA), 'compiler_crash')
        self.assertEqual(C(['fatal error C1060: compiler is out of heap space'], NINJA), 'out_of_memory')

    def test_every_window_has_advice(self):
        self.assertIn('not an error in the game', gui.FAILED['compiler_crash'][1])
        self.assertIn('Resume', gui_legacy.FAILURES['compiler_crash'][1])
        for text in (gui.FAILED['compiler_crash'], gui_legacy.FAILURES['compiler_crash']):   # 1.2.8 review: build/ is wiped after the
            self.assertNotIn('kept', ' '.join(text))                                         # last crash, and clang crashes too
            self.assertNotIn("Microsoft's compiler", ' '.join(text))


class Retry(BuildRecovery):
    def test_crash_retries_with_half_then_one_job_keeping_files(self):
        inst = self.installer(); inst.event = lambda *a: self.events.append(a); self.events = []
        self.fake_build(inst, [('compiler_crash', C1001), ('compiler_crash', C1001), 'ok'])
        self.assertEqual([c[1] for c in self.calls], [8, 4, 1])
        self.assertIn('obj1.obj', self.calls[1][2])
        self.assertTrue(any('RECOVERY' in l and 'compiler crashed' in l for l in self.lines), self.lines)
        self.assertEqual([e[0] for e in self.events if e[0] == 'recovery'], ['recovery', 'recovery'])

    def test_third_crash_stops_as_a_compiler_crash(self):
        inst = self.installer()
        with self.assertRaises(install.Stop) as cm:
            self.fake_build(inst, [('compiler_crash', C1001)] * 3)
        self.assertEqual(cm.exception.kind, 'compiler_crash'); self.assertEqual(len(self.calls), 3)


del Base, BuildRecovery

if __name__ == '__main__':
    unittest.main()
