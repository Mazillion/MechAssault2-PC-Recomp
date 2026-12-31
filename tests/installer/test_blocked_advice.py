"""A file blocked by an antivirus: no text of ours tells a player to add an exception, allow a folder or take a file back from
quarantine. The installer program says plainly what was blocked, how to check that it is the published file, and where its log is.
And none tells a player how to switch off or override a Windows protection (SmartScreen, Smart App Control, Controlled Folder Access):
they say what happens and why, that the decision is the player's, and name Microsoft's help page.

    py -3.13 tests/installer/test_blocked_advice.py     (the stub rows need installer-exe/stub.exe: installer-exe/build_stub.cmd)
"""
import os, re, shutil, subprocess, sys, tempfile, unittest
from pathlib import Path
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import isolate                                             # noqa: E402  (never the real %LOCALAPPDATA%\MechAssault2; first, before any installer import)

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / 'kit' / 'installer'))
import install, precheck                                    # noqa: E402

STUB = REPO / 'installer-exe' / 'stub.exe'
NO_WINDOW = 0x08000000
# advice that would open a hole: an allowed folder, a restored file, a switched-off protection
BAD = re.compile(r"allow (the|this|your|%TEMP%)[^.]{0,30}\b(folder|MA2RecompInstaller)|restore (it|the file|the game)\b[^.]{0,40}|MA2RecompInstaller-\*"
                 r"|\bin your antivirus\b|\(or allow|turn Smart App Control off", re.I)

# steps to switch off or override a Windows protection, or a nudge either way (README.md and docs/: test_public_docs_advice.py)
OVERRIDE = re.compile(r"run anyway|choose more info|click \W?more info|(no|without a) way around|one-way Windows|turned back on|couldn't be turned|"
                      r"allow (the game|the editor|it|them)( there)?\b(?= *[,.;]| there)|check Windows Security before|"
                      r"(Smart App Control|SmartScreen|Controlled Folder Access|that setting|protection)( \w+){0,2} (be )?(turned|switched) off|"
                      r"(turn|switch)(ing)? (it|them|Smart App Control|SmartScreen|Controlled Folder Access) off|"
                      r"((turn|switch)(ing)? off|disabl(e|ing)) (it|them|Smart App Control|SmartScreen|Controlled Folder Access)\b", re.I)
PROTECTION = re.compile(r'SmartScreen|Smart App Control|Controlled Folder Access|Windows Security|Security software', re.I)
MS = 'https://support.microsoft.com/'


def shown(f):
    """The text of a file as a player reads it: of a program only its strings, put together as the program does."""
    text = f.read_text(encoding='utf-8')
    if f.suffix != '.txt':
        text = re.sub(r'(?m)^\s*(#|//).*$', '', text); text = re.sub(r"""['"]\s*\n\s*L?['"]""", '', text)
    return re.sub(r'\s+', ' ', text.replace("\\'", "'").replace('\\"', '"'))


def overrides(text):
    return ['...%s...' % text[max(0, m.start() - 60):m.end() + 40] for m in OVERRIDE.finditer(text) if PROTECTION.search(text[max(0, m.start() - 300):m.end() + 300])]


class Texts(unittest.TestCase):
    def test_no_text_overrides_a_windows_protection(self):
        files = [REPO / 'installer-exe/stub.cpp', REPO / 'recomplauncher.json', REPO / 'kit/source/runtime/src/kernel/kernel_bridge.c', REPO / 'kit/source/game/src/main.c',
                 REPO / 'kit/source/game/src/lang/pc_strings.json',
                 *sorted((REPO / 'kit/installer').glob('*.py')), *sorted((REPO / 'kit/enhancer').glob('*.py')), *sorted((REPO / 'kit/defaults').glob('*.txt')),
                 *sorted((REPO / 'kit/defaults/Docs').glob('*.txt')), *sorted((REPO / 'report-helper').glob('*.[ch]'))]
        self.assertGreater(len(files), 20)
        self.assertEqual([(f.name, h) for f in files if f.name != 'Changelog.txt' for h in overrides(shown(f))], [])

    def test_the_old_wordings_are_caught(self):                                      # each as it was shipped until 12-27
        for t in ('SmartScreen: choose More info, then Run anyway.', 'Smart App Control can be turned off in Windows Security.',
                  'Smart App Control is on. Turning it off is a one-way Windows setting', 'Turning Smart App Control off is a one-way Windows setting',
                  'Smart App Control, if it is on, can block unsigned programs with no way around', 'Smart App Control, when it is on, can block unsigned programs without a way around',
                  "Smart App Control may block programs. Check Windows Security before installing (on older Windows 11 builds it couldn't be turned back on once off)",
                  'Security software (such as Controlled folder access) may be blocking the game: allow the game there, then start it again.',
                  'Windows "Controlled Folder Access" can also block the game or the Scenario Editor: allow them there.'):
            self.assertTrue(overrides(t), t)

    def test_each_protection_is_explained(self):
        docs = {n: shown(REPO / 'kit/defaults' / n) for n in ('README.txt', 'Docs/Install guide.txt', 'Docs/Troubleshooting.txt')}
        for n in ('README.txt', 'Docs/Install guide.txt'):
            for w in ('SmartScreen', "isn't signed", 'Smart App Control on, it can\'t run', 'compiled on your PC', 'your decision', 'never changes', MS): self.assertIn(w, docs[n], n)
        for w in ("Get-FileHash -LiteralPath 'C:", 'SHA256SUMS.txt'): self.assertIn(w, docs['Docs/Install guide.txt'])
        self.assertIn("Get-FileHash -LiteralPath 'path of the installer'", docs['Docs/Troubleshooting.txt']); self.assertIn("Smart App Control on, it can't run", docs['Docs/Troubleshooting.txt'])
        self.assertIn('Windows Controlled Folder Access, if it is on, keeps programs', docs['README.txt'])
        gui = shown(REPO / 'kit/installer/gui.py')
        for head in ("('Windows warned me about the installer', '", "('Smart App Control', '"):
            body = gui[gui.index(head):]; body = body[:body.index("'),")]
            for w in ('your decision', 'never changes', MS): self.assertIn(w, body, head)
        self.assertIn('SHA256SUMS.txt', gui); self.assertIn(precheck.SAC_HELP, gui)

    # 1.2.8: the game's own save-file box (2.0 kernel_bridge.c) is not in 1.x, so its check is left out here.
    def test_no_text_asks_for_an_exception(self):
        files = [REPO / 'installer-exe/stub.cpp', REPO / 'README.md', *sorted((REPO / 'kit/installer').glob('*.py')), *sorted((REPO / 'kit/enhancer').glob('*.py')),
                 *sorted((REPO / 'kit/defaults').glob('*.txt')), *sorted((REPO / 'kit/defaults/Docs').glob('*.txt')), *sorted((REPO / 'report-helper').glob('*.c'))]
        self.assertGreater(len(files), 15); hits = []
        for f in files:
            if f.name == 'Changelog.txt': continue                                    # what older versions said and did
            text = f.read_text(encoding='utf-8')
            if f.suffix in ('.py', '.c', '.cpp'):                                    # strings only, put together as the program does
                text = re.sub(r'(?m)^\s*(#|//).*$', '', text); text = re.sub(r"""['"]\s*\n\s*L?['"]""", '', text)
            text = re.sub(r'\s+', ' ', text)
            for m in BAD.finditer(text):
                near = text[max(0, m.start() - 200):m.end() + 200]
                if re.search(r'antivirus|quarantin|protection history|Smart App Control', near, re.I): hits.append('%s: ...%s...' % (f.name, text[max(0, m.start() - 40):m.end() + 40]))
        self.assertEqual(hits, [])

    def test_the_advice_itself(self):
        self.assertIn('Keep your antivirus on', precheck.BLOCKED_NEXT); self.assertIn("don't add an exception", precheck.BLOCKED_NEXT); self.assertIn('send a report', precheck.BLOCKED_NEXT)
        for code in (225, 5):
            e = OSError(0, 'blocked', 'x.exe', code); e.winerror = code; t = str(install.os_stop(e, 'copy'))
            self.assertIn('Keep your antivirus on', t); self.assertIn('send a report', t)
            self.assertIn('Keep your antivirus on', install.launch_advice('x/MechAssault 2.exe', e))
        e = OSError(0, 'blocked', 'x.exe', 4551); e.winerror = 4551; t = str(install.os_stop(e, 'copy'))
        self.assertIn('no exception for one program', t); self.assertNotIn('antivirus', t.lower())     # Smart App Control is no antivirus, and trying again changes nothing

    def test_docs(self):
        t = ' '.join((REPO / 'kit/defaults/Docs/Troubleshooting.txt').read_text(encoding='utf-8').split())
        for w in ('Get-FileHash', 'SHA256SUMS.txt', "don't add an exception", 'stub-*.log'): self.assertIn(w, t)
        t = ' '.join((REPO / 'docs/linux-proton.md').read_text(encoding='utf-8').split())
        self.assertNotIn('2.0 goal', t); self.assertIn('there is no native Linux build', t)


@unittest.skipUnless(STUB.is_file(), 'build installer-exe/stub.exe first (installer-exe/build_stub.cmd)')
class Stub(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="ma2 blocked o'")); self.addCleanup(shutil.rmtree, self.tmp, True)
        (self.tmp / 't').mkdir(); (self.tmp / 'appdata').mkdir()

    def run_kit(self, files):
        from test_stub import installer_with
        exe = self.tmp / 'MechAssault 2 Expanded Installer.exe'; exe.write_bytes(installer_with(files))
        env = dict(os.environ, TEMP=str(self.tmp / 't'), TMP=str(self.tmp / 't'), LOCALAPPDATA=str(self.tmp / 'appdata'), RECOMP_TEST_LOCALAPPDATA=str(self.tmp / 'appdata'))
        r = subprocess.run([str(exe), '--help'], stdin=subprocess.DEVNULL, capture_output=True, timeout=120, env=env, cwd=str(self.tmp), creationflags=NO_WINDOW)
        logs = sorted((self.tmp / 'appdata/MechAssault2/Logs').glob('stub-*.log')); self.assertEqual(len(logs), 1)
        return exe, r, ' '.join(r.stderr.decode('utf-8', 'replace').split()), logs[0]

    def check(self, exe, r, t, log, code):
        self.assertEqual(r.returncode, 1, t); self.assertIn('blocked or removed', t); self.assertIn('Windows error %d)' % code, t)
        self.assertIn("Keep your antivirus on, and don't add an exception", t); self.assertIsNone(BAD.search(t), t)
        self.assertIn("Get-FileHash -LiteralPath '%s'" % str(exe).replace("'", "''"), t); self.assertIn('SHA256SUMS.txt', t)
        self.assertIn('MechAssault2-PC-Recomp/releases', t); self.assertIn(str(log), t); self.assertTrue(log.is_file())
        self.assertNotIn(os.environ.get('USERPROFILE', '\0').lower(), log.read_text(encoding='utf-8').lower())     # the log itself still names no profile folder

    def test_python_taken_away(self):
        self.check(*self.run_kit([('installer/install.py', b'print(1)\n', 0)]), code=2)

    def test_a_file_that_cannot_be_written(self):                                   # 'a' is a folder already: Windows says 5, access denied
        self.check(*self.run_kit([('a/b.txt', b'1', 0), ('a', b'2', 0)]), code=5)

    def test_the_command_it_names_works(self):
        import hashlib
        exe, r, t, log = self.run_kit([('installer/install.py', b'print(1)\n', 0)])
        cmd = re.search(r"Get-FileHash -LiteralPath '(?:[^']|'')+'", t).group()
        p = subprocess.run(['powershell.exe', '-NoProfile', '-NonInteractive', '-Command', '(%s).Hash' % cmd], stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=60, creationflags=NO_WINDOW)
        self.assertEqual(p.stdout.strip().lower(), hashlib.sha256(exe.read_bytes()).hexdigest(), p.stderr)


if __name__ == '__main__': unittest.main()
