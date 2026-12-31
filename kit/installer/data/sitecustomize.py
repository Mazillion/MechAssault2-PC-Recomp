# Packed as python/Lib/sitecustomize.py (installer-exe/pack_installer.py): every Python the installer starts runs it first.
# 1.2.1 Linux (Wine/Proton): Python 3.12+ copies files with the Windows API CopyFile2, which Wine 9 does not implement (the
# process aborts with "unimplemented function KERNEL32.dll.CopyFile2"). Under Wine shutil is made to copy the portable way
# instead. On Windows nothing changes (Windows' ntdll has no wine_get_version).
def _wine_copyfile():
    try:
        import ctypes, _winapi
        ctypes.WinDLL('ntdll').wine_get_version          # AttributeError on Windows
    except Exception:
        return
    try:
        del _winapi.CopyFile2                            # shutil.copy2 then uses copyfile + copystat, as before 3.12
    except AttributeError:
        pass


_wine_copyfile()
del _wine_copyfile


# 1.2.8: RecompLauncher's Play while the game isn't built (recomplauncher.json start.program's last entry): pythonw.exe without a script.
def _launcher_play():
    import os, sys
    if len(sys.orig_argv) != 1 or not os.environ.get('MA2_RECOMPLAUNCHER_DEST', '').strip(): return
    if os.path.basename(sys.executable).lower() != 'pythonw.exe': return
    start = os.path.join(os.path.dirname(os.path.dirname(sys.executable)), 'installer', 'launcher_start.py')
    if not os.path.isfile(start): return
    import subprocess
    os._exit(subprocess.call([sys.executable, '-E', '-B', '-s', start, '--play'], creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0)) & 0xFF)      # the launcher sees the game run until the window closes


_launcher_play()
del _launcher_play
