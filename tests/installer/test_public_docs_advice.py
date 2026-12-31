"""README.md and docs/: no text tells a reader how to switch off or override a Windows protection (SmartScreen, Smart App Control,
Controlled Folder Access) or to weaken an antivirus. They say what happens and why, how to check the file, that the decision is the
reader's, and link to Microsoft's help pages. (The texts of the installer and the game: test_blocked_advice.py.)

    py -3.13 tests/installer/test_public_docs_advice.py
"""
import os, re, sys, unittest
from pathlib import Path
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import isolate                                             # noqa: E402  (never the real %LOCALAPPDATA%\MechAssault2; first, before any installer import)

REPO = Path(__file__).resolve().parents[2]
BAD = re.compile(r"run anyway|more info\W{0,3},? then|(no|without a) way around|turned back on|can turn it off|"
                 r"(turn|switch) (off )?(Smart App Control|SmartScreen|Controlled Folder Access)|"
                 r"(Smart App Control|SmartScreen|Controlled Folder Access) can be (turned|switched) off|block the installer completely", re.I)


def flat(name): return re.sub(r'\s+', ' ', (REPO / name).read_text(encoding='utf-8'))


class PublicDocs(unittest.TestCase):
    def test_no_steps_against_a_protection(self):
        files = ['README.md', 'PRIVACY.md', *sorted('docs/' + f.name for f in (REPO / 'docs').glob('*.md'))]
        self.assertGreater(len(files), 5)
        self.assertEqual([(n, m.group()) for n in files for m in BAD.finditer(flat(n))], [])

    def test_readme(self):
        t = flat('README.md')
        for w in ('Install%20guide.txt', 'whether you run it is your decision', 'with Smart App Control on, Windows may block it', 'https://support.microsoft.com/'): self.assertIn(w, t)
        # 1.2.8: 2.0's docs/what-the-installer-does.md is not in 1.x; the install guide says how to check the file.
        g = flat('kit/defaults/Docs/Install guide.txt')
        for w in ('Get-FileHash -LiteralPath', 'SHA256SUMS.txt', 'your decision', 'https://support.microsoft.com/'): self.assertIn(w, g)


if __name__ == '__main__': unittest.main()
