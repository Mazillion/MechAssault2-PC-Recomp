"""What the installer carries of Python and Tcl: no test modules, no unsigned helper program that nothing uses; everything the installer, the
enhancer's own environment and the asset steps import is still there. And nvidia-smi is not started for another maker's card.

    py -3.13 tests/installer/test_kit_contents.py
"""
import ast, os, re, shutil, subprocess, sys, tempfile, unittest
from pathlib import Path
from unittest import mock
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import isolate                                             # noqa: E402  (never the real %LOCALAPPDATA%\MechAssault2; first, before any installer import)

REPO = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(REPO / 'installer-exe'), str(REPO / 'kit' / 'installer')]
import pack_installer, precheck                             # noqa: E402

NO_WINDOW = 0x08000000
TESTS = re.compile(r'^(_test\w+|_ctypes_test)$')


class Contents(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp(prefix='ma2 kit python '))
        cls.py = {rel[7:]: p for rel, p in pack_installer.files() if rel.startswith('python/')}
        for rel, p in cls.py.items():
            out = cls.tmp / rel; out.parent.mkdir(parents=True, exist_ok=True); shutil.copyfile(p, out)

    @classmethod
    def tearDownClass(cls): shutil.rmtree(cls.tmp, True)

    def run_py(self, *args):
        env = {k: v for k, v in os.environ.items() if not k.startswith(('PYTHON', 'TCL', 'TK'))}
        return subprocess.run([str(self.tmp / 'python.exe'), '-B', '-s', *args], stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=300,
                              env=dict(env, PYTHONNOUSERSITE='1'), cwd=str(self.tmp), creationflags=NO_WINDOW)

    def test_nothing_left_that_nobody_uses(self):
        self.assertEqual([r for r in self.py if TESTS.match(Path(r).stem) or 'nmake' in r.lower() or 'tcltest' in r], [])
        exes = sorted(r for r in self.py if r.lower().endswith('.exe'))              # a new program in the kit has to be named here
        self.assertEqual(exes, ['Lib/venv/scripts/nt/venvlauncher.exe', 'Lib/venv/scripts/nt/venvwlauncher.exe', 'python.exe', 'pythonw.exe'])

    def test_nothing_that_stays_imports_them(self):
        hits = []
        for rel, p in pack_installer.files():
            if not rel.endswith('.py'): continue
            for n in ast.walk(ast.parse(p.read_bytes())):
                names = [a.name for a in n.names] if isinstance(n, ast.Import) else [n.module or ''] if isinstance(n, ast.ImportFrom) and not n.level else []
                hits += ['%s: %s' % (rel, m) for m in names if TESTS.match(m.split('.')[0])]
        self.assertEqual(hits, [])

    def test_every_module_still_loads(self):
        """Every extension module that stays, and every module the kit's own scripts name, loads in the packed Python."""
        names = {Path(r).stem for r in self.py if r.startswith('DLLs/') and r.endswith('.pyd')}
        for rel, p in pack_installer.files():
            if rel.endswith('.py') and not rel.startswith('python/'):
                for n in ast.walk(ast.parse(p.read_bytes())):
                    if isinstance(n, ast.Import): names |= {a.name.split('.')[0] for a in n.names}
                    elif isinstance(n, ast.ImportFrom) and n.module and not n.level: names.add(n.module.split('.')[0])
        std = sorted(n for n in names if n in sys.stdlib_module_names)
        self.assertGreater(len(std), 40)
        r = self.run_py('-c', 'import importlib,sys\nbad=[]\nfor n in sys.argv[1:]:\n try: importlib.import_module(n)\n except Exception as e: bad.append((n,repr(e)))\nprint(bad)', *std)
        real = subprocess.run([sys.executable, '-c', 'import importlib,sys\nbad=[]\nfor n in sys.argv[1:]:\n try: importlib.import_module(n)\n except Exception as e: bad.append((n,repr(e)))\nprint(bad)', *std],
                              stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=300, creationflags=NO_WINDOW)
        self.assertEqual(r.stdout, real.stdout, r.stderr)                            # the same (POSIX-only ones) as in the whole Python

    def test_tcl_and_the_enhancers_environment(self):
        r = self.run_py('-c', "import tkinter; t = tkinter.Tcl(); print(t.eval('package require http'), t.eval('info patchlevel'))")
        self.assertEqual(r.returncode, 0, r.stderr)
        env = self.tmp.parent / (self.tmp.name + ' env'); self.addCleanup(shutil.rmtree, env, True)
        r = self.run_py('-m', 'venv', str(env)); self.assertEqual(r.returncode, 0, r.stdout + r.stderr)     # with pip from the bundled wheel, offline
        r = subprocess.run([str(env / 'Scripts/python.exe'), '-c', 'import unittest, doctest, pip; print(pip.__version__)'], stdin=subprocess.DEVNULL, capture_output=True, text=True,
                           timeout=120, creationflags=NO_WINDOW)
        self.assertEqual(r.returncode, 0, r.stderr)


class NvidiaSmi(unittest.TestCase):
    AMD = {'name': 'AMD Radeon RX 7600', 'vram': 8 << 30, 'vendor': 'amd', 'source': 'dxgi'}
    NV = {'name': 'NVIDIA GeForce RTX 4060', 'vram': 8 << 30, 'vendor': 'nvidia', 'source': 'dxgi'}

    def started(self, dx, reg=()):
        runs = []
        def run(args, **kw): runs.append(str(args[0])); raise OSError('not here')
        dxgi = mock.Mock(side_effect=OSError('no DXGI')) if dx is None else (lambda: [dict(g) for g in dx])
        with mock.patch.object(precheck, 'dxgi_adapters', dxgi), mock.patch.object(precheck, '_registry_gpus', lambda: [dict(g) for g in reg]), \
             mock.patch.object(subprocess, 'run', run):
            gpus = precheck.detect_gpus()
        return [r for r in runs if 'nvidia-smi' in r], [g['vendor'] for g in gpus]

    def test_only_for_nvidia_or_when_unknown(self):
        self.assertEqual(self.started([self.AMD]), ([], ['amd']))
        self.assertEqual(self.started([self.AMD], [self.AMD]), ([], ['amd']))
        self.assertEqual(len(self.started([self.NV])[0]), 1)
        self.assertEqual(len(self.started([self.AMD], [self.NV])[0]), 1)                  # a laptop: NVIDIA named by the registry only
        self.assertEqual(len(self.started(None, [self.AMD])[0]), 1)                       # DXGI failed: asked, as before
        self.assertEqual(len(self.started([])[0]), 1)

    def test_the_install_step_asks_the_same_way(self):
        src = (REPO / 'kit/installer/install.py').read_text(encoding='utf-8')
        self.assertEqual(re.findall(r'(?m)^\s+gpu = nvidia_gpu\(\)(.*)$', src)[0][:15], ' if not cards o'); self.assertEqual(src.count('nvidia_gpu()'), 2)


if __name__ == '__main__': unittest.main()
