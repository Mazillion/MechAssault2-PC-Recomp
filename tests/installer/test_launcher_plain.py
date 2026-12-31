"""RecompLauncher's zip as plain files (1.2.8, as in 2.0): made from an installer, unpacked over an older release in a folder with spaces and a letter
outside ASCII, then started exactly as recomplauncher.json says. Also what goes wrong with it: a zip unpacked only in part, a file cut off, an
older release's file still in its place, a leftover that can't be removed, files of the player between ours. No window, no game, no disc.

    py -3.13 tests/installer/test_launcher_plain.py
"""
import hashlib, json, os, shutil, struct, subprocess, sys, tempfile, unittest, zipfile
from pathlib import Path
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import isolate                                             # noqa: E402  (never the real %LOCALAPPDATA%\MechAssault2; first, before any installer import)


def local_env(path):
    """Local AppData of the Pythons this test starts: a folder of its own, never the real one."""
    return {'LOCALAPPDATA': os.fspath(path)}

REPO = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(REPO / 'installer-exe'), str(REPO / 'tools'), str(REPO / 'kit' / 'installer')]
import build_release, install, launcher_start, pack_installer, precheck      # noqa: E402

NO_WINDOW = 0x08000000
OLD = 'MechAssault 2 Expanded Installer.exe'
PROGRAM = b'MZ the 1.2.7 installer MA2KEND1'                                                # stands for a published one: the test's kit knows its hash
LEFT = ('python/Lib/old_module.py', 'installer/data/gone.json', 'source/game/src/old_part/gone.c')      # in an older kit only


def installer(path, entries):
    """An installer with the kit `entries` [(path, bytes)] as pack_installer.py writes it (stored, not compressed: quick)."""
    index = bytearray(b'MA2KIT01' + struct.pack('<I', len(entries)))
    for n, b in entries: index += struct.pack('<H', len(n.encode())) + n.encode() + struct.pack('<QQB', len(b), len(b), 0)
    h = hashlib.sha256(index)
    for _, b in entries: h.update(b)
    body = bytes(index) + b''.join(b for _, b in entries); stub = b'MZ' + b'stub' * 100
    path.write_bytes(stub + body + struct.pack('<QQ', len(stub), len(body)) + h.hexdigest()[:16].encode() + b'MA2KEND1')
    return h.hexdigest()[:16]


class PlainZip(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp(prefix='ma2 plain zip ')); cls.exe = cls.tmp / OLD
        known = lambda b: b.replace(b'PUBLISHED = (', b"PUBLISHED = ('%s', " % hashlib.sha256(PROGRAM).hexdigest().encode(), 1)
        cls.kit = [(n, known(p.read_bytes()) if n == 'installer/launcher_start.py' else p.read_bytes()) for n, p in pack_installer.files()]
        cls.id = installer(cls.exe, cls.kit)
        cls.zip = build_release.make_launcher_zip(cls.exe, REPO / 'recomplauncher.json', cls.tmp / 'r.zip', '2026.12.27')
        old = cls.tmp / 'old.exe'                                                       # an older plain zip: files that are gone now, two that have changed since
        cls.old_id = installer(old, [(n, b + b'# old' if n in ('installer/gui.py', 'toolkit/NOTICE') else b) for n, b in cls.kit] + [(n, b'old ' + n.encode()) for n in LEFT])
        cls.old_zip = build_release.make_launcher_zip(old, REPO / 'recomplauncher.json', cls.tmp / 'old.zip', '2026.12.01')
        cls.prof = json.loads((REPO / 'recomplauncher.json').read_text(encoding='utf-8'))
        cls.rel = cls.tmp / 'My Games' / 'M\u00fcller 2'; cls.setup = cls.rel / 'Setup'

    def setUp(self):
        """The folder as the launcher leaves it: the new zip over a 1.2.7 release, with a file of the player."""
        self.fresh(); self.unpack(self.zip)

    def fresh(self):
        for p in self.rel.rglob('*') if self.rel.is_dir() else []:
            if p.is_file(): os.chmod(p, 0o666)
        shutil.rmtree(self.rel, True); self.rel.mkdir(parents=True)
        (self.rel / OLD).write_bytes(PROGRAM); (self.rel / 'my notes.txt').write_text('mine')

    def unpack(self, path, only=lambda n: True):
        with zipfile.ZipFile(path) as z: z.extractall(self.rel, [n for n in z.namelist() if only(n)])

    def built(self, ident):
        """The game of that kit is built already: the setup step then succeeds without a disc."""
        dest = self.rel / precheck.FOLDER_NAME
        for n in ('MechAssault 2.exe', 'game_files/ma2.xbe', 'pc_assets/common.mgf'):
            (dest / n).parent.mkdir(parents=True, exist_ok=True); (dest / n).write_bytes(b'x')
        (dest / precheck.STAMP).write_text(json.dumps({'kit_id': ident, 'version': install.VERSION}), encoding='utf-8')

    def everything(self): return {p.relative_to(self.rel).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest() for p in self.rel.rglob('*') if p.is_file()}

    def works(self):
        r = self.prepare(); out = r.stdout.decode('utf-8', 'replace').splitlines()
        self.assertEqual((r.returncode, 'progress 1 Already built' in out), (0, True), r.stdout + r.stderr); return out

    def refused(self, *names):
        """The setup stops before anything is built, names the files, says what to do, and has changed nothing."""
        before = self.everything(); r = self.prepare(); last = r.stdout.decode('utf-8', 'replace').splitlines()[-1]
        self.assertEqual(r.returncode, 1, last); self.assertEqual(self.everything(), before)
        for n in names + ('Nothing was built', 'unpack it again over this folder', "don't add an exception"): self.assertIn(n, last)
        self.assertNotIn(b'RecompLauncher setup:', r.stdout); return last

    @classmethod
    def tearDownClass(cls): shutil.rmtree(cls.tmp, True)

    def start(self, program, args, env=(), **more):
        """As the launcher: the program's own folder, {install} filled in, nothing else changed. A foreign Python's variables are set."""
        local = self.tmp / 'local'; temp = self.tmp / 'not there yet'
        shutil.rmtree(temp, True)
        e = {k: v for k, v in os.environ.items() if not k.upper().startswith(('MA2_', 'RECOMP_', 'PYTHON'))}
        e.update(local_env(local), TEMP=str(temp), TMP=str(temp), RECOMPLAUNCHER='1', PYTHONHOME='C:/nowhere', PYTHONPATH='C:/nowhere', TCL_LIBRARY='C:/nowhere',
                 MA2_SHORTCUT_DIR=str(self.tmp / 'lnk'), MA2_DOCUMENTS_DIR=str(self.tmp / 'docs'), **dict(env))
        e.update(more); fill = lambda s: s.replace('{install}', str(self.rel).replace('\\', '/'))
        p = self.rel / program
        return subprocess.run([str(p)] + [fill(a) for a in args], cwd=str(p.parent), env=e, stdin=subprocess.DEVNULL, capture_output=True, timeout=180, creationflags=NO_WINDOW)

    def prepare(self):
        p = self.prof['prepare']
        return self.start(p['program'][0], [a for a in p['args'] if '{input:' not in a])              # the kept build: no copy given

    def test_1_the_zip_is_the_installers_kit(self):
        self.assertEqual(build_release.check_launcher_zip(self.zip, self.exe), [])
        with zipfile.ZipFile(self.zip) as z:
            names = z.namelist(); self.assertEqual(len(names), len(self.kit) + 2)
            self.assertFalse([n for n in names if 'installer.exe' in n.lower()]); k = json.loads(z.read('Setup/kit.json'))
        self.assertEqual(k['kit_id'], self.id); self.assertEqual({n: [len(b), hashlib.sha256(b).hexdigest()] for n, b in self.kit}, k['files'])
        other = self.tmp / 'other.exe'; installer(other, [(n, b + b' ' if n == 'installer/gui.py' else b) for n, b in self.kit])
        probs = ' '.join(build_release.check_launcher_zip(self.zip, other)); self.assertIn('2 files differ', probs); self.assertIn('Setup/installer/gui.py', probs)

    def test_2_setup_runs_and_the_built_game_is_known_by_the_installers_id(self):
        self.built(self.id); out = self.works(); self.assertEqual(out[-1], 'progress 1 Already built'); self.assertRegex(out[0], '^progress 0 ')
        self.assertFalse((self.rel / OLD).exists()); self.assertTrue((self.rel / 'my notes.txt').is_file())           # the old program goes, the player's file stays
        with zipfile.ZipFile(self.zip) as z:
            for i in z.infolist(): self.assertEqual((self.rel / i.filename).read_bytes(), z.read(i), i.filename)     # nothing of the release was changed
        have = {p.relative_to(self.setup).as_posix() for p in self.setup.rglob('*') if p.is_file()}
        self.assertEqual(have, {n for n, _ in self.kit} | {'kit.json', 'kits/%s.json' % self.id})                   # and nothing written into it but the record (no .pyc)
        self.assertEqual([p.name for p in (self.tmp / 'not there yet').glob('MA2RecompInstaller-*')], [])        # nothing unpacked to TEMP
        # An install of another build: not taken for this one, and a setup that stops removes nothing.
        self.built('0123456789abcdef'); (self.rel / OLD).write_bytes(PROGRAM); before = self.everything()
        r = self.prepare(); self.assertNotIn(b'Already built', r.stdout); self.assertNotEqual(r.returncode, 0)          # (it needs the disc: this folder has none)
        self.assertEqual({k: v for k, v in self.everything().items() if k in before}, before)

    def test_3_a_missing_cut_off_or_old_file_stops_the_setup(self):
        self.built(self.id); p = self.setup / 'source/game/src/bots/ma2_bots_core.c'; data = p.read_bytes()
        for name, spoil in (('missing', p.unlink), ('empty', lambda: p.write_bytes(b'')), ('cut off', lambda: p.write_bytes(data[:len(data) // 2])),
                            ('an older one of the same length', lambda: p.write_bytes(data[:-1] + b' '))):
            with self.subTest(name): spoil(); self.refused('1 file(s)', 'source/game/src/bots/ma2_bots_core.c')
        p.write_bytes(data); self.assertEqual(launcher_start.wrong(self.setup), [])
        k = self.setup / 'kit.json'; text = k.read_text()
        for bad in (None, text[:5000], '{}', '{"kit_id": "%s", "files": {}}' % self.id, '{"kit_id": "%s", "files": ["installer/install.py"]}' % self.id, text.replace('"installer/gui.py"', '"../installer/gui.py"')):
            k.unlink(missing_ok=True)
            if bad is not None: k.write_text(bad)
            self.refused('kit.json')
        k.write_text(text); self.works()

    def test_5_a_new_zip_over_an_old_one(self):
        self.fresh(); self.unpack(self.old_zip); self.built(self.old_id); self.works(); (self.rel / OLD).write_bytes(b'not one of ours MA2KEND1')
        mine = {'source/game/src/mine.c': b'int mine;', 'python/Lib/mine.py': b'x = 1', 'installer/data/mine.json': b'mine', LEFT[1]: b'changed by the player'}
        self.unpack(self.zip)
        for n, d in mine.items(): (self.setup / n).write_bytes(d)
        self.built('0123456789abcdef'); before = self.everything(); self.assertNotEqual(self.prepare().returncode, 0)                    # this setup stops: all of it stays
        self.assertEqual({k: v for k, v in self.everything().items() if k in before}, before)
        shutil.rmtree(self.rel / precheck.FOLDER_NAME / '_work')          # (1.2.8: that update stopped at its first step and left its saved progress)
        self.built(self.id)
        stuck = self.setup / LEFT[0]
        with open(stuck, 'rb'):                                                                       # another program holds one: said, not hidden, and tried again
            out = self.works(); self.assertTrue(any('1 file(s) of an older version could not be removed' in l and LEFT[0] in l for l in out), out)
        self.assertTrue(stuck.is_file()); self.assertFalse((self.setup / LEFT[2]).parent.exists()); os.chmod(stuck, 0o444)               # now it is only read-only
        self.assertEqual(self.works()[-1], 'progress 1 Already built'); self.assertFalse(stuck.exists())
        for n, d in mine.items(): self.assertEqual((self.setup / n).read_bytes(), d)                   # changed or never ours: stays
        self.assertEqual((self.rel / OLD).read_bytes(), b'not one of ours MA2KEND1'); self.assertEqual([p.name for p in (self.setup / 'kits').iterdir()], [self.id + '.json'])

    def test_5b_the_installer_program_of_an_older_zip(self):
        """It goes only when it is byte for byte one that we published; nothing is said about another file of that name."""
        from unittest import mock
        old = self.rel / OLD; ours = b'MZ' + b'k' * 5000 + b'MA2KEND1'; self.assertEqual((launcher_start.OLD_PROGRAM, len(set(launcher_start.PUBLISHED))), (OLD, 8))
        self.assertTrue(all(len(h) == 64 and set(h) <= set('0123456789abcdef') for h in launcher_start.PUBLISHED))
        with mock.patch.object(launcher_start, 'PUBLISHED', (hashlib.sha256(ours).hexdigest(),)):
            for name, data in (('unknown', b'mine'), ('empty', b''), ('changed', ours.replace(b'kk', b'kK', 1)), ('cut off', ours[:3000]), ('cut off, our end', ours[3000:]), ('longer', ours + b' ')):
                with self.subTest(name): old.write_bytes(data); self.assertEqual(launcher_start.old_program(self.setup), ''); self.assertEqual(old.read_bytes(), data)
            for name, mode in (('ours', 0o666), ('ours, read-only', 0o444)):
                with self.subTest(name): os.path.exists(old) and old.unlink(); old.write_bytes(ours); os.chmod(old, mode); self.assertEqual(launcher_start.old_program(self.setup), ''); self.assertFalse(old.exists())
            old.write_bytes(ours)
            with open(old, 'rb'): self.assertEqual(launcher_start.old_program(self.setup), 'Windows would not remove it')
            self.assertEqual(old.read_bytes(), ours)
        self.built(self.id); out = self.works(); self.assertEqual(old.read_bytes(), ours); self.assertFalse([l for l in out if OLD in l], out); old.unlink()      # the real list: not one of them

    def test_6_an_unpacking_that_stopped_halfway(self):
        with zipfile.ZipFile(self.zip) as z: names = z.namelist()
        new = {n: b for n, b in self.kit if n == 'installer/gui.py'}
        for name, part in (('the first half', names[:len(names) // 2]), ('without its list', [n for n in names if n != 'Setup/kit.json']), ('only its list', ['recomplauncher.json', 'Setup/kit.json'])):
            with self.subTest(name):
                self.fresh(); self.unpack(self.old_zip); self.built(self.old_id); self.works(); (self.rel / OLD).write_bytes(PROGRAM)
                self.unpack(self.zip, lambda n: n in part)
                self.assertEqual((self.setup / 'installer/gui.py').read_bytes() == new['installer/gui.py'], 'Setup/installer/gui.py' in part)
                self.refused('toolkit/NOTICE')
                self.unpack(self.zip); self.built(self.id); self.works(); self.assertFalse((self.rel / OLD).exists())                     # unpacked again: as if nothing had been
                self.assertEqual({p.relative_to(self.setup).as_posix() for p in self.setup.rglob('*') if p.is_file()}, {n for n, _ in self.kit} | {'kit.json', 'kits/%s.json' % self.id})

    def test_7_a_foreign_file_is_not_built_from(self):
        """What the build, the translation and the install take from the kit, with and without files that are not the kit's."""
        look = ("import sys, json, tempfile, pathlib; sys.path.insert(0, sys.argv[1]); import install as i, shutil\n"
                "K = i.KIT; t = pathlib.Path(tempfile.mkdtemp()); out = {}\n"
                "want = i.tree_files(K / 'source' / 'runtime', 'runtime/'); want.update(i.tree_files(K / 'source' / 'game', 'game/', skip=('bringup',))); out['quick'] = sorted(want)\n"
                "shutil.copytree(K / 'source' / 'game', t / 'game', ignore=i.not_the_kits); shutil.copytree(K / 'defaults' / 'Licenses', t / 'lic', ignore=i.not_the_kits)\n"
                "for n in ('templates', 'tools'): shutil.copytree(K / 'toolkit' / n, t / n, ignore=i.not_the_kits)\n"
                "shutil.copytree(K / 'enhancer', t / 'enhancer', ignore=i.not_the_kits); out['copied'] = sorted(p.relative_to(t).as_posix() for p in t.rglob('*'))\n"
                "out['hash'] = i.gen_fingerprint(); out['docs'] = sorted(p.name for p in (K / 'defaults' / 'Docs').rglob('*') if i.kit_has(p)); shutil.rmtree(t); print(json.dumps(out))")
        def seen():
            r = subprocess.run([str(self.setup / 'python/python.exe'), '-E', '-B', '-s', '-c', look, str(self.setup / 'installer')], stdin=subprocess.DEVNULL, capture_output=True, timeout=180, creationflags=NO_WINDOW,
                               env=dict(os.environ, **local_env(self.tmp / 'local')))
            self.assertEqual(r.returncode, 0, r.stderr[-2000:]); return json.loads(r.stdout)
        whole = seen(); self.assertGreater(len(whole['quick']), 200); self.assertTrue(whole['docs'])
        for n in ('source/game/src/bots/mine.c', 'source/runtime/src/mine/mine.h', 'source/game/bringup/mine.py', 'toolkit/tools/recomp/mine.py', 'patches/mine.diff', 'enhancer/mine.py',
                  'defaults/Licenses/mine.txt', 'defaults/Docs/mine.txt'):
            (self.setup / n).parent.mkdir(parents=True, exist_ok=True); (self.setup / n).write_text('mine')
        self.assertEqual(seen(), whole)

    def test_4_play_without_the_game_opens_the_window_script(self):
        import ctypes
        k = ctypes.WinDLL('kernel32'); k.OpenMutexW.restype = ctypes.c_void_p
        if k.OpenMutexW(0x100000, 0, launcher_start.MUTEX): self.skipTest('another installer runs on this PC (this start would say so in a box)')
        gui = self.rel / 'Setup/installer/gui.py'; seen = self.tmp / 'seen.json'
        gui.write_text("import json, os, sys\nif __name__ == '__main__':\n    json.dump([sys.argv, os.environ.get('MA2_RECOMPLAUNCHER_DEST'), os.environ.get('PYTHONHOME'), "
                       "sys.executable], open(os.environ['SEEN'], 'w'))\n    sys.exit(3)\n", encoding='utf-8')
        kj = self.setup / 'kit.json'; j = json.loads(kj.read_text()); j['files']['installer/gui.py'] = [gui.stat().st_size, hashlib.sha256(gui.read_bytes()).hexdigest()]; kj.write_text(json.dumps(j))
        self.assertEqual(launcher_start.wrong(self.setup), [])                                       # (else a box on the screen says what is wrong)
        s = self.prof['start']; dest = s['env']['MA2_RECOMPLAUNCHER_DEST'].replace('{install}', str(self.rel))
        self.assertEqual([p for p in s['program'] if (self.rel / p).is_file()][-1], 'Setup/python/pythonw.exe')
        r = self.start(s['program'][-1], [], MA2_RECOMPLAUNCHER_DEST=dest, SEEN=str(seen), PYTHONHOME='')
        self.assertEqual(r.returncode, 3, r.stderr); argv, d, home, exe = json.loads(seen.read_text()); seen.unlink()
        self.assertEqual((Path(argv[0]).name, len(argv), d, home, Path(exe).name), ('gui.py', 1, dest, None, 'pythonw.exe'))
        r = self.start('Setup/python/pythonw.exe', ['-c', 'pass'], MA2_RECOMPLAUNCHER_DEST=dest, SEEN=str(seen), PYTHONHOME='')
        self.assertEqual(r.returncode, 0); self.assertFalse(seen.exists())                          # with a script it is just Python


if __name__ == '__main__': unittest.main()
