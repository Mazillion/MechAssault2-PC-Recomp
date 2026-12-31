"""The start of the installer from RecompLauncher's zip (1.2.8, as in 2.0). That zip holds the kit as plain files under Setup/ and no installer program:
nothing is unpacked to %TEMP%. This file does before install.py and gui.py what installer-exe/stub.cpp does for the installer program:

  a clean environment for this Python and everything it starts, a temporary folder that exists, one installer at a time, and a whole kit:
  the launcher unpacks a new release over the old one, so every file is compared with kit.json (size and SHA-256) before anything is built.
  A folder that is half unpacked or mixed stops the setup. After a successful one the files of older kits go (tidy), nothing else.

  python.exe -E -B -s installer/launcher_start.py --recomplauncher ...   the setup step (recomplauncher.json prepare); install.py's switches
  pythonw.exe                                       the window, for Play while the game isn't built. start.program can carry no arguments (they
                                                    would go to the game too), so data/sitecustomize.py sees MA2_RECOMPLAUNCHER_DEST and starts
                                                    pythonw.exe -E -B -s installer/launcher_start.py --play.

Setup/kit.json (installer-exe/pack_installer.py plain_kit): {"kit_id": the id of the installer program made with it, "files": {path: [size,
SHA-256]}}. install.py builds from the files it names and from no others.
Standard library only; nothing of the kit is imported before the environment is clean."""
import hashlib, json, os, re, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
KIT = HERE.parent
LIST, KITS = 'kit.json', 'kits'
MUTEX = 'Local\\MechAssault2RecompInstaller'                 # the stub's
CLEAN = ('PYTHONHOME', 'PYTHONPATH', 'PYTHONSTARTUP', 'PYTHONEXECUTABLE', 'VIRTUAL_ENV', 'TCL_LIBRARY', 'TK_LIBRARY', 'TCLLIBPATH')
OLD_PROGRAM = 'MechAssault 2 Expanded Installer.exe'
# SHA-256 of that file in every zip that RecompLauncher has had from us: 1.2.0 (as replaced on 24 November) to 1.2.7. No later zip holds it.
PUBLISHED = ('c5267209cca7f88e5d07211ab3906edb45338227e8699b477169dcca2e595223', 'ccdc1565eb212f203250aef1049133d059177616465d25d9c72fe2e555a72d2e',
             'a9bbd31d3a28b87592d0e7aae478e2f34f74e825cbb3446f9a44e3d12deb0c75', '62504083013316e74f4e646e158c22fd8010af9b41482f2cdcf3f0ef4734c986',
             'f53ee60a67f41786cf152145eccfb649adcd906391e9d0806bcf7ea9dd44e86a', 'ea64a16e7937e0358f8dac1b9f85792048c84febc23276acfa54a8c19791aa0a',
             '7b774eaddc36d185d930db5737163ea0ec32f5fd7ccb8956b5d511d67e0f1c84', 'ffaa93f3b936bdb9cddde17012db3e9c636a301f453b2e858a0257ba93afc298')
RUNNING = 'The MechAssault 2 Expanded Installer is already running.'
_mutex = None


def clean_environment(env=os.environ):
    for v in CLEAN + ('MA2_INSTALLER_EXE', 'MA2_HANDOFF_WAIT', 'MA2_UNINSTALL_PAGE'): env.pop(v, None)
    env['PYTHONNOUSERSITE'] = env['PYTHONDONTWRITEBYTECODE'] = '1'
    sys.dont_write_bytecode = True


def usable_temp(env=os.environ):
    """TEMP exists: made again when it was deleted, else %LOCALAPPDATA%\\Temp (the compiler stops at its first file without one)."""
    for d in (env.get('TMP') or env.get('TEMP'), env.get('LOCALAPPDATA') and os.path.join(env['LOCALAPPDATA'], 'Temp')):
        if not d: continue
        try: os.makedirs(d, exist_ok=True)
        except OSError: continue
        if os.path.isdir(d): env['TEMP'] = env['TMP'] = d; return d
    return None


def only_one():
    """False when another installer runs (the program or this one)."""
    global _mutex
    import ctypes
    k = ctypes.WinDLL('kernel32', use_last_error=True)
    k.CreateMutexW.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_wchar_p]; k.CreateMutexW.restype = ctypes.c_void_p
    k.CloseHandle.argtypes = [ctypes.c_void_p]
    h = k.CreateMutexW(None, 1, MUTEX)
    if ctypes.get_last_error() == 183:                          # ERROR_ALREADY_EXISTS
        if h: k.CloseHandle(h)
        return False
    _mutex = h                                                  # held until this process ends
    return True


def read_list(path):
    """(kit id, {path: [size, SHA-256]}) of a kit.json, or (None, {}) when it is missing, cut off or none."""
    try: k = json.loads(Path(path).read_text(encoding='utf-8')); ident, files = k['kit_id'], k['files']
    except (OSError, ValueError, KeyError, TypeError): return None, {}
    if not (isinstance(ident, str) and re.fullmatch('[0-9a-f]{16}', ident) and isinstance(files, dict) and files): return None, {}
    for n, v in files.items():
        if re.search(r'[\\\\:]|^/|(^|/)\.\.?(/|$)', n) or not (isinstance(v, list) and len(v) == 2 and type(v[0]) is int and isinstance(v[1], str)): return None, {}
    return ident, files


def same(path, size, sha):
    """Is `path` exactly that file?"""
    try:
        if os.path.getsize(path) != size: return False
        with open(path, 'rb') as f: return hashlib.file_digest(f, 'sha256').hexdigest() == sha
    except OSError: return False


def wrong(kit=KIT):
    """The files of kit.json that are missing or not as it says, in its order: an antivirus took them, the unpacking was cut off, or an
    older release's files are still in their place. [LIST] when kit.json itself is no list of this kit."""
    ident, files = read_list(kit / LIST)
    if not ident or 'installer/install.py' not in files: return [LIST]
    from concurrent.futures import ThreadPoolExecutor
    with ThreadPoolExecutor(4) as pool: good = list(pool.map(lambda n: same(kit / n, *files[n]), files))
    return [n for n, ok in zip(files, good) if not ok]


def remember(kit=KIT):
    """Setup/kits/<kit id>.json: the list of a kit that was here whole. The next release's kit.json replaces this one's; without the record
    nobody could tell a leftover of ours from a file of the player."""
    ident, _ = read_list(kit / LIST); to = kit / KITS / (ident + '.json')
    try:
        data = (kit / LIST).read_bytes()
        if to.is_file() and to.read_bytes() == data: return
        to.parent.mkdir(exist_ok=True); tmp = to.with_suffix('.tmp'); tmp.write_bytes(data); tmp.replace(to)
    except OSError: pass                                        # (then its files stay when a later release leaves them out)


def _linked(kit, path):
    """Is `path` or a folder on the way from `kit` to it a link? Those are followed nowhere."""
    while path != kit:
        if path.is_symlink() or path.is_junction(): return True
        path = path.parent
    return False


def _remove(path):
    try: path.unlink(); return True
    except FileNotFoundError: return True
    except OSError: pass
    try: os.chmod(path, 0o666); path.unlink(); return True      # read-only
    except OSError: return False


def tidy(kit=KIT):
    """After a successful setup: remove the files of older kits that this one does not have. Only files that a record in Setup/kits names,
    and only as that kit had them: a changed one and every file that no kit of ours brought stay. Returns (removed, [those that could not
    be removed]); their record stays too, and the next setup tries again."""
    ident, files = read_list(kit / LIST); removed, stuck = 0, []
    if not ident: return 0, []
    now = {n.lower() for n in files}
    for record in sorted((kit / KITS).glob('*.json')):
        old, had = read_list(record); left = False
        if not old or old == ident: continue
        for n, (size, sha) in had.items():
            p = kit / n
            if n.lower() in now or _linked(kit, p) or not same(p, size, sha): continue
            if not _remove(p): stuck.append(n); left = True; continue
            removed += 1
            for folder in p.parents:
                if folder == kit: break
                try: folder.rmdir()                             # only when empty
                except OSError: break
        if not left: _remove(record)
    return removed, stuck


def old_program(kit=KIT):
    """Up to 1.2.7 the zip held the installer program; an update leaves it beside Setup/, where nothing uses it any more. After a successful
    setup it goes, but only when it is, byte for byte, one of the PUBLISHED: any other file of that name stays, unmentioned (it does no harm).
    '' or why a published one is still there."""
    old = kit.parent / OLD_PROGRAM
    try:
        if not (kit.parent / 'recomplauncher.json').is_file() or not old.is_file() or old.is_symlink(): return ''
        with open(old, 'rb') as f: ours = hashlib.file_digest(f, 'sha256').hexdigest() in PUBLISHED
    except OSError: return ''
    return '' if not ours or _remove(old) else 'Windows would not remove it'


def clean_up():
    """What a finished setup leaves behind it. A line only for what could not be removed. Never raises."""
    try:
        _, stuck = tidy()
        if stuck: print('  (%d file(s) of an older version could not be removed from Setup, for example %s; they are not used)' % (len(stuck), stuck[0]), flush=True)
        why = old_program()
        if why: print('  (the older MechAssault 2 Expanded Installer.exe could not be removed: %s; it is not used)' % why, flush=True)
    except Exception as e: print('  (older files were not removed: %s)' % e, flush=True)


def prepare_run():
    """'' when the installer may start, else the reason in one line. Nothing is removed here: a setup that stops leaves the folder as it was."""
    clean_environment()
    if not usable_temp(): return "Windows' temporary folder can't be used. Check the TEMP setting, then try again."
    if not only_one(): return RUNNING
    bad = wrong()
    if bad:
        return ('%d file(s) of the installer are missing, cut off or from another version (%s). Nothing was built. The zip was not unpacked '
                'completely: unpack it again over this folder and replace every file (in RecompLauncher: install this game again). If it happens '
                'again, an antivirus may have removed them. Keep your antivirus on, and don\'t add an exception; send a report.' % (len(bad), ', '.join(bad[:5])))
    remember()
    return ''


def main(argv):
    if argv == ['--play']: return window()
    print("progress 0 Checking the installer's files", flush=True)
    why = prepare_run()
    if why: print(why, flush=True); return 1                    # the launcher shows the last lines printed
    sys.path.insert(0, str(HERE)); sys.argv = [str(HERE / 'install.py')] + argv
    import runpy
    try: runpy.run_path(str(HERE / 'install.py'), run_name='__main__')
    except SystemExit as e:
        if e.code not in (None, 0): raise
    clean_up()
    return 0


def window():
    """--play. No clean_up here: the window ends at any page, a finished setup or not, and leftovers are never used. The launcher's next
    setup step (main) removes them."""
    why = prepare_run()
    if why:
        import ctypes
        ctypes.WinDLL('user32').MessageBoxW(None, why, 'MechAssault 2 Expanded Installer', 0x10); return 3
    sys.path.insert(0, str(HERE)); sys.argv = [str(HERE / 'gui.py')]
    import runpy
    runpy.run_path(str(HERE / 'gui.py'), run_name='__main__')
    return 0


if __name__ == '__main__': sys.exit(main(sys.argv[1:]))
