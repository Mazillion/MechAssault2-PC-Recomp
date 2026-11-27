r"""1.2.2: the shader seed (pc_assets\shader-seed.pack), made at install time from the player's own disc.

The game builds a GPU shader the first time it draws with a new guest program (nv2a_gpu_d3d11.c: vertex programs that the
game composes at draw time, register-combiner pixel programs); on a weak PC that is 100-1000 ms per shader and shows as a
hitch, worst at the first explosions. The seed holds those shaders already built, keyed exactly like the shader cache
(nv2a_shader_cache.c: FNV-1a of the HLSL source, entry point and profile; source length; stage), so the game takes them
instead of building them.

Nothing of the game is in this file or the installer: the shaders are found by the game's own code, playing on the
player's own disc. The step:
  1. harvest: the installed game is started hidden (no window, no sound, CREATE_NO_WINDOW), with its own save, settings,
     shader-cache and LOCALAPPDATA folders in the work folder, once per stock multiplayer map
     ("--seed-harvest <n> --harvest-seconds <s> --mode <m> --bots <r>v<b> --quick-test"; ma2_scenario.c walks the
     menus into a local bot match, the bots fight, RECOMP_SEED_HARVEST_TOUR moves the camera to the fights, and the game
     closes itself after <s> seconds). RECOMP_SHADER_HARVEST makes it write the source of every shader it asks for;
  2. every source's key is checked against its file name (the same key the runtime will look up);
  3. the sources are compiled in parallel with the same compiler call the game makes (d3dcompiler_47, D3DCompile,
     OPTIMIZATION_LEVEL3; under Wine the same source rewrite as the runtime's wine_hlsl_fixup);
  4. shader-seed.pack ("NV2ASED1") and shader-levels.txt (each level's shaders, for "Pre-create shaders") are written
     through .tmp files, with shader-seed.json (what it was made from).
Fail-safe: any error, a cancel or a time-out leaves the game as it was without a seed (or with the shaders made so far);
make_seed never raises. RECOMP_SHADER_SEED=0 makes the game ignore the seed.
"""
import ctypes, hashlib, json, os, re, struct, subprocess, sys, threading, time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

SEED = 'shader-seed.pack'
LEVELS = 'shader-levels.txt'
INFO = 'shader-seed.json'
SEED_SCHEMA = 1
# The runtime files whose code makes the HLSL text (and so the keys): a change to any of them makes a kept seed stale.
TRANSLATOR_FILES = ('nv2a_gpu.hlsl', 'nv2a_gpu_vsh.c', 'nv2a_gpu_vsh.h', 'nv2a_gpu_d3d11.c', 'nv2a_shader_cache.c', 'nv2a_combiner.c')
FNV_OFFSET, FNV_PRIME = 14695981039346656037, 1099511628211
NAME = re.compile(r'^v2-([0-9A-F]{16})-(\d+)-o3\.(vsc|psc)$')
SRC_MAGIC = b'NV2ASRC1 '
D3DCOMPILE_OPTIMIZATION_LEVEL3 = 1 << 15
CREATE_NO_WINDOW = 0x08000000
BELOW_NORMAL_PRIORITY_CLASS = 0x00004000
DEFAULTS = {'mode': 'TeamDestruction', 'bots': '4v4', 'seconds': 40, 'mission_seconds': 40, 'tour': 2.5, 'boot_timeout': 150,
            'match_timeout': 240, 'budget_minutes': 45, 'max_maps': 40, 'max_missions': 60}


def fnv1a(data, h=FNV_OFFSET):
    for b in data:
        h = ((h ^ b) * FNV_PRIME) & 0xFFFFFFFFFFFFFFFF
    return h


def key_of(source, entry, profile):
    """(hash, length, kind) as nv2a_shader_cache.c shader_path names it: FNV-1a over the source, the entry, the profile."""
    h = fnv1a(profile.encode('ascii'), fnv1a(entry.encode('ascii'), fnv1a(source)))
    return h, len(source), 1 if profile.startswith('p') else 0


def cache_name(key):
    h, length, kind = key
    return 'v2-%016X-%d-o3.%s' % (h, length, 'psc' if kind else 'vsc')


def parse_name(name):
    m = NAME.match(name)
    return (int(m.group(1), 16), int(m.group(2)), 1 if m.group(3) == 'psc' else 0) if m else None


def read_source(path):
    """A harvested source file (<cache name>.src): (key, entry, profile, source), or None when it is not one or its key does
    not match its name (then the runtime would never look it up)."""
    path = Path(path)
    if not path.name.endswith('.src'): return None
    key = parse_name(path.name[:-4])
    if not key: return None
    data = path.read_bytes()
    nl = data.find(b'\n')
    if not data.startswith(SRC_MAGIC) or nl < 0: return None
    head = data[len(SRC_MAGIC):nl].decode('ascii', 'replace').split()
    if len(head) != 2: return None
    entry, profile = head
    if not re.match(r'^[A-Za-z_][A-Za-z0-9_]{0,30}$', entry) or profile not in ('vs_5_0', 'ps_5_0'): return None
    source = data[nl + 1:]
    return (key, entry, profile, source) if key_of(source, entry, profile) == key else None


# -- the compiler: the same call the game makes (nv2a_shader_compile_blocking)
WINE_FROM, WINE_TO = b'isinf(distance)', b'((asuint(distance)&0x7FFFFFFFu)==0x7F800000u)'


def under_wine():
    try:
        nt = ctypes.WinDLL('ntdll')
        return hasattr(nt, 'wine_get_version')
    except Exception:
        return False


def wine_fixup(source):
    """nv2a_shader_cache.c wine_hlsl_fixup: Wine's builtin compiler cannot take isinf(); the key stays the original source."""
    return source.replace(WINE_FROM, WINE_TO)


class Blob(ctypes.Structure):
    pass


class Compiler:
    """D3DCompile from d3dcompiler_47.dll: the copy in the game folder when there is one (as the game loads it), else the
    system's (Windows 10/11 ship it; Wine/Proton have their own)."""
    def __init__(self, game_dir=None):
        self.dll = None
        tried = []
        for cand in ([str(Path(game_dir) / 'd3dcompiler_47.dll')] if game_dir else []) + ['d3dcompiler_47.dll']:
            if cand != 'd3dcompiler_47.dll' and not os.path.isfile(cand): continue
            try:
                self.dll = ctypes.WinDLL(cand); self.where = cand; break
            except OSError as e:
                tried.append('%s: %s' % (cand, e))
        if not self.dll: raise OSError('d3dcompiler_47.dll could not be loaded (%s)' % '; '.join(tried))
        f = self.dll.D3DCompile
        f.restype = ctypes.c_long
        f.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_char_p,
                      ctypes.c_char_p, ctypes.c_uint, ctypes.c_uint, ctypes.POINTER(ctypes.c_void_p), ctypes.POINTER(ctypes.c_void_p)]
        self.compile_fn = f
        self.wine = under_wine()

    @staticmethod
    def _blob_bytes(ptr):
        vt = ctypes.cast(ctypes.c_void_p.from_address(ptr).value, ctypes.POINTER(ctypes.c_void_p))
        get_ptr = ctypes.WINFUNCTYPE(ctypes.c_void_p, ctypes.c_void_p)(vt[3])
        get_size = ctypes.WINFUNCTYPE(ctypes.c_size_t, ctypes.c_void_p)(vt[4])
        release = ctypes.WINFUNCTYPE(ctypes.c_ulong, ctypes.c_void_p)(vt[2])
        try:
            return ctypes.string_at(get_ptr(ptr), get_size(ptr))
        finally:
            release(ptr)

    def compile(self, source, entry, profile):
        """DXBC bytes, or None (with the compiler's message) when it does not compile."""
        text = wine_fixup(source) if self.wine else source
        code, errors = ctypes.c_void_p(), ctypes.c_void_p()
        buf = ctypes.create_string_buffer(text, len(text))
        hr = self.compile_fn(buf, len(text), b'nv2a_guest.hlsl', None, None, entry.encode('ascii'), profile.encode('ascii'),
                             D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, ctypes.byref(code), ctypes.byref(errors))
        msg = self._blob_bytes(errors.value).decode('ascii', 'replace') if errors.value else ''
        out = self._blob_bytes(code.value) if code.value else None
        if hr < 0 or not out: return None, msg or ('error %08X' % (hr & 0xFFFFFFFF))
        return out, msg


def valid_dxbc(data):
    return len(data) >= 32 and data[:4] == b'DXBC'


# -- the pack (nv2a_shader_cache.c open_seed)
def write_pack(path, entries):
    """entries: {key: dxbc}. Sorted by (hash, length, kind) for the runtime's binary search; written through a .tmp."""
    keys = sorted(entries)
    offset = 16 + 24 * len(keys)
    index, blobs = [], []
    for k in keys:
        data = entries[k]
        index.append(struct.pack('<QIIII', k[0], k[1], k[2], offset, len(data)))
        blobs.append(data); offset += len(data)
    path = Path(path); tmp = path.with_name(path.name + '.tmp')
    with open(tmp, 'wb') as f:
        f.write(b'NV2ASED1' + struct.pack('<II', len(keys), 0))
        f.write(b''.join(index)); f.write(b''.join(blobs))
    tmp.replace(path)
    return offset


def read_pack(path):
    """{key: dxbc} of a seed pack (empty when it is not one)."""
    d = Path(path).read_bytes()
    if len(d) < 16 or d[:8] != b'NV2ASED1': return {}
    n = struct.unpack_from('<I', d, 8)[0]
    if 16 + 24 * n > len(d): return {}
    out = {}
    for i in range(n):
        h, length, kind, off, size = struct.unpack_from('<QIIII', d, 16 + 24 * i)
        if off + size <= len(d): out[(h, length, kind)] = d[off:off + size]
    return out


def level_lines(levels_dir, keys):
    """pc_assets\\shader-levels.txt ("LEVEL HASH LENGTH KIND") from the harvest cache's levels\\<level>.txt, only keys in the seed."""
    out = []
    for f in sorted(Path(levels_dir).glob('*.txt')) if Path(levels_dir).is_dir() else []:
        if not re.match(r'^[0-9A-F]{8}$', f.stem): continue
        seen = set()
        for line in f.read_text(encoding='ascii', errors='replace').splitlines():
            p = line.split()
            if len(p) != 3: continue
            try: k = (int(p[0], 16), int(p[1]), 1 if p[2] != '0' else 0)
            except ValueError: continue
            if k in keys and k not in seen:
                seen.add(k); out.append('%s %016X %d %d' % (f.stem, k[0], k[1], k[2]))
    return out


def fingerprint(kernel_dir):
    """SHA-256 over the runtime files that make the HLSL (TRANSLATOR_FILES), or None when they are not there."""
    h = hashlib.sha256()
    for n in TRANSLATOR_FILES:
        p = Path(kernel_dir) / n
        if not p.is_file(): return None
        h.update(n.encode() + b'\0' + p.read_bytes() + b'\0')
    return h.hexdigest()


# -- the harvest
HARVEST_OF = re.compile(r'\[SEED-HARVEST\] (map|mission) (\d+) of (\d+)')


def visible_windows(pid):
    """Visible top-level windows of process `pid` (Windows; [] elsewhere or on any error)."""
    if os.name != 'nt' or not pid: return []
    try:
        user32 = ctypes.windll.user32
        found = []
        proto = ctypes.WINFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_void_p)

        def cb(hwnd, lparam):
            owner = ctypes.c_ulong()
            user32.GetWindowThreadProcessId(ctypes.c_void_p(hwnd), ctypes.byref(owner))
            if owner.value == pid and user32.IsWindowVisible(ctypes.c_void_p(hwnd)):
                name = ctypes.create_unicode_buffer(128)
                user32.GetClassNameW(ctypes.c_void_p(hwnd), name, 128)
                found.append(name.value)
            return 1
        user32.EnumWindows(proto(cb), None)
        return found
    except Exception:
        return []


class Harvest:
    """Hidden harvest launches of the installed game: every stock multiplayer map, then every campaign mission, one launch each
    (the game itself says how many there are). launch(cmd, env, cwd, log_file) -> Popen-like (tests pass their own);
    windows(pid) -> visible window class names (the default asks Windows)."""
    def __init__(self, exe, work, log=print, status=lambda text: None, cancelled=lambda: False, opts=None, launch=None,
                 clock=time.monotonic, sleep=time.sleep, windows=None):
        self.exe, self.work = Path(exe), Path(work)
        self.log, self.status, self.cancelled = log, status, cancelled
        self.opts = dict(DEFAULTS); self.opts.update(opts or {})
        self.launch = launch or self._popen
        self.windows = windows or visible_windows
        self.clock, self.sleep = clock, sleep
        self.src, self.cache = self.work / 'src', self.work / 'cache'
        self.runs = []
        self.shown = False           # a harvest launch showed a window: no more launches

    @staticmethod
    def _popen(cmd, env, cwd, log_file):
        si = None
        if os.name == 'nt':
            si = subprocess.STARTUPINFO()
            si.dwFlags |= subprocess.STARTF_USESHOWWINDOW
            si.wShowWindow = 0      # SW_HIDE: the first ShowWindow call the game makes is a hide as well
        return subprocess.Popen(cmd, cwd=cwd, env=env, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=log_file,
                                creationflags=CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS, startupinfo=si)

    def env(self):
        w = self.work
        for d in ('saves', 'scenarios', 'localappdata', 'crash', 'src', 'cache'): (w / d).mkdir(parents=True, exist_ok=True)
        ini = w / 'pc_settings.ini'
        ini.write_text('[Display]\nWindowWidth=640\nWindowHeight=480\nFullscreen=0\nVSync=0\nFrameLimit=60\nShowFPS=0\n'
                       'PreloadShaders=0\nTextureQuality=0\nFMVQuality=0\n', encoding='ascii')
        env = {k: v for k, v in os.environ.items() if not k.upper().startswith('RECOMP_')}
        env.update(RECOMP_FB_HIDDEN='1', RECOMP_AUDIO_SILENT='1', RECOMP_EXIT_ON_CLOSE='1', RECOMP_QUICK_TEST='1',
                   RECOMP_WINDOW_WIDTH='640', RECOMP_WINDOW_HEIGHT='480', RECOMP_PC_SETTINGS_INI=str(ini),
                   RECOMP_SAVE_DIR=str(w / 'saves'), RECOMP_SCENARIO_DIR=str(w / 'scenarios'), RECOMP_CRASH_DIR=str(w / 'crash'),
                   RECOMP_SHADER_SEED='0', RECOMP_SHADER_CACHE_DIR=str(self.cache), RECOMP_SHADER_HARVEST=str(self.src),
                   RECOMP_SEED_HARVEST_TOUR=str(self.opts['tour']), RECOMP_SHADER_PRELOAD='0', RECOMP_BOT_JET_SHOW='1',
                   LOCALAPPDATA=str(w / 'localappdata'))
        return env

    def one(self, kind, index):
        """One launch: kind 'map' (a local bot match) or 'mission' (the campaign). Returns {'kind', 'index', 'count' (how many
        the game lists, or None), 'match' (got in), 'end' (why it stopped), 'name', 'seconds', 'windows'}."""
        o = self.opts
        if kind == 'map':
            cmd = [str(self.exe), '--seed-harvest', str(index), '--harvest-seconds', str(o['seconds']), '--mode', o['mode'],
                   '--bots', o['bots'], '--quick-test']
        else:
            cmd = [str(self.exe), '--seed-harvest-mission', str(index), '--harvest-seconds', str(o['mission_seconds']),
                   '--quick-test']
        logp = self.work / ('run-%s-%02d.log' % (kind, index))
        t0 = self.clock()
        res = {'kind': kind, 'index': index, 'count': None, 'match': False, 'end': '', 'name': '', 'windows': []}
        seconds = o['seconds'] if kind == 'map' else o['mission_seconds']
        with open(logp, 'wb') as lf:
            proc = self.launch(cmd, self.env(), str(self.exe.parent), lf)
            pid = getattr(proc, 'pid', 0)
            pos, armed, in_match, deadline, read_at = 0, False, None, t0 + o['boot_timeout'], -1.0
            try:
                while True:
                    code = proc.poll()
                    shown = self.windows(pid) if code is None else []
                    if shown:                     # never a window: stop this launch and every later one
                        res['windows'] = shown; res['end'] = 'a window was shown (%s)' % ', '.join(shown[:3]); self.shown = True
                        break
                    now = self.clock()
                    if code is not None or now - read_at >= 0.5:
                        read_at = now
                        text = logp.read_bytes()[pos:].decode('utf-8', 'replace') if logp.is_file() else ''
                        last = text.rfind('\n')
                        if last >= 0:
                            for line in text[:last].splitlines():
                                if '[SEED-HARVEST] armed' in line: armed = True
                                m = HARVEST_OF.search(line)
                                if m:
                                    res['count'] = int(m.group(3)); n = line.split("'")
                                    res['name'] = n[1] if len(n) > 2 else ''
                                if '[SEED-HARVEST] no map' in line or '[SEED-HARVEST] no mission' in line: res['end'] = 'none left'
                                if '[SEED-HARVEST] in the match' in line or '[SEED-HARVEST] in the mission' in line:
                                    in_match = self.clock(); res['match'] = True
                                    deadline = in_match + seconds + 60
                            pos += len(text[:last + 1].encode('utf-8'))
                    if code is not None:
                        res['end'] = res['end'] or ('closed' if res['match'] else 'exit %s' % code); break
                    if self.cancelled():
                        res['end'] = 'cancelled'; break
                    if not in_match and armed and deadline < t0 + o['match_timeout']: deadline = t0 + o['match_timeout']
                    if now > deadline:
                        res['end'] = 'timed out in the level' if in_match else 'timed out before the level'; break
                    self.sleep(0.05)
            finally:
                if proc.poll() is None:
                    try: proc.kill()
                    except OSError: pass
                    try: proc.wait(30)
                    except Exception: pass
        res['seconds'] = round(self.clock() - t0, 1)
        self.runs.append(res)
        return res

    def run(self):
        """Maps 0, 1, ... then missions 0, 1, ... until each list ends, the time budget is used, a window shows, or two launches
        in a row do not get in."""
        o = self.opts
        start = self.clock(); done = 0
        for kind, most in (('map', o['max_maps']), ('mission', o['max_missions'])):
            misses = 0; index = 0; total = None
            while index < most:
                if self.cancelled() or self.shown: return self.runs
                if done and self.clock() - start > o['budget_minutes'] * 60:
                    self.log('  shaders: the time for finding shaders is used up after %d level(s)' % done); return self.runs
                self.status('finding shaders: %s %d%s' % (kind, index + 1, ' of %d' % total if total else ''))
                r = self.one(kind, index)
                total = r['count'] or total
                self.log('  shaders: %s %d%s %s: %s, %d s, %d shader sources so far' % (
                    kind, index + 1, ' of %d' % total if total else '', ("'%s'" % r['name']) if r['name'] else '', r['end'],
                    r['seconds'], sum(1 for _ in self.src.glob('*.src'))))
                if r['end'] == 'cancelled' or self.shown: return self.runs
                if r['end'] == 'none left': break
                done += 1
                misses = 0 if r['match'] else misses + 1
                if misses >= 2: self.log('  shaders: two %ss in a row did not start; going on' % kind); break
                index += 1
                if total is not None and index >= total: break
        return self.runs


def compile_sources(src_dir, cache_dir, compiler, workers, log=print, status=lambda t: None, cancelled=lambda: False):
    """{key: dxbc} for every valid harvested source: the game's own compile of it (cache_dir) when there is one, else compiled
    here on `workers` threads (ctypes releases the GIL during D3DCompile)."""
    jobs, out, bad = [], {}, 0
    for f in sorted(Path(src_dir).glob('*.src')):
        r = read_source(f)
        if not r: bad += 1; continue
        key, entry, profile, source = r
        c = Path(cache_dir) / cache_name(key)
        if c.is_file():
            data = c.read_bytes()
            if valid_dxbc(data): out[key] = data; continue
        jobs.append(r)
    if bad: log('  shaders: %d source file(s) did not match their key and were left out' % bad)
    total, done, failed = len(jobs), [0], [0]
    lock = threading.Lock()

    def work(r):
        if cancelled(): return
        key, entry, profile, source = r
        data, msg = compiler.compile(source, entry, profile)
        with lock:
            done[0] += 1
            if data and valid_dxbc(data): out[key] = data
            else: failed[0] += 1
            if done[0] % 50 == 0 or done[0] == total: status('building shaders: %d / %d' % (done[0], total))
    t0 = time.monotonic()
    if jobs:
        with ThreadPoolExecutor(max_workers=max(1, workers)) as ex: list(ex.map(work, jobs))
    log('  shaders: %d made by the game, %d built here on %d thread(s) in %.0f s%s' % (
        len(out) - (total - failed[0]), total - failed[0], workers, time.monotonic() - t0,
        ', %d did not build' % failed[0] if failed[0] else ''))
    return out


def workers_for(cpus=None):
    cpus = cpus or os.cpu_count() or 2
    return max(1, min(16, cpus - 1))


def make_seed(dest, work, kernel_dir, log=print, status=lambda t: None, cancelled=lambda: False, opts=None, keep=None,
              launch=None, compiler=None):
    """The whole step. dest = the install folder (the game, pc_assets, game_files); work = an empty folder for this step;
    kernel_dir = the kit's runtime kernel sources (fingerprint); keep = a folder holding the previous install's seed files
    (an update keeps a seed still valid for this game). Returns {'ok', 'shaders', 'reused', 'why', 'seconds'}. Never raises."""
    t0 = time.monotonic()
    dest, work = Path(dest), Path(work)
    out = dest / 'pc_assets'
    files = [out / SEED, out / LEVELS, out / INFO]
    res = {'ok': False, 'shaders': 0, 'reused': False, 'why': ''}

    def clear():
        for f in files + [f.with_name(f.name + '.tmp') for f in files]:
            try:
                if f.exists(): f.unlink()
            except OSError: pass
    try:
        exe = dest / 'MechAssault 2.exe'
        xbe = dest / 'game_files' / 'ma2.xbe'
        if not exe.is_file() or not out.is_dir() or not xbe.is_file():
            res['why'] = 'the game is not installed'; return res
        fp = fingerprint(kernel_dir)
        disc = hashlib.sha256(xbe.read_bytes()).hexdigest()
        info = {'schema': SEED_SCHEMA, 'translator': fp, 'xbe_sha256': disc}
        if keep and fp:                                 # an update: the previous seed, when it was made for this translator and disc
            k = Path(keep)
            try:
                old = json.loads((k / INFO).read_text(encoding='utf-8')) if (k / INFO).is_file() else {}
            except (OSError, ValueError):
                old = {}
            if all(old.get(x) == info[x] for x in info) and (k / SEED).is_file() and read_pack(k / SEED):
                clear()
                for f in (SEED, LEVELS, INFO):
                    if (k / f).is_file(): (out / (f + '.tmp')).write_bytes((k / f).read_bytes()); (out / (f + '.tmp')).replace(out / f)
                res.update(ok=True, reused=True, shaders=len(read_pack(out / SEED)), why='kept from the previous install')
                log('  shaders: the previous install\'s seed is still valid for this game (%d shaders); kept' % res['shaders'])
                return res
        clear()
        if os.environ.get('MA2_SHADER_SEED', '1') == '0':
            res['why'] = 'switched off (MA2_SHADER_SEED=0)'; return res
        work.mkdir(parents=True, exist_ok=True)
        compiler = compiler or Compiler(dest)
        h = Harvest(exe, work, log=log, status=status, cancelled=cancelled, opts=opts, launch=launch)
        runs = h.run()
        if h.shown:
            res['why'] = 'a harvest launch showed a window'; return res
        if not any(r['match'] for r in runs):
            res['why'] = 'the game did not reach a match (%s)' % (runs[-1]['end'] if runs else 'no launch'); return res
        entries = compile_sources(h.src, h.cache, compiler, workers_for(), log=log, status=status, cancelled=cancelled)
        if not entries:
            res['why'] = 'no shaders were found'; return res
        size = write_pack(out / (SEED + '.part'), entries)
        if not read_pack(out / (SEED + '.part')):
            raise ValueError('the written seed does not read back')
        lines = level_lines(h.cache / 'levels', set(entries))
        (out / (LEVELS + '.tmp')).write_text(''.join(l + '\n' for l in lines), encoding='ascii')
        info.update(shaders=len(entries), maps=sum(1 for r in runs if r['match'] and r['kind'] == 'map'),
                    missions=sum(1 for r in runs if r['match'] and r['kind'] == 'mission'), made=time.strftime('%Y-%m-%dT%H:%M:%S'))
        (out / (INFO + '.tmp')).write_text(json.dumps(info, indent=1), encoding='utf-8')
        (out / (SEED + '.part')).replace(out / SEED)
        (out / (LEVELS + '.tmp')).replace(out / LEVELS)
        (out / (INFO + '.tmp')).replace(out / INFO)
        res.update(ok=True, shaders=len(entries), why='made')
        log('  shaders: %s, %d shaders (%.1f MB), %d level list entries, from %d map(s) and %d mission(s)' % (
            SEED, len(entries), size / 1e6, len(lines), info['maps'], info['missions']))
        return res
    except Exception as e:
        res['why'] = '%s: %s' % (type(e).__name__, e)
        clear()
        try:
            p = out / (SEED + '.part')
            if p.exists(): p.unlink()
        except OSError: pass
        return res
    finally:
        res['seconds'] = round(time.monotonic() - t0, 1)


if __name__ == '__main__':
    # maintainers: python shader_seed.py <install folder> <work folder> <kit kernel folder> [seconds per map]
    o = {'seconds': int(sys.argv[4])} if len(sys.argv) > 4 else None
    print(make_seed(sys.argv[1], sys.argv[2], sys.argv[3], opts=o, status=lambda t: print('   ', t)))
