r"""Every change of a driver needs a new version number: phones decide by it whether they get the driver in an update. packages.json keeps a checksum
of the sources next to each version, and the kit is not built while the two do not fit.

  python -I build\sources.py            says which drivers changed without a new version
  python -I build\sources.py --set      gives each of them the next version (last number + 1) and keeps the new checksums. Add what changed to CHANGES.md
"""
import glob, hashlib, json, os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__)); REPO = os.path.dirname(HERE); LIST = os.path.join(HERE, 'packages.json')
# where a package's sources are, if not only in drivers\<name>
FOLDER = {'f6gfxs': 'f6gfx'}
# files and folders elsewhere that a package is built from as well
MORE = {'f6gfxs': ['build/layer.ps1', 'build/layer_x86.ps1', 'build/qcdxbase.py', 'drivers/f6vid/dx', 'drivers/f6vid/user', 'drivers/f6vid/f6vid_api.h'], 'f6vid': ['build/encoders.ps1'], 'f6pep': ['build/make_ccgp.py'],
        'f6btn': ['drivers/common'], 'f6touch': ['drivers/common'], 'f6pmgl': ['drivers/common'],
        'f6sns': ['owner/make_light.py'], 'f6snd': ['owner/make_ultra.py']}
# what lies in a package's folder but goes into another package
LESS = {'f6vid': ['drivers/f6vid/dx']}


def digest(paths):
    h = hashlib.sha256()
    for p in sorted(paths, key=lambda p: os.path.relpath(p, REPO).replace('\\', '/').lower()):
        h.update(os.path.relpath(p, REPO).replace('\\', '/').lower().encode() + b'\0' + hashlib.sha256(open(p, 'rb').read().replace(b'\r\n', b'\n')).digest())
    return h.hexdigest()[:16]


def below(folder):
    return [os.path.join(d, f) for d, _, fs in os.walk(folder) if '__pycache__' not in d for f in fs if f != 'batt_key.h']


def files(n):
    at = lambda m: os.path.join(REPO, *m.split('/')); less = tuple(at(m) + os.sep for m in LESS.get(n, [])); fs = [f for f in below(os.path.join(REPO, 'drivers', FOLDER.get(n, n))) if not f.startswith(less)]
    for m in map(at, MORE.get(n, [])):
        if not os.path.exists(m): raise SystemExit('sources.py names a file that does not exist: ' + m)
        fs += below(m) if os.path.isdir(m) else [m]
    return fs + glob.glob(os.path.join(REPO, 'vendor', 'patches', n + '.inf.f3d'))


def package(n):
    return digest(files(n))


def boot():
    mu = next(e['commit'] for e in json.load(open(os.path.join(HERE, 'inputs.json'), encoding='utf-8')) if e['kind'] == 'git')
    return hashlib.sha256((digest(below(os.path.join(REPO, 'uefi'))) + mu).encode()).hexdigest()[:16]


def project():
    """the version of the whole project: the first heading of CHANGES.md"""
    return re.search(r'(?m)^## (\d+(?:\.\d+)+)', open(os.path.join(REPO, 'CHANGES.md'), encoding='utf-8').read())[1]


def changed():
    j = json.load(open(LIST, encoding='utf-8')); r = [p['name'] for p in j['packages'] if p['kind'] != 'official' and p.get('source') != package(p['name'])]
    return r + ['boot'] * (j['boot']['source'] != boot())


def check():
    c = changed()
    if c: raise SystemExit('Changed without a new version: ' + ', '.join(c) + '\nPhones would never get this in an update. Run  python -I build\\sources.py --set  and describe the change in CHANGES.md')


def set_all():
    t = open(LIST, encoding='utf-8', newline='').read(); j = json.loads(t); c = changed()
    for p in j['packages']:
        if p['name'] not in c: continue
        old = re.search(r'\{"name": "%s",[^{}]*\}' % re.escape(p['name']), t)[0]; v = p['version']
        if 'source' in p: v = re.sub(r'\d+$', lambda m: str(int(m[0]) + 1), v)      # without a checksum it is a new package: its version stays
        new = re.sub(r', "source": "[^"]*"', '', old).replace('"version": "%s"' % p['version'], '"version": "%s", "source": "%s"' % (v, package(p['name']))); t = t.replace(old, new); print(p['name'], p['version'], '->', v)
    if 'boot' in c: n = j['boot']['version'] + 1; t = re.sub(r'"boot": \{[^}]*\}', '"boot": {"version": %d, "source": "%s"}' % (n, boot()), t); print('boot image', n - 1, '->', n)
    json.loads(t); open(LIST, 'w', encoding='utf-8', newline='').write(t); print('packages.json fits the sources' if c else 'nothing changed')


if __name__ == '__main__':
    if '--set' in sys.argv: set_all()
    else: check(); print('All versions fit the sources. Project version', project())
