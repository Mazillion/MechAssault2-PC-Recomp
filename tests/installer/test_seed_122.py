"""1.2.2 shader seed (BRIEF-seed.md): the install-time harvest and its safety rails.
  - Level exits: the harvest ends levels directly (level descriptor +0x10C / +0x118). A direct exit written while a
    cutscene level plays crashed the unload (run_hop2). Players must never reach that: the only new write is in
    harvest_frame, which returns at once unless the harvest is on (set only by --seed-harvest / --seed-harvest-mission),
    and which never writes while a cutscene level is up. Every other +0x10C write in the game source is one of the
    1.2.1 custom-scenario exits, listed here by function name.
  - The forced tour (bots core) never runs in a cutscene level.
Run with Python 3.13:  python -B test_seed_122.py
"""
import re, sys, unittest
from pathlib import Path

WORK = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(Path(__file__).resolve().parent))
import isolate                                                               # noqa: E402,F401  (never the real %LOCALAPPDATA%; first)

GAME = WORK / 'kit' / 'source' / 'game' / 'src'
SCN = GAME / 'scenario' / 'ma2_scenario.c'
BOTS = GAME / 'bots' / 'ma2_bots_core.c'

# Functions that wrote the level result before 1.2.2 (custom scenarios: the result screen, the editor's phantom level).
OLD_EXITS = {'end_decide', 'live_leave_phantom'}
FUNC = re.compile(r'^(?:static\s+)?(?:inline\s+)?[A-Za-z_][\w \*]*?\b(\w+)\s*\([^;{]*\)\s*\{?\s*$')


def functions(text):
    """(name, body) of each top-level function: a header line at column 0, braces counted from there."""
    lines = text.split('\n'); out = []; i = 0
    while i < len(lines):
        m = FUNC.match(lines[i]) if lines[i][:1] not in ('', ' ', '\t', '#', '/', '*', '}') else None
        if not m:
            i += 1; continue
        depth = 0; seen = False; body = []
        j = i
        while j < len(lines):
            s = re.sub(r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|/\*.*?\*/|//.*', '', lines[j])
            depth += s.count('{') - s.count('}'); seen = seen or '{' in s
            body.append(lines[j]); j += 1
            if seen and depth <= 0: break
            if not seen and j - i > 3: break
        if seen: out.append((m.group(1), '\n'.join(body)))
        i = j if seen else i + 1
    return out


RESULT_WRITE = re.compile(r'MEM32\(\s*[^)]*\+\s*0x10C\s*\)\s*=(?!=)\s*(?!0\s*;)')


class LevelExits(unittest.TestCase):
    def test_every_result_write_is_known(self):
        sites = {}
        for path in GAME.rglob('*.c'):
            if 'recomp' in path.parts and 'gen' in path.parts: continue
            for name, body in functions(path.read_text(encoding='utf-8', errors='replace')):
                if RESULT_WRITE.search(body): sites.setdefault(name, path.name)
        self.assertIn('harvest_frame', sites)
        extra = set(sites) - OLD_EXITS - {'harvest_frame'}
        self.assertFalse(extra, 'new level-result writes outside the harvest: %s' % sorted(extra))

    def test_harvest_exit_needs_the_harvest_and_no_cutscene(self):
        body = dict(functions(SCN.read_text(encoding='utf-8')))['harvest_frame']
        lines = [l.strip() for l in body.split('\n')]
        first = next(l for l in lines[1:] if l and l != '{')
        self.assertEqual(first, 'if (!g_harvest.on) return 0;')
        writes = [i for i, l in enumerate(lines) if RESULT_WRITE.search(l)]
        self.assertTrue(writes)
        gate = next(i for i, l in enumerate(lines) if l.startswith('if (vtable == INGAME_VT && g_harvest.hop >= 0'))
        self.assertIn('!pc_display_cinematic_active()', lines[gate])
        depth = 0
        for i in range(gate, max(writes) + 1):   # every write sits inside the gated block
            depth += lines[i].count('{') - lines[i].count('}')
            if i in writes: self.assertGreater(depth, 0, 'line %d is outside the cutscene gate' % i)

    def test_harvest_is_only_switched_on_by_its_arguments(self):
        text = SCN.read_text(encoding='utf-8')
        funcs = functions(text)
        for name, body in funcs:
            for m in re.finditer(r'g_harvest\.on\s*=(?!=)\s*([^;]+);', body):
                if name == 'harvest_args':
                    self.assertRegex(m.group(1), r'g_harvest\.(map|mission) >= 0')
                else:
                    self.assertEqual(m.group(1).strip(), '0', '%s switches the harvest on' % name)
        args = dict(funcs)['harvest_args']
        for line in args.split('\n'):
            if 'g_harvest.on =' in line and '= 0;' not in line:
                self.assertRegex(line, r'L"--seed-harvest(-mission)?"')

    def test_tour_stays_out_of_cutscenes(self):
        text = BOTS.read_text(encoding='utf-8')
        self.assertRegex(text, r'const int on = [^;]*!pc_display_cinematic_active\(\)')


if __name__ == '__main__':
    unittest.main()
