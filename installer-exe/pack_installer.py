"""Make the single-file installer: dist/MechAssault 2 Expanded Installer.exe.

  stub.exe (build_stub.cmd)  +  payload  +  trailer

The payload is the kit (../kit: installer, toolkit, source, patches, assets, defaults, enhancer, editor, report;
never FFmpeg, which the installer downloads on the player's PC)
and a Python 3.13 runtime (a python.org Windows install with Tcl/Tk, without site-packages, tests or
tools) under python/. Files are compressed with LZMA (method 2), which the stub decodes with its own decoder
(lzma_dec.h), so the same exe unpacks on Windows, Wine and Proton (Linux, Steam Deck). Up to 1.2.0 the kit was packed with
LZMS (method 1, the Windows Compression API), which Wine does not implement: the installer then stopped at once under
Wine. MA2_PACK_CODEC=lzms still packs that way (the stub reads both). Format: see stub.cpp. Normally run by
tools/build_release.py.

  py -3.13 installer-exe/pack_installer.py     (or set MA2_PYTHON_HOME to the Python 3.13 folder to bundle)
"""
import concurrent.futures, ctypes, fnmatch, hashlib, json, lzma, os, struct, sys, time
from pathlib import Path

HERE = Path(__file__).resolve().parent
KIT = HERE.parent / 'kit'
PYTHON = Path(os.environ.get('MA2_PYTHON_HOME') or sys.base_prefix)   # the Python 3.13 that gets bundled
def _installer_name():
    """The installer's file name: kit/installer/selfupdate.py ASSET, the one place it is set."""
    import importlib.util
    spec = importlib.util.spec_from_file_location('ma2_selfupdate_name', KIT / 'installer' / 'selfupdate.py')
    mod = importlib.util.module_from_spec(spec); spec.loader.exec_module(mod)
    return mod.ASSET

OUT = Path(os.environ['MA2_PACK_OUT']) if os.environ.get('MA2_PACK_OUT') else HERE.parent / 'dist' / _installer_name()   # MA2_PACK_OUT: write elsewhere
KIT_DIRS = ['installer', 'toolkit', 'source', 'patches', 'assets', 'defaults', 'enhancer', 'editor', 'report']   # report: MA2 Report.exe (1.1.6)
PY_FILES = ['python.exe', 'pythonw.exe', 'python3.dll', 'python313.dll', 'vcruntime140.dll', 'vcruntime140_1.dll', 'LICENSE.txt']
PY_DIRS = ['DLLs', 'Lib', 'tcl']
# Never packed: FFmpeg is downloaded on the player's PC by the installer (kit/installer/ffmpeg_fetch.py), even when a
# developer fetched a copy into the kit to build locally.
KIT_SKIP = ('source/game/vendor/ffmpeg-',)
PY_SKIP = {('Lib', 'site-packages'), ('Lib', 'test'), ('Lib', 'idlelib'), ('Lib', 'turtledemo'),
           ('tcl', 'tk8.6', 'demos'), ('tcl', 'nmake')}         # nmake: for building Tcl extensions; its nmakehlp.exe is a program nobody signed
# Python's own test modules and Tcl's test package: nothing outside Lib/test loads them (tests/installer/test_kit_contents.py). unittest and
# doctest stay: PyTorch and NumPy import them, and the enhancer's environment runs on this Python when the PC has none.
PY_SKIP_FILES = ('DLLs/_test*.pyd', 'DLLs/_ctypes_test.pyd', 'tcl/tcl8/*/tcltest-*.tm')

def files():
    out = []
    for d in KIT_DIRS:
        for p in sorted((KIT / d).rglob('*')):
            rel = p.relative_to(KIT).as_posix()
            if p.is_file() and '__pycache__' not in p.parts and p.suffix != '.pyc' and not rel.startswith(KIT_SKIP):
                out.append((rel, p))
    for n in PY_FILES:
        out.append(('python/' + n, PYTHON / n))
    for d in PY_DIRS:
        for p in sorted((PYTHON / d).rglob('*')):
            rel = p.relative_to(PYTHON).parts
            if not p.is_file() or '__pycache__' in rel or p.suffix == '.pyc': continue
            if any(rel[:len(skip)] == skip for skip in PY_SKIP): continue
            if any(fnmatch.fnmatch('/'.join(rel), pat) for pat in PY_SKIP_FILES): continue
            out.append(('python/' + '/'.join(rel), p))
    # 1.2.1: run by every Python the kit starts; under Wine/Proton it keeps shutil off CopyFile2 (not in Wine 9). Nothing on Windows.
    out.append(('python/Lib/sitecustomize.py', KIT / 'installer' / 'data' / 'sitecustomize.py'))
    return out

cabinet = ctypes.WinDLL('cabinet')
cabinet.CreateCompressor.argtypes = [ctypes.c_ulong, ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p)]
cabinet.Compress.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t,
                             ctypes.POINTER(ctypes.c_size_t)]
cabinet.CloseCompressor.argtypes = [ctypes.c_void_p]

def lzms(data):
    if len(data) < 64: return 0, data
    handle = ctypes.c_void_p()
    if not cabinet.CreateCompressor(5, None, ctypes.byref(handle)): raise OSError('CreateCompressor')
    try:
        out = ctypes.create_string_buffer(len(data) + len(data) // 8 + 65536)
        size = ctypes.c_size_t()
        if not cabinet.Compress(handle, data, len(data), out, len(out), ctypes.byref(size)): raise OSError('Compress')
        packed = out.raw[:size.value]
    finally:
        cabinet.CloseCompressor(handle)
    return (1, packed) if len(packed) < len(data) else (0, data)

CODEC = os.environ.get('MA2_PACK_CODEC', 'lzma').strip().lower()    # lzma (1.2.1: Windows, Wine and Proton) or lzms (1.2.0 and earlier)

def lzma_pack(data):
    """Method 2: an "LZMA alone" stream (header + data); the stub decodes it into a buffer of the recorded size."""
    if len(data) < 64: return 0, data
    packed = lzma.compress(data, format=lzma.FORMAT_ALONE, preset=9 | lzma.PRESET_EXTREME)
    return (2, packed) if len(packed) < len(data) else (0, data)

def payload(exe):
    """(kit id, {path: bytes}) of a finished installer: what its stub unpacks. LZMA kits only."""
    data = Path(exe).read_bytes(); end = len(data) - 40
    if data[-8:] != b'MA2KEND1': raise ValueError('%s: no kit at its end' % Path(exe).name)     # (a signed installer: read it before signing)
    offset, size = struct.unpack_from('<QQ', data, end); ident = data[end + 16:end + 32].decode('ascii')
    if data[offset:offset + 8] != b'MA2KIT01' or offset + size != end: raise ValueError('%s: damaged kit' % Path(exe).name)
    at, rows, out = offset + 12, [], {}
    for _ in range(struct.unpack_from('<I', data, offset + 8)[0]):
        n = struct.unpack_from('<H', data, at)[0]; name = data[at + 2:at + 2 + n].decode('utf-8'); at += 2 + n
        rows.append((name,) + struct.unpack_from('<QQB', data, at)); at += 17
    for name, size, packed, method in rows:
        blob = data[at:at + packed]; at += packed
        if method not in (0, 2): raise ValueError('%s: %s is not packed with LZMA' % (Path(exe).name, name))
        out[name] = blob if method == 0 else lzma.decompress(blob, format=lzma.FORMAT_ALONE)
        if len(out[name]) != size: raise ValueError('%s: %s is damaged' % (Path(exe).name, name))
    return ident, out


def plain_kit(exe):
    """{path: bytes} of Setup/ in RecompLauncher's zip: the kit of `exe`, file by file, and kit.json (its id, and size and SHA-256 of
    every file; kit/installer/launcher_start.py and install.py kit_record read it)."""
    ident, kit = payload(exe)
    kit['kit.json'] = json.dumps({'kit_id': ident, 'files': {n: [len(b), hashlib.sha256(b).hexdigest()] for n, b in sorted(kit.items())}}, indent=0).encode('utf-8')
    return kit


def main():
    if not (PYTHON / 'python313.dll').is_file() or not (PYTHON / 'tcl').is_dir():
        raise SystemExit('%s is not a python.org Python 3.13 Windows install with Tcl/Tk: run with py -3.13 or '
                         'set MA2_PYTHON_HOME.' % PYTHON)
    stub = (HERE / 'stub.exe').read_bytes()
    entries = files()
    t0 = time.time()
    with concurrent.futures.ThreadPoolExecutor(os.cpu_count()) as pool:
        if CODEC not in ('lzms', 'lzma'): raise SystemExit('MA2_PACK_CODEC must be lzms or lzma')
        pack = lzma_pack if CODEC == 'lzma' else lzms
        packed = list(pool.map(lambda e: pack(e[1].read_bytes()), entries))
    index = bytearray(b'MA2KIT01' + struct.pack('<I', len(entries)))
    total = 0
    for (rel, path), (method, blob) in zip(entries, packed):
        name = rel.encode('utf-8'); size = path.stat().st_size; total += size
        index += struct.pack('<H', len(name)) + name + struct.pack('<QQB', size, len(blob), method)
    payload_hash = hashlib.sha256(index)
    for _, blob in packed: payload_hash.update(blob)
    ident = payload_hash.hexdigest()[:16].encode('ascii')
    OUT.parent.mkdir(parents=True, exist_ok=True)
    tmp = OUT.with_suffix('.tmp')
    with open(tmp, 'wb') as f:
        f.write(stub)
        offset = f.tell()
        f.write(index)
        for _, blob in packed: f.write(blob)
        size = f.tell() - offset
        f.write(struct.pack('<QQ', offset, size) + ident + b'MA2KEND1')
    tmp.replace(OUT)
    print('%s: %d files, %.1f MB unpacked -> %.1f MB (%s, %.0fs), kit id %s' % (
        OUT.name, len(entries), total / 2**20, OUT.stat().st_size / 2**20, CODEC.upper(), time.time() - t0, ident.decode()))

if __name__ == '__main__':
    main()
