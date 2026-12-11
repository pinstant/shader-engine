#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The Pinstant SDK authors
"""pin bridge: write, check, test and serve store bridges (docs/store-bridge.md).

    pin bridge new <id> [dir] [--kind web|folder] [--title T]
    pin bridge check [dir]
    pin bridge test [dir] [--folder name=path]... [--query Q] [--item ID] [--fetch] [--no-net]
    pin bridge request [dir] <path> [--folder name=path]...
    pin bridge serve [dir] [--port 8377] [--bind 0.0.0.0] [--folder name=path]...

A bridge is a folder with bridge.json and one Lua script. All of these run
the real bridge host (the C code the console links, runtime/libpinbridge)
as a PC program; nothing here re-implements it.
"""
import argparse, hashlib, io, json, os, re, shutil, subprocess, sys, tarfile, threading, urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import hostbuild  # noqa: E402

ID_RE = re.compile(r'^[a-z0-9-]+(\.[a-z0-9-]+)+$')


def die(msg):
    sys.exit('pin bridge: ' + msg)


# ------------------------------------------------------------------ work dir
def read_manifest(bdir):
    p = os.path.join(bdir, 'bridge.json')
    if not os.path.isfile(p):
        die(f'{p} not found (a bridge folder has bridge.json and a .lua script)')
    try:
        with open(p, encoding='utf-8') as f:
            return json.load(f)
    except (OSError, ValueError) as e:
        die(f'{p}: {e}')


def junction(link, target):
    """Make `link` point at folder `target` (a junction on Windows, else a symlink)."""
    if os.path.lexists(link):
        try:
            os.rmdir(link) if os.name == 'nt' else os.unlink(link)
        except OSError:
            shutil.rmtree(link, ignore_errors=True)
    if os.name == 'nt':
        import _winapi
        _winapi.CreateJunction(target, link)
    else:
        os.symlink(target, link, target_is_directory=True)


class Work:
    """A stand-in card for one bridge: the installed bridge, its cache, approved folders."""

    def __init__(self, bdir, work=None, folders=()):
        self.bdir = os.path.abspath(bdir)
        self.manifest = read_manifest(self.bdir)
        self.id = str(self.manifest.get('id', ''))
        if not ID_RE.match(self.id):
            die('bridge.json: "id" must look like org.example.bridge.name')
        self.card = os.path.abspath(work or os.path.join(os.path.expanduser('~'), '.pinstant', 'bridge-work', self.id))
        self.rel_bridge = f'pinstant/bridges/{self.id}'
        self.rel_cache = f'pinstant/cache/bridge/{self.id}'
        inst = os.path.join(self.card, *self.rel_bridge.split('/'))
        os.makedirs(inst, exist_ok=True)
        os.makedirs(os.path.join(self.card, *self.rel_cache.split('/')), exist_ok=True)
        for f in os.listdir(inst):
            os.remove(os.path.join(inst, f))
        for f in os.listdir(self.bdir):                 # "install": the package's own files
            src = os.path.join(self.bdir, f)
            if os.path.isfile(src) and (f == 'bridge.json' or f.endswith('.lua')):
                shutil.copy2(src, os.path.join(inst, f))
        self.folder_args = []
        for spec in folders:
            name, eq, path = spec.partition('=')
            if not eq or not os.path.isdir(path):
                die(f'--folder {spec}: use name=path with an existing folder')
            os.makedirs(os.path.join(self.card, 'folders'), exist_ok=True)
            junction(os.path.join(self.card, 'folders', name), os.path.abspath(path))
            self.folder_args += ['--folder', f'{name}=folders/{name}']

    @property
    def cache(self):
        return os.path.join(self.card, *self.rel_cache.split('/'))

    def run(self, mode_args, options=()):
        exe = hostbuild.host_exe()
        cmd = [exe] + self.folder_args + list(options) + [mode_args[0], self.card, self.rel_bridge, self.rel_cache] + mode_args[1:]
        return subprocess.run(cmd, capture_output=True)

    def request(self, path, method='GET', rng=None, options=()):
        """One store request. Returns (status, headers dict, body bytes, log text)."""
        args = ['request', method, path]
        if rng:
            args += [str(rng[0])] + ([str(rng[1])] if rng[1] is not None else [])
        r = self.run(args, options)
        log = r.stderr.decode('utf-8', 'replace')
        head, sep, body = r.stdout.partition(b'\n\n')
        if not sep:
            return 0, {}, b'', log
        h = dict(ln.split(': ', 1) if ': ' in ln else (ln.rstrip(':'), '') for ln in head.decode('utf-8', 'replace').split('\n'))
        return int(h.get('status', '0')), h, body, log


# --------------------------------------------------------------------- check
def static_checks(w):
    """Checks that need no interpreter. Returns a list of problems."""
    probs = []
    b = w.manifest.get('bridge') if isinstance(w.manifest.get('bridge'), dict) else {}
    script = os.path.join(w.bdir, str(b.get('script', 'bridge.lua')))
    if not os.path.isfile(script):
        return [f'the script {os.path.basename(script)} is missing']
    data = open(script, 'rb').read()
    if len(data) > (1 << 20):
        probs.append('the script is larger than 1 MiB')
    if data[:1] == b'\x1b':
        probs.append('the script is precompiled Lua; only source text is accepted')
    extra = [f for f in os.listdir(w.bdir) if os.path.isfile(os.path.join(w.bdir, f)) and f != 'bridge.json'
             and not f.endswith('.lua') and not f.startswith('.') and f.lower() not in ('readme.md', 'license', 'license.txt')]
    if extra:
        probs.append('files that do not belong in a bridge package: ' + ', '.join(sorted(extra)))
    return probs


def cmd_check(a):
    w = Work(a.dir, a.work)
    exe = hostbuild.host_exe()
    r = subprocess.run([exe, 'manifest', os.path.join(w.bdir, 'bridge.json')], capture_output=True, text=True)
    print(r.stdout.strip())
    if r.returncode:
        die('bridge.json is not valid')
    probs = static_checks(w)
    sys.path.insert(0, os.path.join(hostbuild.SDK, 'tools', 'pinpkg'))
    import pinpkg
    probs += [e for e in pinpkg.validate_manifest(read_manifest(w.bdir)) if e]       # the package rules
    for rel in pinpkg.list_files(w.bdir):
        top = rel.split('/')[0]
        if top in ('build', 'dist') or rel == 'bridge.json' or rel.startswith('.'):
            continue
        if not pinpkg.bridge_file_ok(rel, (read_manifest(w.bdir).get('bridge') or {}).get('script', 'bridge.lua')):
            print(f'note: {rel} is not part of the package (only the script, media/ art and LICENSE are)')
    r = w.run(['load'], ['--no-net'])
    out = r.stdout.decode('utf-8', 'replace').strip()
    print(out)
    if r.returncode:
        probs.append('the script does not load: ' + out)
    for p in probs:
        print('problem: ' + p)
    if probs:
        sys.exit(1)
    print('check: OK')


# ------------------------------------------------------------------- package
def stage_package(bdir, out=None):
    """A bridge folder (bridge.json, the script, media/) -> a staged package
    folder with manifest.json. Returns the folder."""
    import shutil
    m = read_manifest(bdir)
    script = (m.get('bridge') or {}).get('script', 'bridge.lua')
    stage = out or os.path.join(bdir, 'build', 'pkg')
    shutil.rmtree(stage, ignore_errors=True)
    os.makedirs(stage)
    if not os.path.isfile(os.path.join(bdir, script)):
        die(f'{script} not found in {bdir}')
    shutil.copyfile(os.path.join(bdir, script), os.path.join(stage, script))
    for extra in ('LICENSE', 'LICENSE.txt'):
        if os.path.isfile(os.path.join(bdir, extra)):
            shutil.copyfile(os.path.join(bdir, extra), os.path.join(stage, extra))
    for key, rel in (m.get('media') or {}).items():
        src = os.path.join(bdir, rel) if isinstance(rel, str) else ''
        if not os.path.isfile(src):
            die(f'media.{key}: {rel} not found')
        os.makedirs(os.path.dirname(os.path.join(stage, rel)), exist_ok=True)
        shutil.copyfile(src, os.path.join(stage, rel))
    m.pop('files', None)
    with open(os.path.join(stage, 'manifest.json'), 'w', encoding='utf-8', newline='\n') as f:
        json.dump(m, f, indent=2, ensure_ascii=False)
        f.write('\n')
    return stage


def cmd_package(a):
    """Check the bridge, then build dist/<id>-<version>.tar.zst (type "bridge")."""
    sys.path.insert(0, os.path.join(hostbuild.SDK, 'tools', 'pinpkg'))
    import pinpkg
    bdir = os.path.abspath(a.dir)
    cmd_check(a)
    stage = stage_package(bdir)
    try:
        pkg, m = pinpkg.build_package(stage, a.out or os.path.join(bdir, 'dist'))
    except pinpkg.PackageError as e:
        die(str(e))
    print(f'pin bridge: {m["id"]} v{m["version"]} -> {pkg}')
    return pkg, m


# ---------------------------------------------------------------------- test
def read_package(path):
    """Unpack a .tar.zst in memory. Returns (first member name, manifest dict, {name: bytes})."""
    import zstandard
    raw = zstandard.ZstdDecompressor().decompress(open(path, 'rb').read(), max_output_size=1 << 30)
    tf = tarfile.open(fileobj=io.BytesIO(raw))
    names, files = [], {}
    for m in tf.getmembers():
        names.append(m.name)
        files[m.name] = tf.extractfile(m).read()
    return names, json.loads(files['manifest.json']), files


def verify_package(path, expect_sha, expect_size):
    """Returns a list of problems with a bridge-built package."""
    probs = []
    data = open(path, 'rb').read()
    if len(data) != expect_size:
        probs.append(f'size {len(data)} != announced {expect_size}')
    if hashlib.sha256(data).hexdigest() != expect_sha:
        probs.append('sha256 differs from the announced one')
    names, man, files = read_package(path)
    if names[0] != 'manifest.json':
        probs.append('manifest.json is not the first member')
    if names[1:] != sorted(names[1:]):
        probs.append('members are not sorted by path')
    for banned in ('entry', 'permissions', 'sdk_api', 'abi', 'provides'):
        if banned in man:
            probs.append(f'the manifest has "{banned}"')
    if man.get('type') != 'game' or 'format' not in man.get('requires', {}) or not man.get('content'):
        probs.append('the manifest is not an engine-run game (type game, requires.format, content)')
    listed = {f['path']: f for f in man.get('files', [])}
    if set(listed) != set(names[1:]):
        probs.append('manifest files[] and the archive members differ')
    for n, f in listed.items():
        d = files.get(n, b'')
        if len(d) != f['size'] or hashlib.sha256(d).hexdigest() != f['sha256']:
            probs.append(f'{n}: size or sha256 differs from the manifest')
    for c in man.get('content', []):
        if c not in listed:
            probs.append(f'content file {c} is not in the package')
    return probs, man, names


def cmd_test(a):
    w = Work(a.dir, a.work, a.folder)
    opts = ['--no-net'] if a.no_net else []
    fails = 0

    def step(what, path, want=200):
        nonlocal fails
        st, h, body, log = w.request(path, options=opts)
        ok = st == want
        print(('ok   ' if ok else 'FAIL ') + f'{what}: GET {path} -> {st}')
        if a.verbose or not ok:
            sys.stdout.write(''.join('       ' + ln + '\n' for ln in log.strip().splitlines()))
            if not ok:
                print('       ' + body[:400].decode('utf-8', 'replace'))
        fails += not ok
        try:
            return json.loads(body) if ok and h.get('content-type') == 'application/json' else None
        except ValueError:
            fails += 1
            print('FAIL the answer is not JSON')
            return None

    store = step('store identity', '/api/v1/store')
    if store:
        print(f'       name "{store["name"]}", store_id {store["store_id"]}, formats {", ".join(store["bridge"]["formats"])}')
    cats = step('sections', '/api/v1/categories')
    if cats:
        print('       ' + (', '.join(c['name'] for c in cats['categories']) or '(none)'))
    q = urllib.parse.quote(a.query or '')
    games = step('list', f'/api/v1/games?per_page=100&q={q}&category=&creator=')
    items = games['games'] if games else []
    if games:
        print(f'       {len(items)} item(s) on page 1 of {games["pages"]}, total {games["total"]}')
        for g in items[:a.show]:
            print(f'         {g["id"]}  "{g["title"]}"  {g["requires"]["format"]}  v{g["latest_version"]}'
                  + (f'  licence {g["license"]}' if g.get('license') else ''))
    pid = a.item or (items[0]['id'] if items else None)
    if pid and '.' not in pid:
        pid = f'{w.manifest["bridge"]["id_prefix"]}.{pid}'
    if pid:
        d = step('detail', f'/api/v1/games/{pid}')
        if d and d.get('full') is not None:
            fails += 1
            print('FAIL a plain detail request must not build the package')
        if a.fetch:
            d = step('prepare (fetch + package)', f'/api/v1/games/{pid}?prepare=1')
            full = d.get('full') if d else None
            if not full:
                fails += 1
                print('FAIL no package was built')
            else:
                pkg = os.path.join(w.cache, 'pkg', os.path.basename(full['url']))
                probs, man, names = verify_package(pkg, full['sha256'], full['size'])
                for p in probs:
                    print('FAIL package: ' + p)
                fails += len(probs)
                st, h, body, _ = w.request(full['url'], options=opts)
                st2, h2, part, _ = w.request(full['url'], rng=(5, 20), options=opts)
                good = st == 200 and hashlib.sha256(body).hexdigest() == full['sha256'] and st2 == 206 and part == body[5:21]
                print(('ok   ' if good else 'FAIL ') + f'download {full["url"]} ({full["size"]} bytes) and a ranged read')
                fails += not good
                if not probs:
                    print(f'ok   package: {", ".join(names)}')
                    print(f'       id {man["id"]}, version {man["version"]}, requires {man["requires"]["format"]}, '
                          f'content {man["content"]}, sha256 {full["sha256"][:16]}...')
                    print(f'       kept at {pkg}')
                up = step('update plan', f'/api/v1/games/{pid}/update?from=0')
                if up and (up.get('latest') != full['version'] or not up.get('full')):
                    fails += 1
                    print('FAIL the update plan does not offer the package')
    elif not a.item:
        print('note: the list is empty, so detail and fetch were not tried')
    step('unknown path', '/api/v1/me/library', want=404)
    print('test: ' + ('OK' if not fails else f'{fails} FAILED'))
    sys.exit(1 if fails else 0)


def cmd_request(a):
    w = Work(a.dir, a.work, a.folder)
    st, h, body, log = w.request(a.path, options=(['--no-net'] if a.no_net else []) + (['--prepare-on-detail'] if a.prepare_on_detail else []))
    sys.stderr.write(log)
    print(f'HTTP {st}  {h.get("content-type", "")}  {h.get("content-length", "")} bytes')
    if h.get('content-type') == 'application/json':
        try:
            print(json.dumps(json.loads(body), indent=1)[:a.max])
            return
        except ValueError:
            pass
    sys.stdout.write(body[:a.max].decode('utf-8', 'replace') + '\n')


# --------------------------------------------------------------------- serve
def lan_address():
    import socket
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(('192.0.2.1', 9))          # no packet is sent; this only picks the outgoing interface
        return s.getsockname()[0]
    except OSError:
        return '127.0.0.1'
    finally:
        s.close()


def cmd_serve(a):
    w = Work(a.dir, a.work, a.folder)
    host = a.host or lan_address()
    url = f'http://{host}:{a.port}'
    lock = threading.Lock()                   # one request at a time: they share the cache
    opts = ['--store-url', url, '--prepare-on-detail'] + (['--no-net'] if a.no_net else [])

    class Handler(BaseHTTPRequestHandler):
        protocol_version = 'HTTP/1.1'

        def answer(self, head_only):
            rng = None
            m = re.match(r'bytes=(\d+)-(\d*)$', self.headers.get('Range', ''))
            if m:
                rng = (int(m.group(1)), int(m.group(2)) if m.group(2) else None)
            with lock:
                st, h, body, log = w.request(self.path, 'HEAD' if head_only else 'GET', rng, opts)
            if not st:
                st, h, body = 502, {'content-type': 'application/json'}, b'{"error":"the bridge host failed","code":"bridge_error"}'
            sys.stderr.write(log if a.verbose else ''.join(l + '\n' for l in log.splitlines() if 'prepared' in l or 'script' in l))
            self.send_response(st)
            self.send_header('Content-Type', h.get('content-type') or 'application/octet-stream')
            self.send_header('Content-Length', h.get('content-length', str(len(body))) if head_only else str(len(body)))
            if st == 206:
                a0 = int(h.get('range-start', '0'))
                self.send_header('Content-Range', f'bytes {a0}-{a0 + len(body) - 1}/{h.get("total-size", "*")}')
            if h.get('etag'):
                self.send_header('ETag', h['etag'])
                self.send_header('Accept-Ranges', 'bytes')
            self.end_headers()
            if not head_only:
                self.wfile.write(body)

        def do_GET(self):
            self.answer(False)

        def do_HEAD(self):
            self.answer(True)

        def do_POST(self):
            n = int(self.headers.get('Content-Length') or 0)
            self.rfile.read(n)
            body = b'{"error":"A bridge store is read-only.","code":"not_found"}'
            self.send_response(404)
            self.send_header('Content-Type', 'application/json')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        do_PUT = do_DELETE = do_POST

        def log_message(self, fmt, *args):
            sys.stderr.write('%s  %s\n' % (self.address_string(), fmt % args))

    hostbuild.host_exe()
    class Server(ThreadingHTTPServer):
        def handle_error(self, request, client_address):
            if not isinstance(sys.exc_info()[1], ConnectionError):   # a console closing its connection is normal
                super().handle_error(request, client_address)
    srv = Server((a.bind, a.port), Handler)
    print(f'Serving the bridge "{w.manifest.get("title", w.id)}" as a store at {url}')
    print('On the console: Settings > Stores > Add a store, and enter that address.')
    print('The console and this PC must be on the same network. Press Ctrl+C to stop.')
    print(f'(work folder: {w.card})')
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        print('stopped')


# ----------------------------------------------------------------------- new
NEW_JSON = '''{
  "id": "%(id)s",
  "type": "bridge",
  "title": "%(title)s",
  "version": 1,
  "version_name": "0.1.0",
  "creator": { "id": "you", "name": "You" },
  "description": "What this bridge shows, in one or two sentences.",
  "license": "MIT",
  "bridge": {
    "api": 1,
    "script": "bridge.lua",
    "delivers": ["data"],
    "formats": ["nes"],
    "id_prefix": "bridged.%(short)s",
    "hosts": %(hosts)s,
    "folders": %(folders)s,
    "check_hours": 24
  }
}
'''

NEW_WEB = '''-- %(title)s: a store bridge (docs/store-bridge.md).
-- The host calls these four functions. Only the hosts listed in bridge.json
-- can be reached, over https.

local API = "https://api.example.org"      -- must be in bridge.json "hosts"

-- One entry of the source -> one store item.
local function item(e)
  return {
    id = util.slug(e.id),                  -- a-z, 0-9 and '-', at most 33 characters
    title = e.title,
    format = "nes",                        -- one of bridge.json "formats"
    version = e.version or 1,              -- raise it when the file changes
    creator = e.author,
    license = e.license,                   -- shown when the source gives one
    description = e.description,
    art = { icon = e.image },              -- only addresses on declared hosts are kept
  }
end

function info()
  return { name = "%(title)s", home = "https://example.org", sections = { "All" } }
end

function list(q)                           -- q = { page, query, section, format }
  local r, err = http.get(API .. "/games?page=" .. q.page .. "&q=" .. util.urlencode(q.query or ""))
  if not r or r.status ~= 200 then error("the source did not answer: " .. tostring(err or r.status)) end
  local data = json.decode(r.body)
  local items = {}
  for _, e in ipairs(data.games or {}) do items[#items + 1] = item(e) end
  return { items = items, pages = data.pages or 1, total = data.total }
end

function detail(id)
  local r = http.get(API .. "/games/" .. id)
  if r and r.status == 200 then return item(json.decode(r.body)) end
end

function fetch(id, pkg)                    -- the bytes go straight into the package
  assert(pkg:add_url("content/" .. id .. ".nes", API .. "/games/" .. id .. "/file"))
end
'''

NEW_FOLDER = '''-- %(title)s: a store bridge over a folder (docs/store-bridge.md).
-- "games" must be listed in bridge.json "folders", and the user approves
-- which real folder it is.

local function scan()
  local out = {}
  for _, f in ipairs(assert(files.list("games"))) do
    if not f.dir and f.ext == "nes" then
      out[#out + 1] = { id = util.slug(f.stem):sub(1, 26) .. "-" .. util.sha256(f.name):sub(1, 6),
                        title = f.stem, format = "nes", size = f.size,
                        version = f.mtime > 0 and f.mtime or 1, file = f.name }
    end
  end
  return out
end

function info() return { name = "%(title)s", sections = { "All" } } end

function list(q)
  local items = {}
  for _, it in ipairs(scan()) do
    if not q.query or it.title:lower():find(q.query:lower(), 1, true) then items[#items + 1] = it end
  end
  return { items = items, pages = 1, total = #items }
end

function detail(id)
  for _, it in ipairs(scan()) do if it.id == id then return it end end
end

function fetch(id, pkg)
  local it = assert(detail(id), "no such file")
  assert(pkg:add_file("content/" .. it.id .. ".nes", "games", it.file))
end
'''


def cmd_new(a):
    if not ID_RE.match(a.id) or len(a.id) > 64:
        die('the id must look like org.example.bridge.name (lowercase, digits, "-", dots)')
    short = re.sub(r'[^a-z0-9-]', '-', a.id.split('.')[-1])[:20]
    target = os.path.abspath(a.target or short)
    if os.path.exists(target) and os.listdir(target):
        die(f'{target} exists and is not empty')
    os.makedirs(target, exist_ok=True)
    v = {'id': a.id, 'title': (a.title or short.replace('-', ' ').title()).replace('"', "'"), 'short': short,
         'hosts': '["api.example.org", "example.org"]' if a.kind == 'web' else '[]',
         'folders': '[]' if a.kind == 'web' else '["games"]'}
    with open(os.path.join(target, 'bridge.json'), 'w', encoding='utf-8', newline='\n') as f:
        f.write(NEW_JSON % v)
    with open(os.path.join(target, 'bridge.lua'), 'w', encoding='utf-8', newline='\n') as f:
        f.write((NEW_WEB if a.kind == 'web' else NEW_FOLDER) % v)
    print(f'created {target}')
    print('next: edit bridge.json and bridge.lua, then')
    print(f'  pin bridge check {a.target or short}')
    print(f'  pin bridge test {a.target or short}' + (' --folder games=<a folder of .nes files>' if a.kind == 'folder' else '') + ' --fetch')


# ---------------------------------------------------------------------- main
def main(argv=None):
    ap = argparse.ArgumentParser(prog='pin bridge', description='write, check, test and serve store bridges')
    sub = ap.add_subparsers(dest='cmd', required=True)

    def common(p, folders=True):
        p.add_argument('dir', nargs='?', default='.')
        p.add_argument('--work', help='work folder (default: ~/.pinstant/bridge-work/<id>)')
        p.add_argument('-v', '--verbose', action='store_true')
        if folders:
            p.add_argument('--folder', action='append', default=[], metavar='NAME=PATH',
                           help='approve a source folder declared in bridge.json')
            p.add_argument('--no-net', action='store_true', help='no outbound network')

    p = sub.add_parser('new', help='start a bridge from a template')
    p.add_argument('id'); p.add_argument('target', nargs='?')
    p.add_argument('--kind', choices=['web', 'folder'], default='web'); p.add_argument('--title')
    p = sub.add_parser('check', help='validate bridge.json and load the script'); common(p, False)
    p = sub.add_parser('package', help='check, then build the bridge package (dist/<id>-<version>.tar.zst)'); common(p, False)
    p.add_argument('-o', '--out', help='output folder (default: <dir>/dist)')
    p = sub.add_parser('test', help='run the store requests a console makes and verify the answers'); common(p)
    p.add_argument('--query'); p.add_argument('--item', help='item id to look at (default: the first listed)')
    p.add_argument('--fetch', action='store_true', help='also build and verify the package')
    p.add_argument('--show', type=int, default=8, help='items to print')
    p = sub.add_parser('request', help='one raw store request, e.g. "/api/v1/games?q=x"'); common(p)
    p.add_argument('path'); p.add_argument('--max', type=int, default=4000)
    p.add_argument('--prepare-on-detail', action='store_true')
    p = sub.add_parser('serve', help='serve the bridge as a store on the LAN'); common(p)
    p.add_argument('--port', type=int, default=8377); p.add_argument('--bind', default='0.0.0.0')
    p.add_argument('--host', help='address consoles use to reach this PC (default: this PC\'s LAN address)')
    a = ap.parse_args(argv)
    {'new': cmd_new, 'check': cmd_check, 'package': cmd_package, 'test': cmd_test, 'request': cmd_request, 'serve': cmd_serve}[a.cmd](a)


if __name__ == '__main__':
    main()
