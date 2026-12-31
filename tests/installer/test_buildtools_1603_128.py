"""1.2.8 (player report MA2-K7T67N): Microsoft's Build Tools ended with 1603 in the Visual C++ Redistributable part, because the
runtime already on that PC was damaged. The game does not need that part (the runtime on the PC is used without it), so after a 1603
the install runs once more without it.

    py -3.13 -B -m unittest test_buildtools_1603_128
"""
import collections, os, shutil, sys, unittest
from pathlib import Path
from unittest import mock

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import isolate                                                               # noqa: E402,F401  (never the real %LOCALAPPDATA%; first)
REPO = HERE.parents[1]
WORK = HERE.parent
sys.path.insert(0, str(REPO / 'kit' / 'installer'))
import precheck, install                                                     # noqa: E402

U = collections.namedtuple('usage', 'total used free')


class Args(unittest.TestCase):
    def test_redist_and_its_add_go(self):
        out = install.build_tools_args_without_redist(install.BUILD_TOOLS_ARGS)
        self.assertNotIn(install.REDIST_COMPONENT, out)
        self.assertEqual(len(out), len(install.BUILD_TOOLS_ARGS) - 2)
        self.assertEqual(out.count('--add'), install.BUILD_TOOLS_ARGS.count('--add') - 1)
        self.assertIn('Microsoft.VisualStudio.Workload.VCTools', out)
        self.assertIn('--includeRecommended', out)

    def test_the_original_list_is_kept(self):
        before = list(install.BUILD_TOOLS_ARGS)
        install.build_tools_args_without_redist(install.BUILD_TOOLS_ARGS)
        self.assertEqual(install.BUILD_TOOLS_ARGS, before)


class Retry(unittest.TestCase):
    def run_with(self, codes):
        work = WORK / 'tmp' / ('bt128-%d' % os.getpid()); work.mkdir(parents=True, exist_ok=True)
        calls, lines = [], []
        def fake_run(exe, args, *a, **k):
            calls.append(list(args)); return codes[len(calls) - 1]
        def fake_fetch(url, dest, *a, **k):
            Path(dest).write_bytes(b'MZ')
        try:
            with mock.patch.object(install.dl, 'fetch', fake_fetch), \
                 mock.patch.object(install.wine_host, 'use_clang', lambda: False), \
                 mock.patch.object(install.shutil, 'disk_usage', lambda p: U(100 * precheck.GB, 50 * precheck.GB, 50 * precheck.GB)), \
                 mock.patch.object(install, 'microsoft_signed', lambda p: True), \
                 mock.patch.object(install, 'reboot_pending', lambda: {'windows': False, 'vs': False}), \
                 mock.patch.object(install, 'mark_build_tools_installed', lambda: None), \
                 mock.patch.object(install, 'run_elevated', fake_run):
                try:
                    install.install_build_tools(work, lines.append)
                    stop = None
                except install.Stop as e:
                    stop = e
            self.assertFalse((work / 'vs_buildtools.exe').exists())
            return calls, lines, stop
        finally:
            shutil.rmtree(work, ignore_errors=True)

    def test_1603_then_ok(self):
        calls, lines, stop = self.run_with([1603, 0])
        self.assertIsNone(stop)
        self.assertEqual(len(calls), 2)
        self.assertIn(install.REDIST_COMPONENT, calls[0])
        self.assertNotIn(install.REDIST_COMPONENT, calls[1])
        self.assertTrue(any('without the Visual C++ Redistributable part' in l for l in lines))

    def test_1603_twice_stops_as_before(self):
        calls, lines, stop = self.run_with([1603, 1603])
        self.assertEqual(len(calls), 2)
        self.assertEqual((stop.kind, stop.code), ('compiler', 1603))

    def test_other_codes_are_not_retried(self):
        for code in (0, 3010, 1602, 5007):
            calls, lines, stop = self.run_with([code])
            self.assertEqual(len(calls), 1, code)

    def test_restart_asked_by_the_retry(self):
        calls, lines, stop = self.run_with([1603, 3010])
        self.assertEqual(len(calls), 2)
        self.assertEqual(stop.kind, 'compiler')


class CancelKept(unittest.TestCase):
    """1.2.8 review: Cancel while the bootstrapper is still held (the elevated Build Tools installer runs on): removing it fails,
    and that must neither hide 'cancelled' nor start the retry."""
    def run_cancel(self, first_code=None):
        work = WORK / 'tmp' / ('bt128c-%d' % os.getpid()); work.mkdir(parents=True, exist_ok=True)
        calls, lines = [], []
        def fake_run(exe, args, *a, **k):
            calls.append(list(args))
            if first_code is None: raise install.Stop('Cancelled.', 'cancelled')
            return first_code
        def fake_fetch(url, dest, *a, **k):
            Path(dest).write_bytes(b'MZ')
        real_unlink = Path.unlink
        def held_unlink(self, missing_ok=False):
            if self.name == 'vs_buildtools.exe': raise PermissionError(13, 'The process cannot access the file', str(self))
            return real_unlink(self, missing_ok=missing_ok)
        try:
            with mock.patch.object(install.dl, 'fetch', fake_fetch), \
                 mock.patch.object(install.wine_host, 'use_clang', lambda: False), \
                 mock.patch.object(install.shutil, 'disk_usage', lambda p: U(100 * precheck.GB, 50 * precheck.GB, 50 * precheck.GB)), \
                 mock.patch.object(install, 'microsoft_signed', lambda p: True), \
                 mock.patch.object(install, 'reboot_pending', lambda: {'windows': False, 'vs': False}), \
                 mock.patch.object(install, 'mark_build_tools_installed', lambda: None), \
                 mock.patch.object(install, 'run_elevated', fake_run), mock.patch.object(Path, 'unlink', held_unlink):
                try:
                    install.install_build_tools(work, lines.append, cancelled=lambda: first_code is not None)
                    stop = None
                except install.Stop as e:
                    stop = e
            return calls, lines, stop
        finally:
            shutil.rmtree(work, ignore_errors=True)

    def test_cancel_stays_cancel_when_the_bootstrapper_is_held(self):
        calls, lines, stop = self.run_cancel()
        self.assertIsNotNone(stop)
        self.assertEqual(stop.kind, 'cancelled')
        self.assertTrue(any('could not be removed' in l for l in lines), lines)

    def test_no_retry_after_cancel(self):
        calls, lines, stop = self.run_cancel(first_code=1603)
        self.assertEqual(len(calls), 1)


if __name__ == '__main__':
    unittest.main()
