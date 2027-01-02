r"""Fetches everything the kit is built from, checks each file by SHA-256 and unpacks it below work\.

  python -I build\get.py                     shows what is missing, asks, then downloads
  python -I build\get.py --have <folder>     looks into this folder (and below) first; right files are copied instead of downloaded
  python -I build\get.py --list              only shows the list

Nothing of this belongs to the repository: compilers and libraries come from Microsoft and LLVM, the driver packages are Qualcomm's.
Each one has its own licence. The graphics driver comes from Dell; its installer is never started, only unpacked.
"""
import argparse, hashlib, http.client, json, os, re, shutil, ssl, stat, struct, subprocess, sys, tempfile, threading, time, urllib.error, urllib.request, zipfile, zlib

HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE); from toolchain import rename; REPO = os.path.dirname(HERE); WORK = os.path.join(REPO, 'work'); DL = os.path.join(WORK, 'dl')
L = json.load(open(os.path.join(HERE, 'inputs.json'), encoding='utf-8'))
SYS = os.path.join(os.environ.get('SystemRoot', r'C:\Windows'), 'System32')
dest = lambda e: os.path.join(WORK, *e['to'].split('/'))
mark = lambda e: os.path.join(dest(e), '.f6_done')
done = lambda e: os.path.exists(mark(e)) and open(mark(e)).read() == e.get('sha256', e.get('commit'))


def sha(p):
    h = hashlib.sha256()
    with open(p, 'rb') as f:
        while b := f.read(1 << 22): h.update(b)
    return h.hexdigest()


def run(*cmd, **k):
    try: r = subprocess.run(cmd, capture_output=True, text=True, errors='replace', timeout=900, **k)
    except subprocess.TimeoutExpired: raise SystemExit(f'{os.path.basename(cmd[0])} did not come to an end within 15 minutes')
    if r.returncode: raise SystemExit(f'{os.path.basename(cmd[0])} failed: {(r.stderr or r.stdout)[-800:]}')


def seven_zip_inside(src, out):
    """Dell's installer is never started: the 7z archive in it is cut out"""
    d = open(src, 'rb').read(); p = -1
    while (p := d.find(b'7z\xbc\xaf\x27\x1c', p + 1)) >= 0:
        crc, off, size, _ = struct.unpack_from('<IQQI', d, p + 8)
        if zlib.crc32(d[p + 12:p + 32]) == crc: open(out, 'wb').write(d[p:p + 32 + off + size]); return
    raise SystemExit('no archive found in ' + src)


def unpack(e, f):
    to = dest(e); new = to + '.new'; shutil.rmtree(new, ignore_errors=True); shutil.rmtree(new + '.x', ignore_errors=True); os.makedirs(new); k = e['kind']
    if k == 'zip':
        with zipfile.ZipFile(f) as z: z.extractall(new)
    elif k == 'cab': run(SYS + r'\expand.exe', '-F:*', f, new)
    elif k == 'msi':      # only unpacked ("administrative" copy), nothing is installed. As one text, because msiexec wants the quotes inside TARGETDIR="..."
        r = subprocess.run(f'"{SYS}\\msiexec.exe" /a "{f}" /qn TARGETDIR="{new}.x"')
        if r.returncode: raise SystemExit(f'unpacking {e["name"]} failed ({r.returncode})')
        os.rmdir(new); rename(os.path.join(new + '.x', e['pick'][0]), new); shutil.rmtree(new + '.x')
    elif k == 'dell':
        with tempfile.TemporaryDirectory(dir=WORK) as t:
            seven_zip_inside(f, t + r'\p.7z'); os.makedirs(t + r'\x'); run(SYS + r'\tar.exe', '-xf', t + r'\p.7z', '-C', t + r'\x')
            for d, ds, _ in os.walk(t + r'\x'):
                for n in [n for n in ds if n in e['pick']]: shutil.copytree(os.path.join(d, n), os.path.join(new, n), dirs_exist_ok=True)
        if set(os.listdir(new)) != set(e['pick']): raise SystemExit('graphics package: folders not found')
    if os.path.isdir(to): shutil.rmtree(to)
    rename(new, to); open(mark(e), 'w').write(e['sha256'])


def download(e, f):
    """also goes on with a file that was broken off, in this run or an earlier one (window closed, PC switched off, no connection)"""
    part = f + '.part'; size = e['size']; have = lambda: os.path.getsize(part) if os.path.exists(part) else 0
    if have() > size: os.remove(part)
    old = have() > 0; tries = 0; last = have() * 5 // size * 20
    if old: print(f'  {e["name"]}: going on at {have() >> 20} MB', flush=True)
    while True:
        while (n := have()) < size:
            q = urllib.request.Request(e['url'], headers={'User-Agent': 'Mozilla/5.0', **({'Range': f'bytes={n}-'} if n else {})}); why = 'the connection ended too early'
            try:
                with urllib.request.urlopen(q, timeout=60) as r:
                    go = n > 0 and r.status == 206 and (r.headers.get('Content-Range') or '').startswith(f'bytes {n}-')      # otherwise the server sends the whole file again
                    with open(part, 'ab' if go else 'wb') as o:
                        m = n if go else 0
                        while b := r.read(1 << 20):
                            o.write(b); m += len(b); k = m * 5 // size * 20
                            if m > size: break
                            if k > last: last = k; print(f'  {e["name"]}: {k} % of {size >> 20} MB', flush=True)
            except urllib.error.HTTPError as x:      # the server answered, and said no: asking again at once changes nothing, except when it is only busy
                if x.code == 416: os.remove(part); why = str(x)
                elif x.code not in (408, 429, 500, 502, 503, 504): raise
                else: why = str(x)
            except (ConnectionError, TimeoutError, ssl.SSLError, urllib.error.URLError, http.client.HTTPException) as x: why = str(x) or type(x).__name__
            if have() >= size: break
            tries = 1 if have() > n + (1 << 20) else tries + 1      # as long as it gets ahead, it goes on
            if tries > 5: raise OSError(f'the connection broke off ({why}). Start this step again, it goes on where it stopped')
            print(f'  {e["name"]}: the connection broke off at {have() >> 20} MB, trying again ({why[:160]})', flush=True); time.sleep(3 * tries)
        s = sha(part)
        if s == e['sha256']: break
        os.remove(part)
        if not old: raise SystemExit(f'{e["name"]}: this is not the expected file (SHA-256 {s}); nothing was kept')
        old = False; last = 0; print(f'  {e["name"]}: what was there from before does not fit, downloading it from the start', flush=True)
    os.replace(part, f)


def git(name, *a):
    """git with its progress: every 10 %, and a sign of life every 30 seconds. Returns an empty text, or what git said when it failed"""
    env = dict(os.environ, GIT_TERMINAL_PROMPT='0', GIT_HTTP_LOW_SPEED_LIMIT='1', GIT_HTTP_LOW_SPEED_TIME='120')      # nothing at all for two minutes: give up instead of waiting for ever
    p = subprocess.Popen([os.path.join(WORK, 'git', 'cmd', 'git.exe'), '-c', 'core.longpaths=true', *a], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env)
    t0 = said = time.time(); tail = []; buf = b''; last = None; q = []; end = threading.Event()

    def read():
        while b := p.stdout.read1(65536): q.append(b)
        end.set()
    threading.Thread(target=read, daemon=True).start()
    while not end.is_set() or q:
        if not q:
            end.wait(0.3)
            if time.time() - said > 30: said = time.time(); print(f'  {name}: still working, {int(said - t0) // 60} min {int(said - t0) % 60} s', flush=True)
            continue
        *lines, buf = re.split(rb'[\r\n]+', buf + q.pop(0))
        for l in (x.decode('utf-8', 'replace').strip() for x in lines if x.strip()):
            m = re.match(r'(?:remote: )?(Receiving objects|Unpacking objects|Resolving deltas|Updating files):\s+(\d+)%[^,]*(?:, ([\d.]+ [KMG]iB))?', l); c = re.match(r"Cloning into '.*[\\/]([^\\/']+)'", l)
            if c: print(f'  {name}: part {c[1]}', flush=True); said = time.time(); last = None
            elif m:
                k = (m[1], int(m[2]) // 10)
                if k != last: last = k; said = time.time(); print(f'  {name}: {m[1].lower()} {m[2]} %{", " + m[3] if m[3] else ""}', flush=True)
            elif not l.startswith('remote: '): tail = (tail + [l])[-12:]
    return '' if p.wait() == 0 else ' '.join(tail)[-800:] or f'git ended with {p.returncode}'


def wipe(d):
    def writable(f, p, _): os.chmod(p, stat.S_IWRITE); f(p)      # git's own files are read-only
    if os.path.isdir(d): shutil.rmtree(d, onerror=writable)


def clone(e):
    """also goes on with a download that was broken off (window closed, PC switched off, no connection)"""
    to = dest(e); n = e['name'].split(' ')[0]; g = lambda *a: git(n, '-C', to, *a); os.makedirs(to, exist_ok=True)
    must = lambda r: r and sys.exit(f'{e["name"]}: {r}\nStart this step again, it goes on where it stopped.')
    if os.path.isdir(os.path.join(to, '.git')):
        for d, _, fs in os.walk(os.path.join(to, '.git')):
            for f in fs:
                if f.endswith('.lock') or f.startswith('tmp_pack_'): os.chmod(os.path.join(d, f), stat.S_IWRITE); os.remove(os.path.join(d, f))
    must(g('init', '-q')); g('remote', 'remove', 'origin'); must(g('remote', 'add', 'origin', e['url'])); have = lambda: not g('cat-file', '-e', e['commit'] + '^{commit}')
    for i in range(3):
        if have(): break
        r = g('fetch', '--progress', '--tags', 'origin', '+refs/heads/*:refs/remotes/origin/*')
        if r: print(f'  {n}: the connection broke off, trying again ({r[-160:]})', flush=True); time.sleep(3)
    if not have(): must(r or 'the expected version is not there')
    must(g('checkout', '-f', '--detach', e['commit'])); sub = ('submodule', 'update', '--init', '--recursive', '--force', '--progress', '--jobs', '4')
    if g(*sub):      # a part that was broken off in the middle cannot go on: fetch the parts anew
        print(f'  {n}: fetching its parts once more', flush=True); g('submodule', 'deinit', '--all', '-f'); wipe(os.path.join(to, '.git', 'modules')); must(g(*sub))
    open(mark(e), 'w').write(e['commit'])


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter); p.add_argument('--have', action='append', default=[]); p.add_argument('--list', action='store_true'); p.add_argument('--yes', action='store_true'); a = p.parse_args()
    todo = [e for e in L if a.list or not done(e)]
    if not todo: print('Everything is there.'); return
    size = lambda e: e.get('size', 0) if not os.path.exists(os.path.join(DL, e.get('file', '?'))) else 0
    for e in todo: print(f'  {e["name"]:28} {e["size"] / 1e6:7.1f} MB  {e["licence"]:34} {e["url"]}')
    print(f'Together {sum(e["size"] for e in todo) / 1e9:.1f} GB to download, unpacked about 6 GB.')
    if a.list: return
    os.makedirs(DL, exist_ok=True); have = {}
    for h in a.have:
        for d, _, fs in os.walk(h):
            for f in fs: have.setdefault(f.lower(), []).append(os.path.join(d, f))
    for e in todo:                       # first what lies here already
        if 'file' not in e: continue
        f = os.path.join(DL, e['file'])
        for c in [] if os.path.exists(f) else have.get(e['file'].lower(), []):
            if os.path.getsize(c) == e['size'] and sha(c) == e['sha256']: shutil.copyfile(c, f); print('  found:', e['name']); break
    for e in todo:                       # a file that is damaged is fetched again. It is only replaced when the new one is right
        f = os.path.join(DL, e.get('file', '?')); e['bad'] = os.path.exists(f) and sha(f) != e['sha256']
        if e['bad']: print(f'  {e["name"]}: {e["file"]} is damaged or another version, it is fetched again')
    net = [e for e in todo if 'file' not in e or e['bad'] or not os.path.exists(os.path.join(DL, e['file']))]
    if net and not a.yes and input(f'Download {len(net)} item(s), {sum(e["size"] for e in net) / 1e9:.1f} GB, from the addresses above? By going on you accept their licences. [y/N] ').strip().lower() != 'y': sys.exit('Nothing downloaded.')
    for e in todo:
        if e['kind'] == 'git': print('  fetching', e['name'] + ', the largest part, 5 to 30 minutes', flush=True); clone(e); print('  ready:', e['name'], flush=True); continue
        f = os.path.join(DL, e['file'])
        if e['bad'] or not os.path.exists(f):
            try: download(e, f)
            except OSError as x:
                if 'page' in e: sys.exit(f'{e["name"]}: {x}\nThe address may have changed. Open {e["page"]}\n  download {e["file"]}\n  into {DL}\n  and start this step again. Do not run the file.')
                sys.exit(f'{e["name"]}: {x}')
        print('  unpacking', e['name'], flush=True); unpack(e, f); print('  ready:', e['name'], flush=True)
    print('Everything is there.')


if __name__ == '__main__':
    main()
