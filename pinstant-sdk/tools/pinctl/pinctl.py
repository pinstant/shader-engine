#!/usr/bin/env python3
"""pinctl - control and debug a Pinstant console over the LAN (remote tools).

  pinctl pair [ip[:port]] [--name N] pair this PC (type the code the console shows)
  pinctl status                      versions, fps, temperature, memory, network
  pinctl perf                        frame rate / frame time / network counters
  pinctl logs [-f] [--all]           kernel log (-f follows it live)
  pinctl shot out.png [--scale 2]    screenshot (PNG, or .ppm)
  pinctl key <key> [--down|--up] [--mods ctrl,shift] [--hold MS]
                                     key press: enter, esc, home, f3, a..z, up, 0x4a ...
  pinctl pad <button>                a b x y start back guide up down left right
  pinctl deploy-os kernel8.img [--direct] [--no-reboot]
  pinctl deploy-os --image boot.img|kernel8.img [--firmware DIR]
                                     boot.img A/B (kernel built with USE_BOOTIMG=1): to tryboot.img + tryboot
                                     to os/next + tryboot (--direct: os/current + reboot)
  pinctl deploy-shell pkg.tar.zst    to the card inbox and install (also deploy-app)
  pinctl launch <id> [--defer]       direct dashboard launch (or explicit legacy queue)
  pinctl ui TARGET [ID] | ui --list  navigate dashboard/settings/Home overlay
  pinctl ls <sys:/path|card:/path>   list a directory
  pinctl get <remote> [local|-]      download a file (- = stdout)
  pinctl put <local> <remote>        upload a file (atomic: .tmp then rename)
  pinctl rm <remote>                 delete a file
  pinctl reboot [--tryboot]          reboot (tryboot: boot os/next once)
  pinctl tokens | revoke <id>        list / revoke paired PCs
  pinctl view                        a one-time code for the remote viewer (browser, /view)
  pinctl status [--brief]            JSON, plus (stderr) who is using it: the program on screen,
                                     what's behind it, seconds since a real keyboard / pad / mouse
  pinctl hello                       is the service there? (no pairing needed)

The console is found as pinstant.local (mDNS) unless --host (or PINCTL_HOST)
says otherwise. Tokens live in ~/.config/pinstant/pinctl.json (Windows:
%APPDATA%\\pinstant\\pinctl.json), one per host. Protocol:
docs/remote-tools.md. Python 3.8+, standard library only.

SPDX-License-Identifier: MIT
Copyright (c) 2026 The Pinstant SDK authors
"""
import argparse
import base64
import http.client
import json
import math
import os
import socket
import struct
import subprocess
import sys
import tempfile
import time
import zlib

PORT = 7800
DEFAULT_HOST = 'pinstant.local'


# ------------------------------------------------------------------ config --
def cfg_path():
    if os.name == 'nt' and os.environ.get('APPDATA'):
        return os.path.join(os.environ['APPDATA'], 'pinstant', 'pinctl.json')
    base = os.environ.get('XDG_CONFIG_HOME') or os.path.join(os.path.expanduser('~'), '.config')
    return os.path.join(base, 'pinstant', 'pinctl.json')


def cfg_load():
    try:
        with open(cfg_path(), encoding='utf-8') as f:
            return json.load(f)
    except (OSError, ValueError):
        return {'hosts': {}}


def cfg_save(c):
    p = cfg_path()
    os.makedirs(os.path.dirname(p), exist_ok=True)
    tmp = p + '.tmp'
    with open(tmp, 'w', encoding='utf-8') as f:
        json.dump(c, f, indent=2)
    if os.name != 'nt':
        os.chmod(tmp, 0o600)
    os.replace(tmp, p)


# ------------------------------------------------------------------- mDNS ---
def _local_ipv4():
    """This PC's IPv4 addresses, the default-route one first."""
    ips = []
    for probe in ('192.168.1.1', '8.8.8.8'):
        try:
            u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            u.connect((probe, 9))
            ips.append(u.getsockname()[0])
            u.close()
        except OSError:
            pass
    try:
        ips += [ai[4][0] for ai in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET)]
    except OSError:
        pass
    out = []
    for ip in ips:
        if ip not in out and not ip.startswith('127.'):
            out.append(ip)
    return out


def mdns_resolve(name, timeout=2.0):
    """One-shot mDNS A query, sent out of every local interface.

    Multicast left alone goes out of whichever adapter the OS picks (often a
    WSL / Hyper-V one), so each interface gets its own socket with
    IP_MULTICAST_IF set and the group joined there. QM queries: the console
    answers to the group, which host firewalls let in (a unicast reply to a
    multicast query is often dropped)."""
    import select
    q = struct.pack('>HHHHHH', 0, 0, 1, 0, 0, 0)
    for label in name.rstrip('.').split('.'):
        q += bytes([len(label)]) + label.encode()
    q += b'\0' + struct.pack('>HH', 1, 0x0001)
    socks = []
    for ip in _local_ipv4() or ['0.0.0.0']:
        try:
            s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
            s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            s.bind((ip, 0))
            s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, 255)
            s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF, socket.inet_aton(ip))
            try:
                s.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP,
                             socket.inet_aton('224.0.0.251') + socket.inet_aton(ip))
            except OSError:
                pass
            socks.append(s)
        except OSError:
            pass
    try:
        end, nxt = time.time() + timeout, 0
        while time.time() < end:
            if time.time() >= nxt:
                for s in socks:
                    try:
                        s.sendto(q, ('224.0.0.251', 5353))
                    except OSError:
                        pass
                nxt = time.time() + 0.5
            r, _, _ = select.select(socks, [], [], 0.1)
            for s in r:
                try:
                    data, _ = s.recvfrom(1500)
                except OSError:
                    continue
                ip = _parse_a(data, name)
                if ip:
                    return ip
    finally:
        for s in socks:
            s.close()
    return None


def _read_name(d, off):
    labels, jumped, end = [], False, off
    for _ in range(64):
        n = d[off]
        if n == 0:
            off += 1
            break
        if n & 0xC0 == 0xC0:
            if not jumped:
                end = off + 2
            off = ((n & 0x3F) << 8) | d[off + 1]
            jumped = True
            continue
        labels.append(d[off + 1:off + 1 + n].decode(errors='replace'))
        off += 1 + n
    return '.'.join(labels), (end if jumped else off)


def _parse_a(d, want):
    try:
        if len(d) < 12 or not d[2] & 0x80:
            return None
        qd, an = struct.unpack('>HH', d[4:8])
        off = 12
        for _ in range(qd):
            _, off = _read_name(d, off)
            off += 4
        for _ in range(an):
            nm, off = _read_name(d, off)
            typ, _, _, rdlen = struct.unpack('>HHIH', d[off:off + 10])
            off += 10
            if typ == 1 and rdlen == 4 and nm.lower() == want.lower().rstrip('.'):
                return socket.inet_ntoa(d[off:off + 4])
            off += rdlen
    except (IndexError, struct.error):
        pass
    return None


# ------------------------------------------------------------------ client --
class Console:
    def __init__(self, host, token=None, timeout=30):
        self.host, self.token, self.timeout = host, token, timeout

    def conn(self, timeout=None):
        return http.client.HTTPConnection(self.host, PORT, timeout=timeout or self.timeout)

    def request(self, method, path, body=None, ctype=None, headers=None, stream=False, timeout=None):
        h = dict(headers or {})
        if self.token:
            h['Authorization'] = 'Bearer ' + self.token
        if body is not None and not hasattr(body, 'read'):
            if not isinstance(body, (bytes, bytearray)):
                body = json.dumps(body).encode()
                ctype = ctype or 'application/json'
            h['Content-Length'] = str(len(body))
        if ctype:
            h['Content-Type'] = ctype
        c = self.conn(timeout)
        c.request(method, path, body=body, headers=h)
        r = c.getresponse()
        if stream:
            return r
        data = r.read()
        c.close()
        if r.status >= 400:
            try:
                msg = json.loads(data).get('error', '')
            except ValueError:
                msg = data[:200].decode(errors='replace')
            raise SystemExit(f'pinctl: {method} {path}: HTTP {r.status} {msg}')
        return r, data

    def json(self, method, path, body=None, **kw):
        _, data = self.request(method, path, body, **kw)
        return json.loads(data or b'{}')


def q(s):
    from urllib.parse import quote
    return quote(s, safe='/:')


def hello(host, timeout=3.0):
    """/v1/hello of host (no token needed), or None if it doesn't answer."""
    try:
        c = http.client.HTTPConnection(host, PORT, timeout=timeout)
        c.request('GET', '/v1/hello')
        r = c.getresponse()
        d = r.read()
        c.close()
        h = json.loads(d) if r.status == 200 else None
        return h if h and h.get('service') == 'pinstant-remote' else None
    except (OSError, ValueError, http.client.HTTPException):
        return None


def find_host(a):
    """The console's address: --host / $PINCTL_HOST, else mDNS (pinstant.local,
    on whichever interface - Ethernet or Wi-Fi - the console is on), else the
    OS resolver, else the address it last answered on."""
    h = a.host or os.environ.get('PINCTL_HOST')
    if h:
        return h.rsplit(':', 1)[0] if h.count(':') == 1 else h
    ip = mdns_resolve(DEFAULT_HOST)
    if ip:
        return ip
    try:
        return socket.gethostbyname(DEFAULT_HOST)     # OS resolver (Bonjour / Avahi)
    except OSError:
        pass
    cfg = cfg_load()
    for last in [cfg.get('default', {}).get('host')] + [v.get('last_ip') for v in cfg.get('consoles', {}).values()]:
        if last and hello(last, 2):
            print(f'pinctl: mDNS found nothing; using {last}, where the console answered last time', file=sys.stderr)
            return last
    raise SystemExit('pinctl: console not found as pinstant.local; use --host <ip> '
                     '(remote tools must be on: Settings > System > Remote tools)')


def console(a, need_token=True):
    explicit = bool(a.host or os.environ.get('PINCTL_HOST'))
    host = find_host(a)
    tok = a.token or os.environ.get('PINCTL_TOKEN')
    cid = None
    if not tok:
        # Tokens are kept per console id (its MAC, from /v1/hello) so a console
        # that came back on another IP is still recognised; then per IP (older
        # kernels and configs), then the last paired console.
        cfg = cfg_load()
        h = hello(host)
        cid = h.get('console') if h else None
        ent = cfg.get('consoles', {}).get(cid) if cid else None
        if ent:
            tok = ent.get('token')
            if ent.get('last_ip') != host:
                ent['last_ip'] = host
                cfg_save(cfg)
        else:
            tok = cfg.get('hosts', {}).get(host, {}).get('token') or cfg.get('default', {}).get('token')
    if need_token and not tok:
        raise SystemExit(f'pinctl: not paired with {host}: run "pinctl pair" first')
    c = Console(host, tok, a.timeout)
    c.rate = a.rate
    c.explicit, c.cid = explicit, cid
    return c


def relocate(c):
    """After a reboot the console may be on another IP (Wi-Fi DHCP): look it up
    again by name and accept it only if it is the same console (same id)."""
    ip = mdns_resolve(DEFAULT_HOST, 1.0)
    if not ip or ip == c.host:
        return False
    h = hello(ip, 2)
    if not h or (getattr(c, 'cid', None) and h.get('console') != c.cid):
        return False
    print(f'console moved: {c.host} -> {ip}')
    c.host = ip
    cfg = cfg_load()
    if c.cid and c.cid in cfg.get('consoles', {}):
        cfg['consoles'][c.cid]['last_ip'] = ip
        cfg_save(cfg)
    return True


# -------------------------------------------------------- hardware lock ---
# One agent / person at a time on the console hardware (deploys, reboots,
# input, measurements). An atomic mkdir of a directory on the share, with an
# owner file "<owner> <unix time> <machine>". Hold it at most 15 minutes; a
# lock older than 25 minutes is stale and may be taken over.
LOCK_DIR = os.environ.get('PINCTL_LOCK_DIR', r'\\store.local\Projects\pinstant-hwlock')
LOCK_HOLD_S, LOCK_STALE_S = 15 * 60, 25 * 60
# Change-over: also take the old lock on the KVM (PicoKVM, .108) while it
# existed. The KVM is gone (2026-12-05): off unless PINCTL_KVM_LOCK=1.
KVM_LOCK = os.environ.get('PINCTL_KVM_LOCK', '0') == '1'
KVM_SSH = ['ssh', '-i', os.path.expanduser('~/.ssh/id_picokvm'), '-o', 'BatchMode=yes',
           '-o', 'ConnectTimeout=4', 'root@192.168.0.10']
KVM_LOCK_DIR = '/userdata/netboot/hw.lock'


def lock_owner_default():
    return os.environ.get('PINCTL_OWNER') or f'{os.environ.get("USERNAME") or os.environ.get("USER") or "user"}'


def lock_read():
    """(owner, since, machine) of the share lock, or None if free."""
    if not os.path.isdir(LOCK_DIR):
        return None
    try:
        with open(os.path.join(LOCK_DIR, 'owner'), encoding='utf-8') as f:
            line = f.read().strip()
        # "<owner>\t<unix time>\t<machine>"; the owner may contain spaces.
        # Older files: "<owner> <unix time> <machine>" (split from the right).
        parts = line.split('\t') if '\t' in line else line.rsplit(None, 2)
        return parts[0], int(parts[1]), parts[2] if len(parts) > 2 else ''
    except (OSError, ValueError, IndexError):
        try:                                    # owner file not written yet / unreadable
            return '?', int(os.stat(LOCK_DIR).st_mtime), ''
        except OSError:
            return None


def _kvm(cmd):
    import subprocess
    try:
        r = subprocess.run(KVM_SSH + [cmd], capture_output=True, text=True, timeout=12)
        return r.returncode, r.stdout.strip()
    except (OSError, subprocess.SubprocessError) as e:
        return -1, str(e)


def kvm_lock_take(owner):
    """True if taken (or the KVM is unreachable: it is going away), False if held."""
    rc, out = _kvm(f'mkdir {KVM_LOCK_DIR} 2>/dev/null && echo "{owner} $(date +%s)" > {KVM_LOCK_DIR}/owner '
                   f'&& echo GOT || (echo HELD; cat {KVM_LOCK_DIR}/owner)')
    if rc != 0 or not out:
        print(f'pinctl: KVM lock not reachable ({out[:60] or rc}); share lock only', file=sys.stderr)
        return True
    if out.startswith('GOT'):
        return True
    print(f'pinctl: the KVM lock is held: {out.splitlines()[-1]}', file=sys.stderr)
    return False


def kvm_lock_release(owner):
    _kvm(f'grep -q "^{owner} " {KVM_LOCK_DIR}/owner 2>/dev/null && rm -rf {KVM_LOCK_DIR}')


def _age(since):
    s = int(time.time()) - since
    return f'{s // 60} min {s % 60} s'


def lock_try(owner):
    """Take the share lock (and the KVM lock during the change-over).
    Returns None on success, else the holder tuple."""
    machine = socket.gethostname()
    cur = lock_read()
    if cur and cur[0] == owner:                   # already ours: refresh nothing, keep the time
        return None
    if cur and int(time.time()) - cur[1] >= LOCK_STALE_S:
        print(f'pinctl: lock of {cur[0]} is stale ({_age(cur[1])}); taking it over', file=sys.stderr)
        import shutil
        shutil.rmtree(LOCK_DIR, ignore_errors=True)
    try:
        os.mkdir(LOCK_DIR)                         # atomic on the share
    except FileExistsError:
        return lock_read() or ('?', int(time.time()), '')
    with open(os.path.join(LOCK_DIR, 'owner'), 'w', encoding='utf-8') as f:
        f.write(f'{owner}\t{int(time.time())}\t{machine}\n')
    if KVM_LOCK and not kvm_lock_take(owner):
        import shutil
        shutil.rmtree(LOCK_DIR, ignore_errors=True)
        return ('KVM lock', int(time.time()), '')
    return None


def cmd_lock(a):
    owner = a.owner or lock_owner_default()
    if a.status:
        cur = lock_read()
        if not cur:
            print('free')
        else:
            age = int(time.time()) - cur[1]
            note = ' (STALE: may be taken over)' if age >= LOCK_STALE_S else \
                   ' (over the 15 min limit)' if age >= LOCK_HOLD_S else ''
            print(f'held by {cur[0]} for {_age(cur[1])}{" on " + cur[2] if cur[2] else ""}{note}')
        if KVM_LOCK:
            rc, out = _kvm(f'cat {KVM_LOCK_DIR}/owner 2>/dev/null || echo free')
            print(f'KVM lock: {out if rc == 0 else "unreachable"}')
        return
    end = time.time() + a.wait * 60
    shown = None
    while True:
        held = lock_try(owner)
        if not held:
            print(f'locked by {owner} (release within 15 min: pinctl unlock)', flush=True)
            return
        if time.time() >= end:
            raise SystemExit(f'pinctl: locked by {held[0]} for {_age(held[1])}'
                             f'{" on " + held[2] if held[2] else ""}')
        if held[0] != shown:                       # queued: say so (once per holder)
            shown = held[0]
            print(f'waiting: held by {held[0]} for {_age(held[1])}; trying every 10 s '
                  f'for up to {a.wait:g} min', flush=True)
        time.sleep(10)


def cmd_unlock(a):
    owner = a.owner or lock_owner_default()
    cur = lock_read()
    if cur and cur[0] != owner and not a.force:
        raise SystemExit(f'pinctl: the lock is held by {cur[0]}, not {owner} (--force to break it)')
    if cur:
        import shutil
        shutil.rmtree(LOCK_DIR, ignore_errors=True)
        print(f'unlocked (held {_age(cur[1])})')
    else:
        print('was not locked')
    if KVM_LOCK:
        kvm_lock_release(owner)


# ---------------------------------------------------------------- commands --
def cmd_hello(a):
    print(json.dumps(console(a, False).json('GET', '/v1/hello'), indent=2))


def cmd_pair(a):
    if a.target:                                    # "pinctl pair 192.168.0.10:7800" (as Settings shows)
        a.host = a.target.rsplit(':', 1)[0] if a.target.count(':') == 1 else a.target
    c = console(a, False)
    c.token = None
    c.json('POST', '/v1/pair/start')
    code = a.code or input('Code shown on the console: ').strip()
    r = c.json('POST', '/v1/pair', {'code': code, 'name': a.name or socket.gethostname()})
    cfg = cfg_load()
    cfg.setdefault('hosts', {})[c.host] = {'token': r['token'], 'id': r['id']}
    cfg['default'] = {'host': c.host, 'token': r['token']}
    cid = (hello(c.host) or {}).get('console')
    if cid:                                          # kernels from 2026-12-05 on
        cfg.setdefault('consoles', {})[cid] = {'token': r['token'], 'id': r['id'], 'last_ip': c.host}
        cfg['default']['console'] = cid
    cfg_save(cfg)
    note = '' if r.get('persisted') else ' (console has no system drive: token lasts until reboot)'
    print(f'paired with {c.host} as id {r["id"]}{note}; token saved in {cfg_path()}')


def status_summary(st):
    """One line: who is using the console (kernels with "program" / "input_idle_s")."""
    pr = st.get('program')
    if pr is None:
        return 'in use: unknown (kernel before the "program" field)'
    f = pr.get('front')
    front = f'{f["id"]} ({f["kind"]})' if f else 'nothing'
    behind = ', '.join(f'{x["id"]} ({x["kind"]}, {x["state"]})' for x in pr.get('behind', [])) or 'nothing'
    idle = st.get('input_idle_s')
    idle_s = 'no keyboard / pad / mouse use since boot' if idle is None else f'last keyboard / pad / mouse use {idle} s ago'
    busy = f and f['kind'] in ('game', 'saver', 'micro') and idle is not None and idle < 600
    return (f'on screen: {front}; behind: {behind}; suspended: {pr.get("suspended") or "none"}; {idle_s}'
            + ('  << someone may be playing: ask before a deploy or reboot' if busy else ''))


def cmd_status(a):
    st = console(a).json('GET', '/v1/status')
    if a.brief:
        print(status_summary(st))
        return
    print(json.dumps(st, indent=2))
    print(status_summary(st), file=sys.stderr)


def cmd_audio_filter(a):
    """Try the kernel's owner filter by ear, tune it, read its cost (kernel docs/audio-filter.md)."""
    q = []
    for key, val in (('mode', a.mode), ('ramp', a.ramp), ('slot', a.slot), ('hz', a.hz), ('db', a.db),
                     ('default_ramp', a.default_ramp), ('exempt', a.exempt), ('bench', a.bench)):
        if val is not None:
            q.append(f'{key}={val}')
    c = console(a)
    r = c.json('POST', '/v1/debug/audio/filter?' + '&'.join(q)) if q else c.json('GET', '/v1/debug/audio/filter')
    print(json.dumps(r, indent=2))
    if 'bench_ns_per_frame_x100' in r:
        ns = r['bench_ns_per_frame_x100'] / 100
        print(f'{ns:.1f} ns per stereo frame = {ns * 48000 / 1e7:.3f} % of a core per muffled voice', file=sys.stderr)


def cmd_perf(a):
    c = console(a)
    while True:
        p = c.json('GET', '/v1/perf')
        if a.json:
            print(json.dumps(p, separators=(',', ':')) if a.watch else json.dumps(p, indent=2), flush=True)
            if not a.watch:
                return
            time.sleep(1)
            continue
        print(f'{p["fps"]:5.1f} fps  max frame {p["frame_us_max"] / 1000:6.2f} ms  '
              f'{p["temp_c"]:.1f} C  {p["arm_mhz"]} MHz  rx {p["net"]["rx"]} tx {p["net"]["tx"]}', flush=True)
        gpu = p.get('gpu')
        if isinstance(gpu, dict) and gpu.get('up'):
            clock = f'{gpu["clock_hz"] / 1000000:g} MHz' if gpu.get('clock_hz') else 'clock unknown'
            print(f'  gpu: {clock}  phase {gpu.get("phase")}  AXI max-len {gpu.get("axi_max_len")}  '
                  f'CL/CSD completed {gpu.get("cl_jobs")}/{gpu.get("csd_jobs")}  '
                  f'SoC throttled 0x{p.get("throttled", 0):x}', flush=True)
        bg = p.get('bg')                              # background microapp ticks (console docs/modal-apps.md)
        if isinstance(bg, dict):
            fr = bg.get('front')                     # CPU time per frame of the program in front
            if isinstance(fr, dict):
                print(f'  front {fr.get("id")}: busy avg {fr.get("busy_us_avg", 0) / 1000:.2f} ms  '
                      f'max {fr.get("busy_us_max", 0) / 1000:.2f} ms  >=15 ms {fr.get("over_15ms")}  '
                      f'missed vblank {fr.get("over_frame")}  of {fr.get("frames")} frames', flush=True)
            cores = bg.get('cores')                  # SMP stage 1: which cores are up (console USE_SMP)
            if isinstance(cores, list) and any(c.get('alive') for c in cores[1:] if isinstance(c, dict)):
                print('  cores: ' + '  '.join(f'{i}:{"up" if c.get("alive") else "down"} wakes {c.get("wakes")}'
                                              for i, c in enumerate(cores) if isinstance(c, dict)), flush=True)
            apps = {k: v for k, v in bg.items() if isinstance(v, dict) and k != 'front'}
            if not bg.get('on'):
                print('  bg: off (no timer interrupt)', flush=True)
            for app_id, s in apps.items():
                print(f'  bg {app_id}: {s.get("state")}  cpu {s.get("cpu_ms")} ms  ticks {s.get("ticks")} '
                      f'(forced {s.get("forced")}, starved {s.get("starved")})  slices {s.get("slices")}  '
                      f'spare {s.get("spare_ms")} ms  overruns {s.get("overruns")}  max {s.get("max_us")} us', flush=True)
        if not a.watch:
            return
        time.sleep(1)


def ws_connect(c, path):
    s = socket.create_connection((c.host, PORT), timeout=c.timeout)
    key = base64.b64encode(os.urandom(16)).decode()
    req = (f'GET {path} HTTP/1.1\r\nHost: {c.host}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n'
           f'Sec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n'
           f'Authorization: Bearer {c.token}\r\n\r\n')
    s.sendall(req.encode())
    head = b''
    while b'\r\n\r\n' not in head:
        b = s.recv(1)
        if not b:
            raise SystemExit('pinctl: connection closed during websocket handshake')
        head += b
    if b' 101 ' not in head.split(b'\r\n')[0]:
        raise SystemExit('pinctl: websocket refused: ' + head.split(b'\r\n')[0].decode(errors='replace'))
    s.settimeout(None)
    return s


def ws_frames(s):
    buf = b''

    def need(n):
        nonlocal buf
        while len(buf) < n:
            d = s.recv(65536)
            if not d:
                raise EOFError
            buf += d
    while True:
        need(2)
        op, ln = buf[0] & 15, buf[1] & 127
        hl = 2
        if ln == 126:
            need(4)
            ln, hl = struct.unpack('>H', buf[2:4])[0], 4
        elif ln == 127:
            need(10)
            ln, hl = struct.unpack('>Q', buf[2:10])[0], 10
        need(hl + ln)
        payload, buf = buf[hl:hl + ln], buf[hl + ln:]
        if op == 8:
            return
        if op in (1, 2):
            yield payload


def cmd_logs(a):
    c = console(a)
    out = sys.stdout.buffer
    if a.previous:
        # the previous boot's log, kept in RAM across the warm reset (crash,
        # hang + watchdog, or a requested reboot); also in sys:/system/logs/
        r, data = c.request('GET', '/v1/logs?previous=1')
        sys.stderr.write('previous boot ended by %s after %.1f s\n' % (
            r.getheader('X-Log-Ended') or '?', int(r.getheader('X-Log-Uptime-Ms') or 0) / 1000))
        out.write(data)
        out.flush()
        return
    path = '/v1/logs' + ('?since=0' if a.all else '')
    r, data = c.request('GET', path)
    out.write(data)
    out.flush()
    if not a.follow:
        return
    nxt = r.getheader('X-Log-Next') or '0'
    s = ws_connect(c, f'/v1/logs/stream?since={nxt}')
    try:
        for p in ws_frames(s):
            out.write(p)
            out.flush()
    except (KeyboardInterrupt, EOFError):
        pass
    finally:
        s.close()


def png_write(path, w, h, rgb):
    raw = b''.join(b'\0' + rgb[y * w * 3:(y + 1) * w * 3] for y in range(h))

    def chunk(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xFFFFFFFF)
    with open(path, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n')
        f.write(chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)))
        f.write(chunk(b'IDAT', zlib.compress(raw, 6)))
        f.write(chunk(b'IEND', b''))


def cmd_shot(a):
    c = console(a)
    if a.list:
        for p in c.json('GET', '/v1/screenshot?list=1').get('planes', []):
            what = 'main' if p['overlay'] < 0 else f'overlay {p["overlay"]}'
            print(f'plane {p["plane"]}: {what:10} {p["src"][0]}x{p["src"][1]} at {p["pos"][0]},{p["pos"][1]} '
                  f'shown {p["size"][0]}x{p["size"][1]} alpha {p["alpha"] * 100 // 4095}%')
        return
    t0 = time.time()
    qs = f'/v1/screenshot?scale={a.scale}' + (f'&plane={a.plane}' if a.plane is not None else '')
    _, data = c.request('GET', qs, timeout=120)
    if a.out.lower().endswith('.ppm'):
        open(a.out, 'wb').write(data)
    else:
        parts = data.split(b'\n', 3)
        w, h = map(int, parts[1].split())
        png_write(a.out, w, h, parts[3][:w * h * 3])
    print(f'{a.out}  ({len(data) // 1024} KB in {time.time() - t0:.1f} s)')


PAD_AXES = ('lx', 'ly', 'rx', 'ry', 'lt', 'rt')


def cmd_mouse(a):
    """A remote virtual mouse on the console: move dx dy | click [l|r|m] | down/up [l|r|m] | wheel n."""
    v = a.args
    if a.what == 'move':
        if len(v) != 2:
            sys.exit('pinctl mouse move DX DY')
        body = {'move': [int(v[0]), int(v[1])]}
    elif a.what in ('click', 'down', 'up'):
        b = (v[0] if v else 'l').lower()[:1]
        if b not in 'lrm':
            sys.exit('pinctl mouse click [l|r|m]')
        body = {'button': {'l': 'left', 'r': 'right', 'm': 'middle'}[b], 'action': a.what}
    else:
        if len(v) != 1:
            sys.exit('pinctl mouse wheel N   (+ = up)')
        body = {'wheel': int(v[0])}
    console(a).json('POST', '/v1/input/mouse', body)


def cmd_pointer(a):
    """The OS mouse pointer on/off for the program on screen (a test before apps opt in)."""
    console(a).json('POST', '/v1/pointer', {'on': 1 if a.state == 'on' else 0})


def cmd_view(a):
    """A one-time code for the console's remote viewer page (http://<host>:7800/view)."""
    c = console(a)
    r = c.json('POST', '/v1/view/code', {})
    if not r.get('ok') or not r.get('code'):
        raise SystemExit(f'pinctl: view: no code: {r.get("error", r)}')
    path = r.get('path') or '/view'
    mins = max(1, round(int(r.get('expires_s') or 120) / 60))
    if a.json:
        print(json.dumps({'url': f'http://{c.host}:{PORT}{path}', 'code': r['code'], 'expires_s': r.get('expires_s')}))
    else:
        print(f'Open http://{c.host}:{PORT}{path} and enter code {r["code"]} ({mins} min)')


def cmd_release(a):
    """Let go of every remote key and button, and remove the remote virtual keyboard / pad."""
    console(a).json('POST', '/v1/input/release', {})


def cmd_key(a, pad=False):
    c = console(a)
    action = 'down' if a.down else 'up' if a.up else 'tap'
    if pad and a.value is not None:
        # a stick / trigger position on the remote virtual pad (docs/virtual-input.md)
        if a.name.lower() not in PAD_AXES:
            sys.exit('pinctl: a value is for an axis: ' + '|'.join(PAD_AXES))
        body = {'axis': a.name.lower(), 'value': a.value}
        if a.kind:
            body['kind'] = a.kind
        c.json('POST', '/v1/input/pad', body)
        return
    body = {'button' if pad else 'key': a.name, 'action': action, 'hold_ms': a.hold}
    if pad and a.kind:
        body['kind'] = a.kind
    if not pad and a.mods:
        body['mods'] = [m.strip() for m in a.mods.split(',') if m.strip()]
    c.json('POST', '/v1/input/pad' if pad else '/v1/input/key', body)


class Paced:
    """File reader that holds uploads to `rate` bytes/s (--rate): kernels
    before the rxq fix stalled once more than 64 KB of a body was waiting."""
    def __init__(self, f, rate):
        self.f, self.rate, self.n, self.t0 = f, rate, 0, time.time()

    def read(self, n=-1):
        d = self.f.read(min(n if n > 0 else 8192, 8192))
        self.n += len(d)
        ahead = self.n / self.rate - (time.time() - self.t0)
        if ahead > 0:
            time.sleep(ahead)
        return d


def upload(c, method, path, local, what):
    size = os.path.getsize(local)
    t0 = time.time()
    with open(local, 'rb') as f:
        body = Paced(f, c.rate * 1024) if getattr(c, 'rate', 0) else f
        r, data = c.request(method, path, body=body, ctype='application/octet-stream',
                            headers={'Content-Length': str(size)}, timeout=600)
    res = json.loads(data)
    import hashlib
    with open(local, 'rb') as f:
        want = hashlib.sha256(f.read()).hexdigest()
    if res.get('sha256') != want:
        raise SystemExit(f'pinctl: {what}: checksum mismatch (console {res.get("sha256")}, local {want})')
    dt = max(time.time() - t0, 1e-3)
    print(f'{what}: {size} bytes in {dt:.1f} s ({size / dt / 1e6:.2f} MB/s), sha256 ok')
    return res


def is_fat_image(path):
    with open(path, 'rb') as f:
        b = f.read(512)
    return len(b) == 512 and b[0] == 0xEB and b[510:512] == b'\x55\xaa' and b[54:59] in (b'FAT12', b'FAT16')


def boot_image_for(a):
    """--image: the file itself if it is a boot.img, else one built around this kernel8.img."""
    if is_fat_image(a.image):
        return a.image
    sdk = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    fw = a.firmware or next((p for p in (os.path.join(os.path.dirname(sdk), name, 'boot', 'firmware') for name in ('kernel', 'Pi400ConsoleProject')) if os.path.isdir(p)), os.path.join(os.path.dirname(sdk), 'kernel', 'boot', 'firmware'))
    if not os.path.isfile(os.path.join(fw, 'start4.elf')):
        raise SystemExit(f'pinctl: --image needs the Pi firmware (start4.elf ...): --firmware DIR ({fw} has none)')
    out = os.path.join(tempfile.mkdtemp(prefix='pinctl-bootimg-'), 'boot.img')
    subprocess.check_call([sys.executable, os.path.join(sdk, 'tools', 'mkbootdrive', 'mkbootdrive.py'), 'bootimg', out,
                           '--firmware', fw, '--kernel', a.image])
    return out


def activity_refusal(st):
    """The standing Pi rule: no foreground game or physical input <120 s.

    null input_idle_s explicitly means no real input since boot. Missing,
    malformed or older status fields cannot establish that a deploy is safe.
    """
    unknown = 'console activity is unknown (status needs program.front and input_idle_s)'
    if not isinstance(st, dict) or not isinstance(st.get('program'), dict):
        return unknown
    if 'front' not in st['program'] or 'input_idle_s' not in st:
        return unknown
    front = st['program']['front']
    if front is not None:
        if not isinstance(front, dict) or front.get('kind') not in ('game', 'shell', 'saver', 'micro', 'background'):
            return unknown
        if front['kind'] == 'game':
            return 'a game is on screen; return to the dashboard before deploying or rebooting'
    idle = st['input_idle_s']
    if idle is not None:
        if isinstance(idle, bool) or not isinstance(idle, (int, float)) or not math.isfinite(idle) or idle < 0:
            return unknown
        if idle < 120:
            return f'real input was {idle:g} s ago (need at least 120 s idle)'
    return None


def guard_activity(c, action):
    """Fetch immediately before each deploy/upload and each reboot, never cache."""
    if os.environ.get('PINCTL_ALLOW_ACTIVE_USE') == '1':
        print(f'pinctl: {action}: activity guard overridden by PINCTL_ALLOW_ACTIVE_USE=1 '
              '(requires explicit user authorization)', file=sys.stderr)
        return
    try:
        st = c.json('GET', '/v1/status')
    except (SystemExit, OSError, http.client.HTTPException) as e:
        raise SystemExit(f'pinctl: {action} refused: cannot verify current console activity ({e})')
    reason = activity_refusal(st)
    if reason:
        raise SystemExit(f'pinctl: {action} refused: {reason}')


def cmd_deploy_os(a):
    c = console(a)
    if a.image_mode:
        if a.direct:
            raise SystemExit('pinctl: --image always goes through tryboot (no --direct)')
        img = boot_image_for(a)
        guard_activity(c, 'deploy-os')
        try:
            upload(c, 'POST', '/v1/os/deploy?target=img', img, 'tryboot.img')
        except SystemExit as e:
            if 'target=next|current' in str(e):
                raise SystemExit('pinctl: this console\'s kernel has no boot.img support (build it with USE_BOOTIMG=1)')
            raise
        target = 'next'
    else:
        target = 'current' if a.direct else 'next'
        guard_activity(c, 'deploy-os')
        upload(c, 'POST', f'/v1/os/deploy?target={target}', a.image, f'os/{target}/kernel8.img')
    if a.no_reboot:
        return
    guard_activity(c, 'reboot')
    c.json('POST', '/v1/reboot', {'tryboot': not a.direct})
    print('rebooting' + ((' (tryboot into tryboot.img)' if a.image_mode else ' (tryboot into os/next)') if not a.direct else ''))
    if a.direct:
        if a.wait:
            wait_back(c)
        return
    # A tryboot kernel deployed over the network is promoted only once this
    # PC reaches it and confirms; else the console goes back to os/current
    # after 5 minutes. So always wait for it, even without --wait.
    wait_back(c, limit=240)
    try:
        r = c.json('POST', '/v1/os/confirm')
    except SystemExit:
        r = {}                                   # older kernel: no confirm endpoint
    if r.get('confirmed'):
        print('confirmed: ' + ('tryboot.img becomes boot.img' if a.image_mode else 'os/next becomes os/current') +
              ' after 30 s healthy')
    else:
        print('nothing to confirm (an older kernel promotes on its own)')


def wait_back(c, limit=90):
    time.sleep(5)
    end = time.time() + limit
    t_lost = time.time()
    while time.time() < end:
        try:
            c.json('GET', '/v1/hello', timeout=3)
        except (OSError, http.client.HTTPException, SystemExit):
            # Found by name: it may come back on another IP (Wi-Fi DHCP). Given
            # an IP: look it up by name too once it has been gone for 20 s.
            if (not getattr(c, 'explicit', True) or time.time() - t_lost > 20) and relocate(c):
                continue
            time.sleep(2)
            continue
        try:
            st = c.json('GET', '/v1/status', timeout=5)
            print(f'back up: kernel {st["kernel"]["build"]}, {st["fps"]} fps')
        except SystemExit as e:
            print(f'back up, but {e} (tokens of a console without a system drive end at reboot: pair again)')
        return
    raise SystemExit('pinctl: console did not come back within %d s' % limit)


def cmd_deploy_pkg(a):
    c = console(a)
    name = os.path.basename(a.pkg)
    upload(c, 'POST', '/v1/shell/deploy?name=' + q(name), a.pkg, 'card:/pinstant/inbox/' + name)
    print('installing on the console (watch "pinctl logs -f")')


UI_TARGETS = (
    'app', 'dashboard.home', 'dashboard.games', 'dashboard.emulated',
    'dashboard.apps', 'dashboard.store', 'dashboard.settings',
    'dashboard.settings.storage', 'dashboard.settings.account',
    'dashboard.settings.stores', 'dashboard.settings.network',
    'dashboard.settings.engines', 'dashboard.settings.system',
    'dashboard.settings.theme', 'dashboard.settings.screensaver',
    'dashboard.details', 'overlay.home', 'overlay.game', 'overlay.apps',
    'overlay.status', 'overlay.devices', 'overlay.settings', 'overlay.wifi',
    'overlay.close',
)


def debug_id(value):
    if (not value or len(value) > 64 or value in ('.', '..') or
            not all('a' <= c <= 'z' or 'A' <= c <= 'Z' or '0' <= c <= '9' or c in '_.-' for c in value)):
        raise SystemExit('pinctl: invalid app ID (1..64 ASCII letters, digits, _, - or .)')


def debug_navigate(a, target, app_id=None):
    if target not in UI_TARGETS:
        raise SystemExit('pinctl: unknown UI target: ' + target + ' (use ui --list)')
    if target in ('app', 'dashboard.details'):
        if app_id is None:
            raise SystemExit('pinctl: ' + target + ' requires an app ID')
        debug_id(app_id)
    elif app_id is not None:
        raise SystemExit('pinctl: ' + target + ' does not accept an app ID')
    body = {'target': target}
    if app_id is not None:
        body['id'] = app_id
    try:
        r = console(a).json('POST', '/v1/debug/navigate', body)
    except ValueError:
        raise SystemExit('pinctl: debug navigation returned an invalid acceptance response')
    except SystemExit as error:
        for code in (404, 405, 501):
            if str(error).startswith('pinctl: POST /v1/debug/navigate: HTTP ' + str(code) + ' '):
                raise SystemExit('pinctl: debug navigation unsupported (HTTP ' + str(code) +
                                 '); update kernel/dashboard; launch --defer uses the legacy queue')
        raise
    serial = r.get('serial') if isinstance(r, dict) else None
    if (not isinstance(r, dict) or r.get('ok') is not True or r.get('accepted') is not True or
            type(serial) is not int or not 0 <= serial <= 0xffffffffffffffff):
        raise SystemExit('pinctl: debug navigation returned an invalid acceptance response')
    print('accepted: ' + target + ((' ' + app_id) if app_id is not None else '') + ' (serial ' + str(serial) + ')')


def cmd_ui(a):
    if a.list:
        if a.target is not None or a.id is not None:
            raise SystemExit('pinctl: ui --list does not accept TARGET or ID')
        for target in UI_TARGETS:
            print(target + (' ID' if target in ('app', 'dashboard.details') else ''))
        return
    if a.target is None:
        raise SystemExit('pinctl: ui requires TARGET (use --list)')
    debug_navigate(a, a.target, a.id)


def cmd_launch(a):
    debug_id(a.id)
    if not a.defer:
        return debug_navigate(a, 'app', a.id)
    r = console(a).json('POST', '/v1/app/launch', {'id': a.id})
    if r.get('deferred') is True:
        print(f'launch queued: {a.id} starts when the running program exits '
              '(the dashboard counts: quit it, or start the app from the dashboard)')
    elif r.get('deferred') is False:
        print(f'launching {a.id}')
    else:   # kernels before 2026-12-06 don't say
        print(f'launch requested: {a.id} (if the dashboard or another program is running, '
              'it starts only once that program exits)')


def cmd_ls(a):
    r = console(a).json('GET', '/v1/fs/list?path=' + q(a.path))
    for e in r['entries']:
        print(f'{"d" if e["dir"] else "-"} {e["size"]:>12}  {e["name"]}{"/" if e["dir"] else ""}')
    if r.get('truncated'):
        print('... (truncated)')


# System-drive files that hold secrets (token hashes, store credentials):
# never printed or saved unless --force.
SECRET_FILES = ('system/remote.json', 'system/stores.json')


def is_secret(remote):
    vol, _, path = remote.partition(':')
    path = '/'.join(p for p in path.replace(chr(92), '/').split('/') if p and p != '.').lower()
    return vol.lower() == 'sys' and any(path == f or path.startswith(f + '.') for f in SECRET_FILES)


def cmd_get(a):
    if is_secret(a.remote) and not a.force:
        raise SystemExit(f'pinctl: get: {a.remote} holds token hashes / credentials; '
                         'not printed or saved without --force (never commit or share it)')
    c = console(a)
    r = c.request('GET', '/v1/fs/file?path=' + q(a.remote), stream=True, timeout=600)
    if r.status != 200:
        raise SystemExit(f'pinctl: get: HTTP {r.status} {r.read()[:200].decode(errors="replace")}')
    to_stdout = a.local == '-'
    local = a.local or os.path.basename(a.remote.split(':', 1)[-1].rstrip('/'))
    n = 0
    f = sys.stdout.buffer if to_stdout else open(local, 'wb')
    try:
        while True:
            d = r.read(65536)
            if not d:
                break
            f.write(d)
            n += len(d)
    finally:
        if to_stdout:
            f.flush()
        else:
            f.close()
    if not to_stdout:
        print(f'{local}: {n} bytes')


def cmd_put(a):
    upload(console(a), 'PUT', '/v1/fs/file?path=' + q(a.remote), a.local, a.remote)


def cmd_rm(a):
    console(a).json('DELETE', '/v1/fs/file?path=' + q(a.remote))


def cmd_mkdir(a):
    console(a).json('POST', '/v1/fs/mkdir?path=' + q(a.remote))


def cmd_reboot(a):
    c = console(a)
    guard_activity(c, 'reboot')
    c.json('POST', '/v1/reboot', {'tryboot': a.tryboot})
    print('rebooting' + (' (tryboot)' if a.tryboot else ''))
    if a.wait:
        wait_back(c)


def cmd_udpburst(a):
    """Measure UDP burst loss: a sink on the console counts sequence numbers."""
    import threading
    c = console(a)
    host = c.host
    try:
        c.json('DELETE', '/v1/debug/udpsink')
    except SystemExit:
        pass
    qs = f'/v1/debug/udpsink?port={a.port}' + (f'&depth={a.depth}' if a.depth else '')
    res = {}
    spin_ms = int(a.bursts * (a.gap + 50) + 600) if a.mode == 'spin' else 0
    if a.mode == 'spin':
        t = threading.Thread(target=lambda: res.update(r=c.json('POST', qs + f'&spin_ms={spin_ms}', timeout=spin_ms / 1000 + 20)))
        t.start()
        time.sleep(0.3)
    else:
        c.json('POST', qs)
        time.sleep(0.2)
    sk = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sk.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 8 << 20)
    payload = bytearray(os.urandom(a.size))
    total_s = 0.0
    for b in range(a.bursts):
        bid = (int(time.time() * 1000) + b) & 0xFFFFFFFF
        t0 = time.perf_counter()
        for i in range(a.count):
            struct.pack_into('>II', payload, 0, bid, i)
            sk.sendto(payload, (host, a.port))
        total_s += time.perf_counter() - t0
        if b + 1 < a.bursts:
            time.sleep(a.gap / 1000)
            if a.mode == 'frame':
                r = c.json('GET', '/v1/debug/udpsink')
                print(f'burst {b + 1}: {r["unique"]}/{a.count} received')
    if a.mode == 'spin':
        t.join()
        r = res.get('r', {})
    else:
        time.sleep(0.5)
        r = c.json('GET', '/v1/debug/udpsink')
    c.json('DELETE', '/v1/debug/udpsink')
    mbit = a.count * a.size * 8 / (total_s / a.bursts) / 1e6 if total_s else 0
    print(f'sent {a.bursts} x {a.count} x {a.size} B, {total_s / a.bursts * 1000:.1f} ms per burst ({mbit:.0f} Mbit/s)')
    print(f'last burst: {r.get("unique")}/{a.count} received, lost {a.count - r.get("unique", 0)} '
          f'(socket queue {r.get("socket_dropped")} dropped, NIC ring {r.get("nic_discards")} discarded; '
          f'mode {r.get("mode")}, depth {r.get("depth")}, {r.get("drains")} drains, max batch {r.get("max_batch")})')
    if a.json:
        print(json.dumps(r, indent=2))


def cmd_tokens(a):
    for t in console(a).json('GET', '/v1/tokens')['tokens']:
        print(f'{t["id"]}  {t["created"]:<22} {t["name"]}')


def cmd_revoke(a):
    console(a).json('DELETE', '/v1/tokens/' + a.id)


class _Parser(argparse.ArgumentParser):
    """Argument errors are loud: on stdout and stderr (agents often keep only
    one of them), exit status 2."""
    def error(self, message):
        msg = f'pinctl: ERROR: {message}\n{self.format_usage()}'
        print(msg, file=sys.stdout, flush=True)
        print(msg, file=sys.stderr, flush=True)
        raise SystemExit(2)


def main(argv=None):
    p = _Parser(prog='pinctl', description='Pinstant console remote tools')
    p.add_argument('--host', help='console address (default: pinstant.local via mDNS, or $PINCTL_HOST)')
    p.add_argument('--token', help='bearer token (default: saved by "pinctl pair", or $PINCTL_TOKEN)')
    p.add_argument('--timeout', type=float, default=30)
    p.add_argument('--rate', type=int, default=0, metavar='KB/s',
                   help='limit upload speed (only for consoles with kernels before 2026-12-05 that stall on big uploads)')
    sp = p.add_subparsers(dest='cmd', required=True)

    def add(name, fn, *aliases):
        s = sp.add_parser(name, aliases=list(aliases))
        s.set_defaults(fn=fn)
        return s
    add('hello', cmd_hello)
    s = add('pair', cmd_pair); s.add_argument('target', nargs='?', help='ip[:port] shown in Settings')
    s.add_argument('--name'); s.add_argument('--code')
    s = add('status', cmd_status)
    s.add_argument('--brief', action='store_true', help='only the one-line "who is using it" summary')
    s = add('audio-filter', cmd_audio_filter)
    s.add_argument('--mode', choices=['open', 'muffled', 'closed'], help='state of the game (or the program in front)')
    s.add_argument('--ramp', type=int, help='ramp of this change, ms (default: the console default)')
    s.add_argument('--slot', type=int, help='program slot instead of the game')
    s.add_argument('--hz', type=int, help='muffled cutoff, 60..8000 Hz (live, not stored)')
    s.add_argument('--db', type=int, help='muffled attenuation, dB (live, not stored)')
    s.add_argument('--default-ramp', type=int, help='default ramp, ms')
    s.add_argument('--exempt', type=int, choices=[0, 1], help='set or clear the exemption flag')
    s.add_argument('--bench', type=int, help='time the filter on the console over this many frames')
    s = add('perf', cmd_perf); s.add_argument('-w', '--watch', action='store_true'); s.add_argument('--json', action='store_true', help='Print complete performance JSON; watch mode emits one object per line')
    s = add('logs', cmd_logs); s.add_argument('-f', '--follow', action='store_true')
    s.add_argument('--all', action='store_true', help='whole log ring, not just what is new')
    s.add_argument('--previous', action='store_true',
                   help="the previous boot's log (after a crash, hang or reboot)")
    s = add('shot', cmd_shot, 'screenshot'); s.add_argument('out', nargs='?', default='shot.png')
    s.add_argument('--scale', type=int, default=1, choices=[1, 2, 4])
    s.add_argument('--plane', type=int, metavar='N',
                   help='one HVS plane only (0 = main, see --list); default: every plane composited')
    s.add_argument('--list', action='store_true', help='list the planes on screen')
    for name, pad in (('key', False), ('pad', True)):
        s = add(name, lambda a, pad=pad: cmd_key(a, pad)); s.add_argument('name')
        g = s.add_mutually_exclusive_group(); g.add_argument('--down', action='store_true'); g.add_argument('--up', action='store_true')
        s.add_argument('--hold', type=int, default=80, help='tap length in ms')
        if not pad:
            s.add_argument('--mods', help='ctrl,shift,alt,gui')
        else:   # a real virtual pad on the console (button hints follow --kind)
            s.add_argument('value', nargs='?', type=int, help='axis position (name lx|ly|rx|ry: -32768..32767, lt|rt: 0..32767)')
            s.add_argument('--kind', choices=['xboxone', 'xbox360', 'ps4', 'ps5', 'switch', 'generic'],
                           help='controller type (default: keep the current one, xboxone at first)')
    add('release', cmd_release)
    s = add('pointer', cmd_pointer); s.add_argument('state', choices=['on', 'off'])
    s = add('mouse', cmd_mouse); s.add_argument('what', choices=['move', 'click', 'down', 'up', 'wheel'])
    s.add_argument('args', nargs='*')
    s = add('deploy-os', cmd_deploy_os); s.add_argument('image')
    s.add_argument('--direct', action='store_true', help='write os/current and reboot normally (no fallback)')
    s.add_argument('--no-reboot', action='store_true'); s.add_argument('--wait', action='store_true')
    s.add_argument('--image', dest='image_mode', action='store_true',
                   help='boot.img A/B: send a boot.img (or build one around kernel8.img) as tryboot.img')
    s.add_argument('--firmware', help='Pi firmware folder for building the boot.img (default: the console project\'s)')
    s = add('deploy-shell', cmd_deploy_pkg, 'deploy-app'); s.add_argument('pkg')
    s = add('launch', cmd_launch); s.add_argument('id')
    s.add_argument('--defer', action='store_true', help='use the legacy launch queue instead of direct debug launch')
    s = add('ui', cmd_ui); s.add_argument('target', nargs='?'); s.add_argument('id', nargs='?')
    s.add_argument('--list', action='store_true', help='list navigation targets without contacting a console')
    s = add('ls', cmd_ls); s.add_argument('path', nargs='?', default='sys:/')
    s = add('get', cmd_get); s.add_argument('remote'); s.add_argument('local', nargs='?', help='file, or - for stdout')
    s.add_argument('--force', action='store_true', help='allow system/remote.json and system/stores.json')
    s = add('put', cmd_put); s.add_argument('local'); s.add_argument('remote')
    s = add('rm', cmd_rm); s.add_argument('remote')
    s = add('mkdir', cmd_mkdir); s.add_argument('remote')
    s = add('reboot', cmd_reboot); s.add_argument('--tryboot', action='store_true'); s.add_argument('--wait', action='store_true')
    s = add('udpburst', cmd_udpburst); s.add_argument('--count', type=int, default=400)
    s.add_argument('--size', type=int, default=1400); s.add_argument('--port', type=int, default=5999)
    s.add_argument('--depth', type=int, default=0, help='socket queue (default: the kernel default)')
    s.add_argument('--mode', choices=['frame', 'spin'], default='frame',
                   help='frame: the console reads once per frame; spin: it polls continuously')
    s.add_argument('--bursts', type=int, default=1); s.add_argument('--gap', type=int, default=200, help='ms between bursts')
    s.add_argument('--json', action='store_true')
    s = add('lock', cmd_lock); s.add_argument('--owner', '--name', dest='owner',
                                              help='who holds it, may contain spaces (default: $PINCTL_OWNER or the user name)')
    s.add_argument('--status', action='store_true', help='show the holder, take nothing')
    s.add_argument('--wait', type=float, nargs='?', const=60, default=0, metavar='MIN',
                   help='queue: keep trying for MIN minutes (default 60 if MIN is left out)')
    s = add('unlock', cmd_unlock); s.add_argument('--owner', '--name', dest='owner'); s.add_argument('--force', action='store_true')
    add('tokens', cmd_tokens)
    s = add('view', cmd_view); s.add_argument('--json', action='store_true')
    s = add('revoke', cmd_revoke); s.add_argument('id')
    a = p.parse_args(argv)
    try:
        a.fn(a)
    except (ConnectionError, socket.timeout, OSError) as e:
        raise SystemExit(f'pinctl: {e}')


if __name__ == '__main__':
    main()
