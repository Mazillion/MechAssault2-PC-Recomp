"""Run the installer test suites one process per file, as the 1.x release tooling does (tools/release.py run_suites).

    py -3.13 tools/run_suites.py [tests/installer] [--pattern test_*.py]

One process per suite matters: some suites patch installer modules for the whole process (tests/installer/rig.py replaces
precheck.default_install_folder), which breaks other suites when every file runs in one `unittest discover`.
Prints one line per suite; exit code 1 when any suite failed.
"""
import argparse, os, re, subprocess, sys, time
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
SKIP = {'test_fake.py'}          # a helper the stub tests start, not a suite (as in tools/release.py)


def summary(text):
    ran = re.findall(r'^Ran (\d+) tests?', text, re.M)
    fails = re.findall(r'^(?:FAIL|ERROR): (\w+)', text, re.M)
    if ran:
        return 'ran %s, %s' % (ran[-1], 'OK' if re.search(r'^OK\b', text, re.M) else 'FAILED %s' % ','.join(fails))
    return (text.strip().splitlines() or ['no output'])[-1][:200]


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('folder', nargs='?', default=str(REPO / 'tests' / 'installer'))
    ap.add_argument('--pattern', default='test_*.py')
    a = ap.parse_args(argv)
    suites = [t for t in sorted(Path(a.folder).glob(a.pattern)) if t.name not in SKIP]
    bad = []
    env = dict(os.environ, PYTHONIOENCODING='utf-8', PYTHONUNBUFFERED='1')
    for t in suites:
        t0 = time.time()
        r = subprocess.run([sys.executable, '-B', str(t)], cwd=str(REPO), capture_output=True, text=True,
                           encoding='utf-8', errors='replace', env=env, stdin=subprocess.DEVNULL)
        text = (r.stdout or '') + (r.stderr or '')
        print('%s: exit %d, %s (%.0f s)' % (t.stem, r.returncode, summary(text), time.time() - t0), flush=True)
        if r.returncode:
            bad.append(t.stem)
            print('\n'.join('    ' + l for l in text.strip().splitlines()[-40:]), flush=True)
    print('%d suites, %d failed%s' % (len(suites), len(bad), (': ' + ', '.join(bad)) if bad else ''))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
