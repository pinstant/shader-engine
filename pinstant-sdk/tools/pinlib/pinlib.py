#!/usr/bin/env python3
"""pinlib - library dependencies for `pin` (docs/libraries.md, docs/libraries-design.md).

Libraries are source packages (<name>-<version>-r<revision>.tar.zst with a lib.json) from the
store's library registry, or local folders ({"path": ...}). pin resolves pin.json "dependencies"
to exactly one version of each library, pins them in pin.lock (versions + sha256), builds each
one with the game's toolchain and SDK (cached per user), links the archives statically and adds
their licences and credits to the package.

This module is driven by tools/pin.py, which passes itself in as `P` (toolchain, flags, die...).

SPDX-License-Identifier: MIT
"""
import fnmatch
import glob
import hashlib
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import urllib.error
import urllib.parse
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import semver  # noqa: E402

LOCK = 'pin.lock'
LOCK_VERSION = 1
NAME_RE = re.compile(r'^[a-z0-9][a-z0-9_-]{0,63}$')
PACKAGE_SKIP_DIRS = {'build', 'dist', '.git', '__pycache__', '.vs', '.vscode'}
PERMISSIVE_HINT = ('MIT', 'MIT-0', 'BSD', 'Zlib', 'ISC', 'Apache', 'Libpng', 'Unlicense', 'CC0', 'BSL', 'PSF',
                   'Public', 'LicenseRef-Public-Domain', 'bzip2', 'curl', 'OFL')


# ------------------------------------------------------------------ helpers
def home():
    h = os.environ.get('PIN_HOME') or os.path.join(os.path.expanduser('~'), '.pinstant')
    os.makedirs(h, exist_ok=True)
    return h


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''):
            h.update(b)
    return h.hexdigest()


def zstd_decompress_bytes(path):
    try:
        import zstandard
        with open(path, 'rb') as f:
            return zstandard.ZstdDecompressor().stream_reader(f, read_across_frames=True).read()
    except ImportError:
        exe = shutil.which('zstd')
        if not exe:
            raise SystemExit('pin: need zstd: "pip install zstandard" (or install the zstd tool)')
        return subprocess.run([exe, '-dc', path], capture_output=True, check=True).stdout


def safe_rel(p):
    return p and not p.startswith('/') and '\\' not in p and ':' not in p and \
        all(x not in ('', '.', '..') for x in p.split('/'))


def http_json(url, token=None, method='GET', body=None):
    req = urllib.request.Request(url, method=method, data=json.dumps(body).encode() if body is not None else None)
    req.add_header('Accept', 'application/json')
    if body is not None:
        req.add_header('Content-Type', 'application/json')
    if token:
        req.add_header('Authorization', 'Bearer ' + token)
    try:
        with urllib.request.urlopen(req, timeout=30) as r:
            return json.loads(r.read().decode('utf-8'))
    except urllib.error.HTTPError as e:
        try:
            err = json.loads(e.read().decode('utf-8'))
        except Exception:
            err = {'error': str(e)}
        err['_status'] = e.code
        return err


# ------------------------------------------------------------------ lib.json
def load_lib_json(d):
    p = os.path.join(d, 'lib.json')
    if not os.path.isfile(p):
        raise SystemExit(f'pin: {d}: no lib.json (see docs/libraries.md)')
    with open(p, encoding='utf-8') as f:
        try:
            m = json.load(f)
        except ValueError as e:
            raise SystemExit(f'pin: {p}: {e}')
    errs = check_lib_json(m)
    if errs:
        raise SystemExit(f'pin: {p}:\n  ' + '\n  '.join(errs))
    return m


def check_lib_json(m):
    """Field checks (the registry checks the same; see server app/libs.py)."""
    e = []
    if not isinstance(m.get('name'), str) or not NAME_RE.match(m['name']):
        e.append('"name": [a-z0-9_-], <= 64 chars')
    try:
        v, n = semver.parse_version(m.get('version', ''), partial=True)
        if n != 3:
            e.append('"version" must be MAJOR.MINOR.PATCH')
    except semver.VersionError as x:
        e.append(f'"version": {x}')
    if not isinstance(m.get('revision'), int) or m['revision'] < 1:
        e.append('"revision": integer >= 1')
    if not isinstance(m.get('license'), str) or not m['license'].strip():
        e.append('"license": an SPDX expression is required')
    if not isinstance(m.get('license_files'), list) or not m['license_files']:
        e.append('"license_files": at least one licence file')
    if not isinstance(m.get('attribution'), str) or not m['attribution'].strip():
        e.append('"attribution": a one-line credit is required')
    try:
        lo, _ = semver.parse_req(m.get('sdk', ''))
        if lo is None:
            e.append('"sdk" needs a minimum (e.g. ">=1.0, <2.0")')
    except semver.VersionError as x:
        e.append(f'"sdk": {x}')
    if m.get('lang', 'c') not in ('c', 'cpp'):
        e.append('"lang": "c" or "cpp"')
    if m.get('homepage') and not re.match(r'^https?://', str(m['homepage'])):
        e.append('"homepage" must be an http(s) URL (or empty)')
    if not isinstance(m.get('sources'), list) or not m['sources']:
        e.append('"sources": a list of source globs')
    for k in ('exclude', 'include', 'public_include', 'defines', 'public_defines', 'cflags', 'provides',
              'license_files'):
        if k in m and not (isinstance(m[k], list) and all(isinstance(x, str) for x in m[k])):
            e.append(f'"{k}" must be a list of strings')
    for dn, r in (m.get('dependencies') or {}).items():
        try:
            semver.parse_req(r.get('version', '*') if isinstance(r, dict) else r)
        except semver.VersionError as x:
            e.append(f'dependency {dn}: {x}')
    feats = m.get('features') or {}
    for d in feats.get('default', []):
        if d not in feats:
            e.append(f'features.default: unknown feature {d}')
    return e


# ------------------------------------------------------------------ licences
def _ids(branch):
    return [t for t in re.findall(r'[A-Za-z0-9][A-Za-z0-9.+-]*', branch) if t not in ('AND', 'WITH')]


def license_class(expr):
    """'permissive' | 'lgpl' | 'gpl' for an SPDX expression; for A OR B the most permissive branch."""
    def cls(ident):
        u = ident.upper()
        if u.startswith('LGPL'):
            return 'lgpl'
        if u.startswith(('GPL', 'AGPL')):
            return 'gpl'
        return 'permissive'
    order = {'permissive': 0, 'lgpl': 1, 'gpl': 2}
    best = 'gpl'
    for branch in re.split(r'\s+OR\s+', (expr or '').replace('(', ' ').replace(')', ' ')):
        ids = _ids(branch)
        if not ids:
            continue
        worst = max((cls(i) for i in ids), key=order.get)
        if order[worst] < order[best]:
            best = worst
    return best


def game_is_gpl(manifest):
    lic = (manifest.get('license') or '').upper()
    return bool(re.search(r'\b(A?GPL)-', lic)) and not lic.startswith('LGPL')


def license_report(proj, deps, strict):
    """Warn/fail on GPL libraries in non-GPL games; warn on LGPL. Returns the LGPL deps."""
    gpl_game = game_is_gpl(proj['manifest'])
    lgpl = []
    bad = []
    for d in deps:
        c = license_class(d['license'])
        if c == 'gpl' and not gpl_game:
            bad.append(d)
        elif c == 'lgpl' and not gpl_game:
            lgpl.append(d)
    for d in bad:
        msg = (f'{d["name"]} {d["version"]} is {d["license"]}: a game that links it must be GPL-compatible '
               f'(this game is "{proj["manifest"].get("license") or "unlicensed (proprietary)"}")')
        if strict:
            raise SystemExit('pin: error: ' + msg)
        print('pin: warning: ' + msg + ' - "pin package" will refuse it', file=sys.stderr)
    for d in lgpl:
        print(f'pin: warning: {d["name"]} {d["version"]} is {d["license"]} (LGPL), linked statically: '
              f'the package gets relink/ (your object files + link command) so users can relink it',
              file=sys.stderr)
    return lgpl


# ------------------------------------------------------------------ registry
class Registry:
    def __init__(self, P, name=None):
        self.P = P
        label, url, token = P.resolve_store(name)
        self.label, self.url, self.token = label, url, token
        self._ident = None
        self._index = {}

    def identity(self):
        if self._ident is None:
            self._ident = self.P.store_identity(self.url) or {}
        return self._ident

    def ref(self):
        return {'store_id': self.identity().get('store_id'), 'url': self.url}

    def index(self, name):
        if name not in self._index:
            j = http_json(f'{self.url}/api/v1/libs/{urllib.parse.quote(name)}', self.token)
            if j.get('_status') == 404:
                raise SystemExit(f'pin: no library "{name}" on {self.label} ({self.url}): '
                                 f'{j.get("error", "not found")} (pin search <words>)')
            if '_status' in j or 'versions' not in j:
                raise SystemExit(f'pin: {self.url}: library index for {name} failed: {j.get("error", j)}')
            self._index[name] = j
        return self._index[name]

    def search(self, q):
        j = http_json(f'{self.url}/api/v1/libs?q={urllib.parse.quote(q)}', self.token)
        if '_status' in j:
            raise SystemExit(f'pin: {self.url}: {j.get("error")}')
        return j['libs']


# ------------------------------------------------------------------ candidates
class Cand:
    """One possible (name, version, revision) with its lib.json-level metadata."""

    def __init__(self, name, version, revision, deps, features, license, sdk, compat=None, sha256=None,
                 url=None, yanked=False, path=None, attribution=None, abi_min_minor=0, provides=()):
        self.name, self.version, self.revision = name, version, revision
        self.deps, self.features, self.license, self.sdk = deps or {}, features or {}, license, sdk
        self.compat, self.sha256, self.url, self.yanked = compat or {}, sha256, url, yanked
        self.path, self.attribution, self.abi_min_minor, self.provides = path, attribution, abi_min_minor, provides
        self.v = semver.parse_version(version)

    def key(self):
        return (self.v, self.revision)

    def label(self):
        return f'{self.name} {self.version}-r{self.revision}'

    def deps_for(self, feats):
        out = dict(self.deps)
        for f in feats:
            out.update((self.features.get(f) or {}).get('dependencies') or {})
        return out


def spec_req(spec):
    return (spec.get('version', '*') if isinstance(spec, dict) else spec) or '*'


def spec_features(spec, cand):
    feats = set(spec.get('features', [])) if isinstance(spec, dict) else set()
    if not (isinstance(spec, dict) and spec.get('default-features') is False):
        feats |= set((cand.features or {}).get('default', []))
    return feats


class Resolver:
    def __init__(self, P, proj_dir, proj, lock=None, update=None, offline=False):
        self.P, self.proj_dir, self.proj = P, proj_dir, proj
        # library ranges and compat records use MAJOR.MINOR.PATCH (no -rcN)
        self.sdk = re.match(r'\d+(\.\d+){0,2}', P.project_sdk_min(proj) or P.sdk_version()).group(0)
        self.sdk_v = semver.parse_version(self.sdk)
        self.lock = {p['name']: p for p in (lock or {}).get('packages', [])}
        self.update = update          # None = keep locks; set() = update all; {names} = update these
        self.reg = None
        self.warnings = []

    def registry(self):
        if self.reg is None:
            self.reg = Registry(self.P)
        return self.reg

    def root_specs(self):
        deps = dict(self.proj.get('dependencies') or {})
        for n, o in (self.proj.get('overrides') or {}).items():
            if n in deps:
                deps[n] = o if isinstance(o, dict) else {'path': o}
        return deps

    def _override(self, name):
        o = (self.proj.get('overrides') or {}).get(name)
        return o if isinstance(o, dict) else ({'path': o} if o else None)

    def candidates(self, name, spec):
        ov = self._override(name)
        if ov:
            spec = ov
        if isinstance(spec, dict) and spec.get('path'):
            d = os.path.normpath(os.path.join(self.proj_dir, spec['path']))
            m = load_lib_json(d)
            if m['name'] != name:
                raise SystemExit(f'pin: {d}/lib.json is "{m["name"]}", but pin.json calls it "{name}"')
            return [Cand(name, m['version'], m['revision'], m.get('dependencies'), m.get('features'), m['license'],
                         m['sdk'], path=d, attribution=m.get('attribution'),
                         abi_min_minor=m.get('abi_min_minor', 0), provides=m.get('provides', []))]
        idx = self.registry().index(name)
        out = []
        locked = self.lock.get(name)
        keep_lock = locked and locked.get('source') != 'path' and (self.update is None or (
            self.update and name not in self.update))
        for v in idx['versions']:
            c = Cand(name, v['version'], v['revision'], v.get('dependencies'), v.get('features'), v['license'],
                     v['sdk'], v.get('compat'), v['sha256'], v['url'], v.get('yanked'),
                     attribution=v.get('attribution'), abi_min_minor=v.get('abi_min_minor', 0),
                     provides=v.get('provides', []))
            is_locked = keep_lock and locked['version'] == c.version and locked['revision'] == c.revision
            if c.yanked and not is_locked:
                continue
            if not semver.matches(c.sdk, self.sdk_v):
                continue
            res = (c.compat.get(self.sdk) or {}).get('result')
            if res == 'failed' and not is_locked:
                continue
            c._locked = is_locked
            out.append(c)
        out.sort(key=lambda c: (not getattr(c, '_locked', False), tuple(-x for x in c.v), -c.revision))
        return out

    def resolve(self):
        roots = self.root_specs()
        reqs = {n: [(spec_req(s), 'pin.json', s)] for n, s in roots.items()}
        cache, conflicts = {}, {}

        def cands(n, cur):
            if n not in cache:
                spec = next((s for r, w, s in cur.get(n, []) if isinstance(s, dict) and s.get('path')), None)
                cache[n] = self.candidates(n, spec if spec is not None else cur[n][0][2])
            return cache[n]

        def solve(reqs, chosen):
            pending = sorted(n for n in reqs if n not in chosen)
            if not pending:
                return dict(chosen, _reqs=reqs)
            n = pending[0]
            cs = cands(n, reqs)
            if not any(all(semver.matches(r, c.v) for r, _, _ in reqs[n]) for c in cs):
                conflicts[n] = (list(reqs[n]), cs)
            for c in cs:
                if not all(semver.matches(r, c.v) for r, _, _ in reqs[n]):
                    continue
                feats = set()
                for _, _, s in reqs[n]:
                    feats |= spec_features(s, c)
                new = {k: list(v) for k, v in reqs.items()}
                ok = True
                for dn, ds in c.deps_for(feats).items():
                    if not NAME_RE.match(dn):
                        continue
                    new.setdefault(dn, []).append((spec_req(ds), c.label(), ds))
                    if dn in chosen and not semver.matches(spec_req(ds), chosen[dn].v):
                        ok = False
                if not ok:
                    continue
                got = solve(new, dict(chosen, **{n: c}))
                if got is not None:
                    return got
            return None

        for _ in range(4):          # features added late can pull new deps: iterate to a fixpoint
            sol = solve(reqs, {})
            if sol is None:
                self.explain(conflicts)
            allreqs = sol.pop('_reqs', reqs)
            feats = self.features(sol, allreqs)
            extra = False
            for n, c in sol.items():
                for dn, ds in c.deps_for(feats[n]).items():
                    if dn not in allreqs:
                        reqs.setdefault(dn, []).append((spec_req(ds), c.label(), ds))
                        extra = True
            if not extra:
                break
        self.check_provides(sol)
        for n, c in sol.items():
            if c.path is None and self.sdk not in c.compat:
                self.warnings.append(f'{c.label()} has not been tested with SDK {self.sdk} yet '
                                     f'(declared range {c.sdk})')
        return sol, feats, allreqs

    def features(self, sol, reqs):
        out = {}
        for n, c in sol.items():
            fs = set()
            for _, _, s in reqs.get(n, []):
                fs |= spec_features(s, c)
            unknown = [f for f in fs if f not in c.features]
            if unknown:
                raise SystemExit(f'pin: {c.label()} has no feature(s) {", ".join(sorted(unknown))} '
                                 f'(has: {", ".join(sorted(k for k in c.features if k != "default")) or "none"})')
            out[n] = fs
        return out

    def check_provides(self, sol):
        seen = {}
        for n, c in sol.items():
            for p in list(c.provides) + [n]:
                if p in seen and seen[p] != n:
                    raise SystemExit(f'pin: {seen[p]} and {n} both provide "{p}" (their symbols would clash); '
                                     f'drop one of them')
                seen[p] = n

    def explain(self, conflicts):
        lines = []
        for n in sorted(conflicts):
            rs, cs = conflicts[n]
            want = '; '.join(f'{w} wants {r}' for r, w, _ in rs)
            have = ', '.join(f'{c.version}-r{c.revision}' for c in cs[:6]) or f'none for SDK {self.sdk}'
            lines.append(f'{n}: {want} -> no version satisfies all (available: {have})')
        if not lines:
            lines.append('the requirements conflict across libraries (try "pin update", or relax a range)')
        raise SystemExit('pin: cannot resolve dependencies:\n  ' + '\n  '.join(lines))


# ------------------------------------------------------------------ lockfile
def lock_path(proj_dir):
    return os.path.join(proj_dir, LOCK)


def read_lock(proj_dir):
    try:
        with open(lock_path(proj_dir), encoding='utf-8') as f:
            return json.load(f)
    except OSError:
        return None
    except ValueError as e:
        raise SystemExit(f'pin: {LOCK}: {e}')


def write_lock(proj_dir, P, sol, feats, reqs, reg):
    pk = []
    for n in sorted(sol):
        c = sol[n]
        deps = sorted(c.deps_for(feats[n]).keys())
        e = {'name': n, 'version': c.version, 'revision': c.revision, 'features': sorted(feats[n]),
             'license': c.license, 'attribution': c.attribution, 'abi_min_minor': c.abi_min_minor,
             'dependencies': [f'{d} {sol[d].version}' for d in deps if d in sol]}
        if c.path:
            e['source'] = 'path'
            e['path'] = os.path.relpath(c.path, proj_dir).replace(os.sep, '/')
        else:
            e['source'] = 'registry'
            e['registry'] = reg.ref() if reg else None
            e['sha256'] = c.sha256
            e['url'] = c.url
        pk.append(e)
    lock = {'lock_version': LOCK_VERSION, 'sdk': (P.sdk_version()), 'packages': pk}
    tmp = lock_path(proj_dir) + '.tmp'
    with open(tmp, 'w', encoding='utf-8', newline='\n') as f:
        json.dump(lock, f, indent=2)
        f.write('\n')
    os.replace(tmp, lock_path(proj_dir))
    return lock


def lock_satisfies(proj_dir, proj, lock):
    """Does pin.lock still match pin.json (every root dependency locked within its range, same features)?"""
    if not lock or lock.get('lock_version') != LOCK_VERSION:
        return False
    byname = {p['name']: p for p in lock['packages']}
    roots = proj.get('dependencies') or {}
    for n, s in roots.items():
        p = byname.get(n)
        if p is None:
            return False
        is_path = isinstance(s, dict) and s.get('path')
        if bool(is_path) != (p.get('source') == 'path'):
            return False
        if not is_path and not semver.matches(spec_req(s), p['version']):
            return False
        want = set(s.get('features', [])) if isinstance(s, dict) else set()
        if not want <= set(p.get('features', [])):
            return False
    for p in lock['packages']:
        for d in p.get('dependencies', []):
            if d.split()[0] not in byname:
                return False
    return True


def resolve_project(P, proj_dir, proj, update=None, locked=False, quiet=False, force=False):
    """-> lock dict (resolving and writing pin.lock when needed). update: None keeps locked versions,
    set() updates everything, {names} updates those; force re-resolves even if pin.lock looks current."""
    lock = read_lock(proj_dir)
    if update is None and not force and lock_satisfies(proj_dir, proj, lock):
        return lock
    if not proj.get('dependencies'):
        if lock and lock.get('packages'):
            os.remove(lock_path(proj_dir))
        return {'lock_version': LOCK_VERSION, 'packages': []}
    if locked:
        raise SystemExit(f'pin: --locked: {LOCK} is missing or out of date with pin.json (run "pin update")')
    r = Resolver(P, proj_dir, proj, lock, update)
    sol, feats, reqs = r.resolve()
    new = write_lock(proj_dir, P, sol, feats, reqs, r.reg)
    if not quiet:
        old = {p['name']: p for p in (lock or {}).get('packages', [])}
        for p in new['packages']:
            o = old.get(p['name'])
            v = f'{p["version"]}-r{p["revision"]}'
            if o is None:
                print(f'  lock  + {p["name"]} {v}')
            elif (o['version'], o['revision']) != (p['version'], p['revision']):
                print(f'  lock  {p["name"]} {o["version"]}-r{o["revision"]} -> {v}')
        for n in old:
            if n not in {p['name'] for p in new['packages']}:
                print(f'  lock  - {n}')
    for w in r.warnings:
        print('pin: warning: ' + w, file=sys.stderr)
    return new


# ------------------------------------------------------------------ fetching sources
def src_cache_dir(name, version, revision):
    return os.path.join(home(), 'libs', 'src', name, f'{name}-{version}-r{revision}')


def fetch(P, proj_dir, p):
    """Make the locked package's source available; returns its directory."""
    if p.get('source') == 'path':
        d = os.path.normpath(os.path.join(proj_dir, p['path']))
        if not os.path.isdir(d):
            raise SystemExit(f'pin: {p["name"]}: path {d} not found')
        return d
    fname = f'{p["name"]}-{p["version"]}-r{p["revision"]}.tar.zst'
    d = src_cache_dir(p['name'], p['version'], p['revision'])
    stamp = os.path.join(d, '.pin-sha256')
    if os.path.isfile(stamp) and open(stamp).read().strip() == p['sha256']:
        return d
    arch = None
    for cand in (os.path.join(proj_dir, 'pinstant-sdk', 'libs', fname),
                 os.path.join(os.path.dirname(d), fname)):
        if os.path.isfile(cand) and sha256_file(cand) == p['sha256']:
            arch = cand
            break
    if arch is None:
        url = p.get('url') or ''
        base = (p.get('registry') or {}).get('url') or Registry(P).url
        full = url if re.match(r'^https?://', url) else base.rstrip('/') + url
        arch = os.path.join(os.path.dirname(d), fname)
        os.makedirs(os.path.dirname(arch), exist_ok=True)
        print(f'  get   {fname}')
        try:
            with urllib.request.urlopen(full, timeout=120) as r, open(arch + '.part', 'wb') as o:
                shutil.copyfileobj(r, o)
        except (urllib.error.URLError, OSError) as e:
            raise SystemExit(f'pin: download {full} failed: {e} (offline? "pin vendor --libs" keeps copies)')
        os.replace(arch + '.part', arch)
        got = sha256_file(arch)
        if got != p['sha256']:
            os.remove(arch)
            raise SystemExit(f'pin: {fname}: sha256 {got} != pin.lock {p["sha256"]} - refusing it')
    extract(arch, d)
    with open(stamp, 'w') as f:
        f.write(p['sha256'])
    return d


def extract(arch, d):
    if os.path.isdir(d):
        shutil.rmtree(d)
    tmp = d + '.tmp'
    if os.path.isdir(tmp):
        shutil.rmtree(tmp)
    os.makedirs(tmp)
    data = zstd_decompress_bytes(arch)
    with tarfile.open(fileobj=io.BytesIO(data), mode='r:') as tf:
        for mem in tf:
            name = mem.name[2:] if mem.name.startswith('./') else mem.name
            name = name.rstrip('/')
            if not name:
                continue
            if not safe_rel(name):
                raise SystemExit(f'pin: {arch}: unsafe path {mem.name!r}')
            out = os.path.join(tmp, *name.split('/'))
            if mem.isdir():
                os.makedirs(out, exist_ok=True)
            elif mem.isreg():
                os.makedirs(os.path.dirname(out), exist_ok=True)
                with tf.extractfile(mem) as src, open(out, 'wb') as o:
                    shutil.copyfileobj(src, o)
            else:
                raise SystemExit(f'pin: {arch}: {mem.name!r} is not a regular file')
    os.replace(tmp, d)


# ------------------------------------------------------------------ building
_hdr_hash = None


def sdk_header_hash(P):
    global _hdr_hash
    if _hdr_hash is None:
        h = hashlib.sha256()
        for p in sorted(P.sdk_headers()):
            h.update(os.path.relpath(p, P.SDK).replace(os.sep, '/').encode())
            with open(p, 'rb') as f:
                h.update(hashlib.sha256(f.read()).digest())
        _hdr_hash = h.hexdigest()
    return _hdr_hash


class Built:
    def __init__(self, p, d, m, archive, public_includes, public_defines=()):
        self.p, self.dir, self.meta, self.archive, self.public_includes = p, d, m, archive, public_includes
        self.public_defines = list(public_defines)


def lib_sources(d, m, feats):
    """Base "sources" minus "exclude", then each enabled feature's "sources" (not filtered by exclude)."""
    rel = lambda s: os.path.relpath(s, d).replace(os.sep, '/')  # noqa: E731

    def expand(pats):
        out = []
        for pat in pats:
            if not safe_rel(pat.replace('*', 'x')):
                raise SystemExit(f'pin: {m["name"]}: bad source pattern {pat!r}')
            hits = sorted(glob.glob(os.path.join(d, pat), recursive=True))
            if not hits:
                raise SystemExit(f'pin: {m["name"]}: sources "{pat}" matches nothing')
            out += hits
        return out
    ex = m.get('exclude', [])
    out = [s for s in expand(m['sources']) if not any(fnmatch.fnmatch(rel(s), e) for e in ex)]
    for f in sorted(feats):
        out += expand((m.get('features', {}).get(f) or {}).get('sources', []))
    seen, uniq = set(), []
    for s in out:
        if s not in seen:
            seen.add(s)
            uniq.append(s)
    return uniq


def _feat_list(m, feats, key):
    out = list(m.get(key, []))
    for f in sorted(feats):
        out += (m.get('features', {}).get(f) or {}).get(key, [])
    return out


def build_libs(P, tc, proj_dir, proj, lock, game_spec_cflags=None):
    """Build every locked library (dependencies first). -> list[Built] in link order (dependents first)."""
    pk = {p['name']: p for p in lock.get('packages', [])}
    order, seen = [], set()

    def visit(n, stack=()):
        if n in seen:
            return
        if n in stack:
            raise SystemExit(f'pin: dependency cycle: {" -> ".join(stack + (n,))}')
        for d in pk[n].get('dependencies', []):
            visit(d.split()[0], stack + (n,))
        seen.add(n)
        order.append(n)

    for n in sorted(pk):
        visit(n)
    built = {}
    specs = proj.get('dependencies') or {}
    for n in order:
        p = pk[n]
        d = fetch(P, proj_dir, p)
        m = load_lib_json(d)
        p['license'] = m['license']           # a path library's lib.json may have changed since locking
        feats = set(p.get('features', []))
        pub = [os.path.join(d, x) for x in _feat_list(m, feats, 'public_include')]
        dep_pub, pub_def = [], _feat_list(m, feats, 'public_defines')
        for dd in p.get('dependencies', []):
            dep_pub += built[dd.split()[0]].public_includes
            pub_def += built[dd.split()[0]].public_defines
        extra = []
        s = specs.get(n)
        if isinstance(s, dict):
            extra = list(s.get('cflags', []))
        flags = P.base_cflags(tc) + ['-O2', '-DPINSTANT=1', '-DPINSTANT_LIB=1']
        for inc in _feat_list(m, feats, 'include'):
            flags += ['-I', os.path.join(d, inc)]
        for inc in pub + dep_pub:
            flags += ['-isystem', inc]
        flags += ['-D' + x for x in _feat_list(m, feats, 'defines') + pub_def]
        flags += _feat_list(m, feats, 'cflags') + extra
        srcs = lib_sources(d, m, feats)
        if p.get('source') == 'path':
            out = os.path.join(proj_dir, 'build', 'deps', n)
            hdr = P.newest(P.sdk_headers() + glob.glob(os.path.join(d, '**', '*.h'), recursive=True) +
                           [os.path.join(d, 'lib.json')] + [b.archive for b in (built[x.split()[0]] for x in
                                                                               p.get('dependencies', []))])
        else:
            key = hashlib.sha256(json.dumps([p['sha256'], sorted(feats), P.sdk_version(), sdk_header_hash(P),
                                             tc.version(), P.TARGET, extra]).encode()
                                 ).hexdigest()[:24]
            out = os.path.join(home(), 'libs', 'build', f'{n}-{p["version"]}-r{p["revision"]}-{key}')
            hdr = 0
        archive = os.path.join(out, f'lib{n}.a')
        if p.get('source') != 'path' and os.path.isfile(archive):
            built[n] = Built(p, d, m, archive, pub + dep_pub, pub_def)
            continue
        objs = []
        changed = not os.path.isfile(archive)
        for src in srcs:
            rel = os.path.relpath(src, d).replace(os.sep, '_').replace('..', 'up')
            o = os.path.join(out, 'obj', rel + '.o')
            if P.compile_one(tc, src, o, flags, hdr, m.get('cxx_std', 'c++17')):
                changed = True
            objs.append(o)
        if changed or P.newest(objs) > os.path.getmtime(archive):
            if os.path.exists(archive):
                os.remove(archive)
            print(f'  ar  lib{n}.a ({p["version"]}-r{p["revision"]})')
            P.run([tc.ar, 'rcs', archive + '.tmp'] + objs)
            os.replace(archive + '.tmp', archive)
        built[n] = Built(p, d, m, archive, pub + dep_pub, pub_def)
    return [built[n] for n in reversed(order)]


def effective_abi_min_minor(P, proj, lock):
    """A library's abi_min_minor raises the game's (only matters if the game lowered its own)."""
    b = proj['build']
    if 'abi_min_minor' not in b:
        return None
    need = max([0] + [int(p.get('abi_min_minor') or 0) for p in lock.get('packages', [])])
    if need > int(b['abi_min_minor']):
        who = [p['name'] for p in lock['packages'] if int(p.get('abi_min_minor') or 0) == need]
        print(f'pin: note: build.abi_min_minor raised {b["abi_min_minor"]} -> {need} for {", ".join(who)}',
              file=sys.stderr)
        b['abi_min_minor'] = need
    return b['abi_min_minor']


# ------------------------------------------------------------------ packaging hooks
def stage_licences(proj, pkg_dir):
    """licenses/<lib>/... + licenses/CREDITS.txt for every linked library; relink/ for LGPL ones."""
    info = proj.get('_libs')
    if not info or not info['built']:
        return
    lic = os.path.join(pkg_dir, 'licenses')
    os.makedirs(lic, exist_ok=True)
    lines = ['Libraries linked into this program (pin.lock):', '']
    for b in sorted(info['built'], key=lambda b: b.p['name']):
        m, n = b.meta, b.p['name']
        dst = os.path.join(lic, n)
        os.makedirs(dst, exist_ok=True)
        for lf in m.get('license_files', []):
            src = os.path.join(b.dir, *lf.split('/'))
            if os.path.isfile(src):
                shutil.copy2(src, os.path.join(dst, os.path.basename(lf)))
        lines.append(f'{n} {b.p["version"]} (pinstant port r{b.p["revision"]}) - {m["license"]}')
        lines.append(f'    {m.get("attribution", "")}')
        if m.get('homepage'):
            lines.append(f'    {m["homepage"]}')
    with open(os.path.join(lic, 'CREDITS.txt'), 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(lines) + '\n')
    lgpl = info.get('lgpl') or []
    if lgpl and info.get('link'):
        stage_relink(proj, pkg_dir, info, lgpl)


def stage_relink(proj, pkg_dir, info, lgpl):
    rl = os.path.join(pkg_dir, 'relink')
    os.makedirs(os.path.join(rl, 'obj'), exist_ok=True)
    os.makedirs(os.path.join(rl, 'lib'), exist_ok=True)
    link = info['link']
    for o in link['objs']:
        shutil.copy2(o, os.path.join(rl, 'obj', os.path.basename(o)))
    lg = {d['name'] for d in lgpl}
    for b in info['built']:
        if b.p['name'] not in lg:
            shutil.copy2(b.archive, os.path.join(rl, 'lib', os.path.basename(b.archive)))
    names = ', '.join(sorted(lg))
    with open(os.path.join(rl, 'README.txt'), 'w', encoding='utf-8', newline='\n') as f:
        f.write(f"""This program statically links LGPL code ({names}).
To use a modified version of it, rebuild that library (its source is linked from
licenses/CREDITS.txt) with the same Pinstant SDK ({link['sdk']}) and relink:

  ld.lld -pie --no-dynamic-linker -z max-page-size=4096 -z norelro --pack-dyn-relocs=none \\
    --gc-sections --hash-style=sysv -nostdlib -T <sdk>/ldscripts/pinstant.ld -e _pin_start \\
    -o game.elf obj/*.o --start-group <your lib*.a> lib/*.a {' '.join(link['sdk_libs'])} --end-group {' '.join(link.get('ldflags', []))}

obj/ holds this program's object files, lib/ its other libraries; the SDK libraries
(libpin, libc, libm, ...) are in <sdk>/lib/aarch64 (MIT).
""")


def vendor_libs(P, proj_dir, proj):
    lock = resolve_project(P, proj_dir, proj)
    dst = os.path.join(proj_dir, 'pinstant-sdk', 'libs')
    os.makedirs(dst, exist_ok=True)
    n = 0
    for p in lock.get('packages', []):
        if p.get('source') != 'registry':
            continue
        fetch(P, proj_dir, p)
        fname = f'{p["name"]}-{p["version"]}-r{p["revision"]}.tar.zst'
        src = os.path.join(os.path.dirname(src_cache_dir(p['name'], p['version'], p['revision'])), fname)
        if not os.path.isfile(src):          # extracted from a vendored copy earlier
            continue
        shutil.copy2(src, os.path.join(dst, fname))
        n += 1
    print(f'pin: {n} library archive(s) copied to {dst} (pin build uses them offline; sha256 checked)')


# ------------------------------------------------------------------ commands
def parse_add_spec(s):
    m = re.match(r'^([a-z0-9][a-z0-9_-]*)(?:@(.+))?$', s)
    if not m:
        raise SystemExit(f'pin add: bad spec {s!r} (name or name@range, e.g. lua@~5.4)')
    if m.group(2):
        semver.parse_req(m.group(2))
    return m.group(1), m.group(2)


def save_project(proj_dir, proj):
    clean = {k: v for k, v in proj.items() if not k.startswith('_')}
    p = os.path.join(proj_dir, 'pin.json')
    with open(p + '.tmp', 'w', encoding='utf-8', newline='\n') as f:
        json.dump(clean, f, indent=2, ensure_ascii=False)
        f.write('\n')
    os.replace(p + '.tmp', p)


def cmd_add(P, a):
    proj_dir = os.path.abspath(a.dir)
    proj = P.load_project(proj_dir)
    deps = proj.setdefault('dependencies', {})
    for s in a.specs:
        name, req = parse_add_spec(s)
        if a.path:
            spec = {'path': a.path.replace(os.sep, '/')}
        else:
            if req is None:
                r = Resolver(P, proj_dir, proj)
                cs = r.candidates(name, '*')
                if not cs:
                    raise SystemExit(f'pin add: {name} has no version for SDK {r.sdk}')
                req = '^' + cs[0].version
            spec = req
        if a.features or a.no_default_features:
            spec = {'version': spec} if isinstance(spec, str) else spec
            if a.features:
                spec['features'] = sorted(set(x.strip() for x in a.features.split(',') if x.strip()))
            if a.no_default_features:
                spec['default-features'] = False
        deps[name] = spec
        print(f'pin: {name} = {json.dumps(spec)}')
    lock = resolve_project(P, proj_dir, proj, update={parse_add_spec(s)[0] for s in a.specs})
    save_project(proj_dir, proj)
    for p in lock['packages']:
        fetch(P, proj_dir, p)
    license_report(proj, lock['packages'], strict=False)


def cmd_remove(P, a):
    proj_dir = os.path.abspath(a.dir)
    proj = P.load_project(proj_dir)
    deps = proj.get('dependencies') or {}
    for n in a.names:
        if n not in deps:
            raise SystemExit(f'pin remove: {n} is not a dependency (pin libs)')
        del deps[n]
    if not deps:
        proj.pop('dependencies', None)
    save_project(proj_dir, proj)
    resolve_project(P, proj_dir, proj, force=True)


def cmd_update(P, a):
    proj_dir = os.path.abspath(a.dir)
    proj = P.load_project(proj_dir)
    names = set(a.names)
    for n in names:
        if n not in {p['name'] for p in (read_lock(proj_dir) or {}).get('packages', [])}:
            raise SystemExit(f'pin update: {n} is not in {LOCK}')
    lock = resolve_project(P, proj_dir, proj, update=names or set())
    print(f'pin: {len(lock["packages"])} librar{"y" if len(lock["packages"]) == 1 else "ies"} locked')


def cmd_libs(P, a):
    proj_dir = os.path.abspath(a.dir)
    proj = P.load_project(proj_dir)
    lock = resolve_project(P, proj_dir, proj, quiet=True)
    pk = {p['name']: p for p in lock['packages']}
    if not pk:
        print('no libraries (pin add <name>)')
        return
    if a.tree:
        def show(n, depth, seen):
            p = pk[n]
            print('  ' * depth + f'{n} {p["version"]}-r{p["revision"]}  [{p["license"]}]'
                  + (f'  features: {",".join(p["features"])}' if p.get('features') else ''))
            if n in seen:
                return
            for d in p.get('dependencies', []):
                show(d.split()[0], depth + 1, seen | {n})
        for n in sorted(proj.get('dependencies') or {}):
            show(n, 0, set())
    else:
        for n, p in sorted(pk.items()):
            src = p.get('path') if p.get('source') == 'path' else (p.get('registry') or {}).get('url', '')
            print(f'{n:16s} {p["version"]}-r{p["revision"]:<4} {p["license"]:24s} {src}')
    license_report(proj, lock['packages'], strict=False)


def cmd_search(P, a):
    for l in Registry(P).search(' '.join(a.words)):
        lt = l.get('latest') or {}
        print(f'{l["name"]:16s} {lt.get("version", "-"):10s} {l.get("license") or "-":20s} {l["description"]}')


def cmd_info(P, a):
    j = Registry(P).index(a.name)
    print(f'{j["name"]}: {j["description"]}\n  licence {j.get("license")}, owner {j.get("owner")}, '
          f'{j.get("homepage") or ""}')
    for v in j['versions']:
        tested = ', '.join(f'{s} {c["result"]}' for s, c in sorted((v.get('compat') or {}).items())) or 'not yet'
        print(f'  {v["version"]}-r{v["revision"]}{" (yanked)" if v["yanked"] else ""}  SDK {v["sdk"]}  '
              f'tested: {tested}  deps: {", ".join(v["dependencies"]) or "-"}')


# ------------------------------------------------------------------ library authors
def cmd_lib(P, a):
    d = os.path.abspath(a.dir)
    if a.sub == 'new':
        return lib_new(P, d, a.name)
    if a.sub == 'package':
        return lib_package(P, d)
    if a.sub in ('build', 'test'):
        return lib_test(P, d, link=a.sub == 'test')


def lib_new(P, d, name):
    if not name or not NAME_RE.match(name):
        raise SystemExit('pin lib new NAME [DIR]: NAME is [a-z0-9_-]')
    if os.path.exists(os.path.join(d, 'lib.json')):
        raise SystemExit(f'pin: {d}/lib.json exists')
    os.makedirs(os.path.join(d, 'src'), exist_ok=True)
    os.makedirs(os.path.join(d, 'include'), exist_ok=True)
    os.makedirs(os.path.join(d, 'test'), exist_ok=True)
    m = {'name': name, 'version': '0.1.0', 'revision': 1, 'description': '', 'license': 'MIT',
         'license_files': ['LICENSE'], 'attribution': f'{name}, Copyright (c) <year> <authors>',
         'homepage': '', 'lang': 'c', 'sdk': f'>={".".join(P.sdk_version().split(".")[:2])}, <{int(P.sdk_version().split(".")[0]) + 1}.0',
         'abi_min_minor': 0, 'sources': ['src/*.c'], 'include': ['src'], 'public_include': ['include'],
         'defines': [], 'cflags': [], 'features': {'default': []}, 'dependencies': {},
         'tests': {'target': ['test/smoke.c']}}
    with open(os.path.join(d, 'lib.json'), 'w', encoding='utf-8', newline='\n') as f:
        json.dump(m, f, indent=2)
        f.write('\n')
    with open(os.path.join(d, 'include', f'{name}.h'), 'w', newline='\n') as f:
        f.write(f'#pragma once\nint {name}_answer(void);\n')
    with open(os.path.join(d, 'src', f'{name}.c'), 'w', newline='\n') as f:
        f.write(f'#include <{name}.h>\nint {name}_answer(void) {{ return 42; }}\n')
    with open(os.path.join(d, 'test', 'smoke.c'), 'w', newline='\n') as f:
        f.write(f'#include <pinstant/pin.h>\n#include <{name}.h>\n\nint pin_main(int argc, char **argv)\n{{\n'
                f'    (void)argc; (void)argv;\n    pin_log("{name}: %d", {name}_answer());\n    return 0;\n}}\n')
    with open(os.path.join(d, 'LICENSE'), 'w', newline='\n') as f:
        f.write('(put the licence text here)\n')
    print(f'pin: library {name} created in {d} (edit lib.json; pin lib test; pin lib package)')


def lib_test(P, d, link=True):
    """Build the library (and, for test, its tests.target smoke program, which must link + pass pin check)."""
    m = load_lib_json(d)
    t = (m.get('tests') or {})
    tgt = t.get('target') or []
    tgt = [tgt] if isinstance(tgt, str) else tgt
    feats = t.get('features')
    work = os.path.join(d, 'build', 'pin-lib-test')
    os.makedirs(work, exist_ok=True)
    spec = {'path': os.path.relpath(d, work).replace(os.sep, '/')}
    if feats is not None:
        spec['features'] = feats
    proj = {'sdk_min': P.sdk_version(),
            'manifest': {'id': f'org.pinstant.libtest.{m["name"].replace("_", "-")}', 'title': f'{m["name"]} test',
                         'version': 1, 'version_name': f'{m["version"]}-r{m["revision"]}',
                         'creator': {'id': 'pinstant', 'name': 'Pinstant'}, 'category': 'Tools',
                         'age_rating': {'system': 'PEGI', 'value': 3},
                         'description': f'Link test for the {m["name"]} library.', 'license': m['license'],
                         'links': [], 'media': {}},
            'build': {'sources': [os.path.join(d, x) for x in tgt] if (link and tgt) else [],
                      'stack_size': int(t.get('stack_size', 1 << 20)), 'libs': t.get('libs', [])},
            'dependencies': {m['name']: spec}}
    with open(os.path.join(work, 'pin.json'), 'w', encoding='utf-8', newline='\n') as f:
        json.dump(proj, f, indent=2)
    if not link or not tgt:
        tc = P.Toolchain()
        P.build_sdk_libs(tc)
        lock = resolve_project(P, work, proj, update=set())
        built = build_libs(P, tc, work, proj, lock)
        for b in built:
            print(f'pin: built {b.archive}')
        return
    class A:
        dir = work
        force = False
    P.cmd_art(A)            # placeholders (kept once made) + pin.json manifest.media
    P.cmd_build(A)
    print(f'pin lib test: {m["name"]} {m["version"]}-r{m["revision"]}: smoke program links and passes pin check')


def lib_package(P, d):
    m = load_lib_json(d)
    tc = P.Toolchain()
    files = []
    for root, dirs, fs in os.walk(d):
        dirs[:] = sorted(x for x in dirs if x not in PACKAGE_SKIP_DIRS and not x.startswith('.'))
        for fn in sorted(fs):
            rel = os.path.relpath(os.path.join(root, fn), d).replace(os.sep, '/')
            if rel == 'lib.json' or fn.endswith(('.tar.zst', '.pyc')) or fn.startswith('.'):
                continue
            if any(fnmatch.fnmatch(rel, p) for p in m.get('package_exclude', [])):
                continue
            files.append(rel)
    for lf in m['license_files']:
        if lf not in files:
            raise SystemExit(f'pin lib package: license file {lf} is missing')
    entries = []
    for rel in files:
        with open(os.path.join(d, *rel.split('/')), 'rb') as f:
            data = f.read()
        entries.append((rel, data))
    out = dict(m)
    clang = re.search(r'(\d+\.\d+\.\d+)', tc.version())
    out['built_with'] = {'sdk': P.sdk_core(), 'sdk_built': P.sdk_built(), 'abi': {'major': P.abi_major(), 'minor': P.abi_minor()},
                         'clang': clang.group(1) if clang else tc.version(), 'target': 'aarch64-none-elf',
                         'cpu': 'cortex-a72'}
    out['files'] = [{'path': r, 'size': len(b), 'sha256': hashlib.sha256(b).hexdigest()} for r, b in entries]
    raw = io.BytesIO()
    with tarfile.open(fileobj=raw, mode='w', format=tarfile.USTAR_FORMAT) as tf:
        for rel, data in [('lib.json', (json.dumps(out, indent=2) + '\n').encode())] + entries:
            ti = tarfile.TarInfo(rel)
            ti.size, ti.mtime, ti.mode, ti.uid, ti.gid, ti.uname, ti.gname = len(data), 0, 0o644, 0, 0, '', ''
            tf.addfile(ti, io.BytesIO(data))
    dist = os.path.join(d, 'dist')
    os.makedirs(dist, exist_ok=True)
    tar = os.path.join(dist, f'{m["name"]}-{m["version"]}-r{m["revision"]}.tar')
    with open(tar, 'wb') as f:
        f.write(raw.getvalue())
    dst = tar + '.zst'
    P.pinpkg.zstd_compress(tar, dst)
    os.remove(tar)
    print(f'pin: {dst} ({len(entries)} files, sha256 {sha256_file(dst)})')
    return dst
