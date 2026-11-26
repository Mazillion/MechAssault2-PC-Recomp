# Gates

A gate is a check that must pass before a commit, a merge or a release. All gates run through one command,
`tools/gate.py`. The tool writes the result file; nobody writes a gate report by hand.

```
py -3.13 tools/gate.py quick                      # before every commit (target: under 10 minutes)
py -3.13 tools/gate.py task --base v2             # before a task branch is merged into v2
py -3.13 tools/gate.py quick --private <dir>      # also run the leak scan against a private tree
py -3.13 tools/gate.py quick --force              # ignore the cache and rerun everything
```

Options:

| Option | Default | Meaning |
|:--|:--|:--|
| `--base REF` | `main` on `release/*` branches, else `v2` | the commit range `base..HEAD` for the identity check and `git diff --check`; the base installer for `task` is built from the merge base of `REF` and `HEAD` |
| `--private DIR` | none | the private tree for the leak scan; without it the leak scan is skipped with a note |
| `--out DIR` | `%MA2_GATE_OUT%`, else `%SystemDrive%\MA2Gate` | cache, logs, builds and result files. Must be ASCII and outside your user profile |
| `--force` | off | rerun every gate, ignoring the cache |
| `--low` | off | run the gate commands at below-normal priority |

Needs Windows 10/11, Git, the python.org Python pinned in `tools/deps.lock.json`, and for the game C tests and
`task` Visual Studio (or Build Tools) with the C++ x64 workload. `task` also needs Capstone in
`kit/toolkit/vendor/capstone` (`py -3.13 tools/fetch_deps.py --only capstone`, checked with `--verify`).
Every child process runs without a window, so the gates can run on a PC in use. `--low` also runs the gate
commands at below-normal priority, for unattended runs; on a busy PC that can stretch a gate many times over
(the privacy scan took 457 s instead of 8 s while another build kept the CPU at 100%).

## Profiles

### quick

| Gate | What it checks | Inputs |
|:--|:--|:--|
| `privacy` | `tools/privacy_scan.py` over every file git would commit | everything |
| `identity` | every commit in `base..HEAD`: author and committer are the project identity, no co-author or generated-with trailer; and the identity git would use for the next commit here | the commit range |
| `versions` | `versions()` of `tools/build_release.py` (the version is the same in every place it is written) and the Python version pinned in `tools/deps.lock.json` | the version files |
| `py-installer` | `unittest` over `tests/installer/test_*.py` | `kit/`, `installer-exe/`, `report-helper/`, `relay/`, `tools/`, `tests/installer/`, `VERSION` |
| `py-release` | `unittest` over `tests/release/test_*.py` | `tools/release.py`, the version files, `kit/defaults/Docs/`, `.github/` |
| `py-gate` | `tests/test_gate.py` (this tool's own tests) | `tests/test_gate.py` (and the tool itself, like every gate) |
| `game-c` | `tests/game/run_tests.py`: the game-layer C unit tests | `tests/game/`, `kit/source/game/src/`, `kit/source/runtime/src/` |
| `switch-registry` | `tools/switch_registry.py check`, when the file exists | everything but `docs/` |
| `leak-scan` | `tools/leak_scan.py --private DIR`, when the file exists and `--private` is given | everything, plus the private tree's commit and status |
| `diff-check` | `git diff --check` over `base...HEAD` and over uncommitted changes (whitespace errors) | everything, plus the commit range |
| `linux` | `tools/linux_check.py`: compiles the runtime and the game layer with GCC on Linux (in WSL from Windows) and compares the failing units, the error count and the files that include Windows headers outside the allowed places with `tools/linux_baseline.json`; any rise fails. Skipped with a note when WSL (or cmake, ninja, gcc, g++, python3 in it) is not available | `kit/source/`, `tools/linux_check.py`, `tools/linux_baseline.json`, `tools/linux/` |

The `linux` gate measures the port, it does not require it to be done: the counts may only fall. When one falls the
tool says so; run `py -3.13 tools/linux_check.py --update-baseline` and commit the baseline. `MA2_LIFTED_DIR` (or
`--lifted DIR`) points it at the generated code of an installed build; it is copied to the Linux work folder
(`~/ma2-linux/check`), never into the repository, and the numbers are then compared with the `lifted` baseline.
`MA2_WSL_DISTRO` picks the WSL distribution (default `Ubuntu`). The WSL toolchain and the generated code are not
part of the gate's input hash: rerun with `--force` after changing them.

### task

`quick`, then:

| Gate | What it does |
|:--|:--|
| `build` | Builds the installer of the merge base once and caches it by commit (`<out>/cache/base-<commit>/`), in a temporary detached worktree. Then builds this tree with `tools/build_release.py`. When nothing under `editor/` changed since the merge base it passes `--skip-editor` and packs the base build's editor; otherwise it builds the editor too. The new installer is kept as `<out>/task/installer-<commit>.exe`. |
| `kit-diff` | `tools/kit_diff.py` between the base installer and the new one. The result lists every packed file that differs, was removed or was added: the summary a reviewer needs. A difference is not a failure. |

The build refuses modified kit files (see `tools/build_release.py`), so commit before running `task`.

### rc

Not implemented in this tool yet; the 1.x release pipeline (`docs/releasing.md`) owns release gates. `rc` prints
what it will run (fresh install, update from the previous release, fault injection, low memory, window flows, the
full game matrix and soak, the binary privacy scan, the kept install) and exits with code 2.

## Results

Every run writes `<out>/gate-<profile>-<commit>.json` (`-dirty` is added to the commit when there are uncommitted
changes) and a short `.md` beside it. The JSON has, per gate: the status, the wall time in seconds, the hash of
its inputs, a note or one-line summary and the last 30 lines of its output. Full logs are in `<out>/logs/`.

| Status | Meaning |
|:--|:--|
| `pass` | ran and passed |
| `fail` | ran and failed (or crashed, or timed out) |
| `cached` | passed before with the same inputs and the same `tools/gate.py`; not run again |
| `skipped` | not applicable: the tool is not present, or `--private` was not given |

Exit code 0 only when no gate failed; 1 otherwise; 2 for `rc`.

## The skip cache

Each gate declares its inputs as path globs. The tool hashes the content of the matching files (the git index
for unchanged files, the file on disk for modified and untracked ones), the gate's command, `tools/gate.py` itself
and the Python version. A gate whose hash equals the one of its last pass, and whose kept outputs still exist, is
reported as `cached`. A failed gate is always run again. The cache is `<out>/cache/gate-cache.json`.

## Adding a gate

Add one entry to `GATES` in `tools/gate.py`:

```python
{'name': 'my-check', 'profiles': ['quick'], 'cmd': ['{py}', 'tools/my_check.py'], 'inputs': ['tools/my_check.py', 'kit/**']},
```

- `name`: short id; also the cache key and the log file name.
- `profiles`: `quick` (also runs in `task`) or `task`.
- `cmd`: run in the repository root, hidden. `{py}` is the running Python, `{out}` the out folder, `{private}` the
  `--private` folder (the gate is skipped without it), `{base}` the base ref. Exit code 0 is a pass.
- `inputs`: path globs relative to the repository root. `**` is any depth, `*` stays inside one folder, `!glob`
  excludes. List everything the result depends on; too narrow a list lets a stale pass through.
- Optional: `requires` (files that must exist, else the gate is skipped as not present), `probe` (a command run
  before the gate when it is not cached; a non-zero exit skips the gate with its last output line), `timeout` in seconds
  (default 1800), or `fn` instead of `cmd` for a check written in the tool itself.
