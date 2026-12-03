"""1.2.4: RECOMP_ASYNC_IO=0 turns asynchronous I/O off (up to 1.2.3 any value, 0 included, turned it on).

Checks the bridge reads the switch's value through env_switch.h, that main.c still defaults it to 1, and builds + runs
the C unit test tests/game/env_switch_test.c when the MSVC x64 tools are found (else that test is skipped).
"""
import subprocess, sys, tempfile, unittest
from pathlib import Path
sys.path.insert(0, __import__('os').path.dirname(__import__('os').path.abspath(__file__)))
import isolate                                             # noqa: E402,F401  (never the real %LOCALAPPDATA%\MechAssault2)

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
RT = REPO / 'kit' / 'source' / 'runtime' / 'src' / 'kernel'
sys.path.insert(0, str(HERE))
from test_update_notice import vcvars, NO_WINDOW                         # noqa: E402


class AsyncIoSwitch(unittest.TestCase):
    def test_bridge_reads_the_value(self):
        src = (RT / 'kernel_bridge.c').read_text(encoding='utf-8')
        body = src[src.index('static int bridge_async_io_enabled(void)'):][:600]
        self.assertIn('env_switch_on(getenv("RECOMP_ASYNC_IO"))', body)
        self.assertNotIn('getenv("RECOMP_ASYNC_IO") ?', src)
        self.assertIn('#include "env_switch.h"', src)
        self.assertIn('[ASYNC-IO] off', body)

    def test_default_stays_on(self):
        main = (REPO / 'kit' / 'source' / 'game' / 'src' / 'main.c').read_text(encoding='utf-8')
        self.assertIn('if (!getenv("RECOMP_ASYNC_IO")) _putenv_s("RECOMP_ASYNC_IO", "1");', main)

    def test_c_unit_test(self):
        bat = vcvars()
        if not bat:
            self.skipTest('MSVC x64 tools not found')
        with tempfile.TemporaryDirectory() as out:
            exe = Path(out) / 'env_switch_test.exe'
            script = Path(out) / 'build.cmd'
            script.write_text('@echo off\r\ncall "%s" >nul || exit /b 9\r\n'
                              'cl /nologo /W3 /WX tests\\game\\env_switch_test.c /Fo"%s\\\\" /Fe"%s"\r\n' % (bat, out, exe),
                              encoding='ascii')
            r = subprocess.run(['cmd', '/d', '/c', str(script)], cwd=REPO, capture_output=True, text=True, creationflags=NO_WINDOW,
                               timeout=600)
            self.assertEqual(r.returncode, 0, r.stdout[-3000:] + r.stderr[-2000:])
            r = subprocess.run([str(exe)], capture_output=True, text=True, creationflags=NO_WINDOW, timeout=120)
            self.assertEqual(r.returncode, 0, r.stdout)
            self.assertRegex(r.stdout, r'env_switch_test: \d+ checks, 0 failed')


if __name__ == '__main__':
    unittest.main(verbosity=2)
