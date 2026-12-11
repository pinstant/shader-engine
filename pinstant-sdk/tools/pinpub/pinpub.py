#!/usr/bin/env python3
"""pinpub - publish games to the Pinstant marketplace.

Python 3.8+, standard library only. Designed to be driven by people, scripts
and AI agents: every command has --json output and clear exit codes.

    pinpub login --token <TOKEN> [--server public|URL]
    pinpub whoami
    pinpub creator create --id my-studio --name "My Studio" [--bio ..] [--url ..]
    pinpub creator list
    pinpub game create --from manifest.json [--license-note ..] [--video-url ..]
    pinpub game update --from manifest.json [...]     (same, game must exist)
    pinpub media upload <game_id> <icon|hero|logo|card|cover|screenshot|video> <file> [--caption ..]
    pinpub media clear-screenshots <game_id>
    pinpub publish <id>-<version>.tar.zst [--id <game_id>] [--channel dev|release]
    pinpub promote <game_id> <version>                (dev -> release, through approval)
    pinpub status [<game_id>]
    pinpub update-plan <game_id> --from <version>

Get a token on the marketplace web UI: Account -> "Create an API token".
The server is the public store (https://pinstant.ezmuze.co.uk). Games go to
its DEV channel unless `publish --channel release`: dev builds need no review
(unless they ask for privileged permissions) and only consoles in developer
mode see them. Release needs the user's go every time. Commands that change
something print the store (and channel) first. Tokens are kept per server in
~/.config/pinpub/config.json (or %APPDATA%\\pinpub\\config.json);
PINPUB_TOKEN / PINPUB_SERVER override them.

Exit codes: 0 ok, 1 usage/local error, 2 not signed in / not allowed (401/403),
3 rejected by validation (400/404/409/413/415/422), 4 server or network error.

SPDX-License-Identifier: MIT
Copyright (c) 2026 The Pinstant SDK authors
"""
import argparse
import json
import mimetypes
import os
import re
import sys
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

PUBLIC_SERVER = "https://pinstant.ezmuze.co.uk"      # the public store
DEFAULT_SERVER = PUBLIC_SERVER                       # games go to its dev channel unless --channel release
NAS_SERVER = "http://store.local:8095"             # the old LAN store (being retired): only by name
SERVER_ALIASES = {"public": PUBLIC_SERVER, "nas": NAS_SERVER}
WRITES = {("login", None), ("creator", "create"), ("game", "create"), ("game", "update"),
          ("media", "upload"), ("media", "clear-screenshots"), ("publish", None), ("lib", "publish"),
          ("lib", "yank"), ("lib", "sdk-cap"), ("lib", "compat"), ("promote", None)}
EXIT_OK, EXIT_USAGE, EXIT_AUTH, EXIT_REJECTED, EXIT_SERVER = 0, 1, 2, 3, 4
PKG_NAME_RE = re.compile(r"^(?P<id>[a-z0-9.-]+)-(?P<version>\d+)\.tar\.zst$")


class Fail(Exception):
    def __init__(self, code, message, body=None):
        super().__init__(message)
        self.code, self.message, self.body = code, message, body


# --------------------------------------------------------------------------- config

def config_path() -> Path:
    if os.name == "nt" and os.environ.get("APPDATA"):
        return Path(os.environ["APPDATA"]) / "pinpub" / "config.json"
    return Path(os.environ.get("XDG_CONFIG_HOME", Path.home() / ".config")) / "pinpub" / "config.json"


def load_config() -> dict:
    try:
        cfg = json.loads(config_path().read_text())
    except (OSError, ValueError):
        cfg = {}
    tokens = cfg.get("tokens") if isinstance(cfg.get("tokens"), dict) else {}
    if cfg.get("token"):                                   # the older one-token format
        tokens.setdefault(server_url(cfg.get("server") or DEFAULT_SERVER), cfg["token"])
    saved = server_url(cfg.get("server") or DEFAULT_SERVER)
    cfg = {"tokens": tokens,
           "server": DEFAULT_SERVER if saved == NAS_SERVER else saved}      # the NAS default of older configs
    if os.environ.get("PINPUB_SERVER"):
        cfg["server"] = server_url(os.environ["PINPUB_SERVER"])
    cfg["token"] = tokens.get(cfg["server"])
    if os.environ.get("PINPUB_TOKEN"):
        cfg["token"] = os.environ["PINPUB_TOKEN"]
    return cfg


def server_url(v: str) -> str:
    """nas | public | URL -> URL without a trailing slash."""
    return SERVER_ALIASES.get(v, v).rstrip("/")


def save_config(cfg: dict):
    p = config_path()
    p.parent.mkdir(parents=True, exist_ok=True)
    tmp = p.with_suffix(".tmp")
    tmp.write_text(json.dumps(cfg, indent=2))
    try:
        os.chmod(tmp, 0o600)
    except OSError:
        pass
    os.replace(tmp, p)


# --------------------------------------------------------------------------- HTTP

def request(cfg, method, path, body=None, json_body=None, headers=None, auth=True, timeout=60, length=None):
    url = cfg["server"].rstrip("/") + path
    h = {"Accept": "application/json", "User-Agent": "pinpub/1"}
    if headers:
        h.update(headers)
    if auth:
        if not cfg.get("token"):
            raise Fail(EXIT_AUTH, "not signed in: run `pinpub login --token <TOKEN>` "
                                  "(create a token on the web UI: Account -> Create an API token)")
        h["Authorization"] = "Bearer " + cfg["token"]
    data = body
    if json_body is not None:
        data = json.dumps(json_body).encode()
        h["Content-Type"] = "application/json"
    if length is not None:
        h["Content-Length"] = str(length)
    req = urllib.request.Request(url, data=data, method=method, headers=h)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            raw = r.read()
            return json.loads(raw) if raw else {}
    except urllib.error.HTTPError as e:
        raw = e.read()
        try:
            b = json.loads(raw)
        except ValueError:
            b = {"error": raw.decode(errors="replace")[:500] or e.reason}
        msg = b.get("error", str(e.reason))
        if e.code in (401, 403):
            raise Fail(EXIT_AUTH, f"{e.code}: {msg}", b)
        if 400 <= e.code < 500:
            raise Fail(EXIT_REJECTED, f"{e.code}: {msg}", b)
        raise Fail(EXIT_SERVER, f"{e.code}: {msg}", b)
    except (urllib.error.URLError, OSError) as e:
        raise Fail(EXIT_SERVER, f"cannot reach {cfg['server']}: {getattr(e, 'reason', e)}")


# --------------------------------------------------------------------------- commands

def cmd_login(cfg, a):
    cfg["token"] = a.token
    me = request(cfg, "GET", "/api/v1/me")
    try:
        old = json.loads(config_path().read_text())
    except (OSError, ValueError):
        old = {}
    default = server_url(old.get("server") or DEFAULT_SERVER)
    if cfg["server"] != NAS_SERVER:             # signing in to the NAS (retiring) never makes it the default
        default = cfg["server"]
    save_config({"server": default, "tokens": dict(cfg["tokens"], **{cfg["server"]: cfg["token"]})})
    return me, f"signed in to {cfg['server']} as {me['username']} ({me['role']}); saved to {config_path()}"


def cmd_whoami(cfg, a):
    me = request(cfg, "GET", "/api/v1/me")
    crs = ", ".join(c["id"] for c in me.get("creators", [])) or "none"
    return me, f"{me['username']} ({me['role']}) on {cfg['server']}; creators: {crs}"


def cmd_creator_create(cfg, a):
    body = {"id": a.id, "name": a.name, "bio": a.bio or "", "url": a.url or ""}
    if a.link:
        body["links"] = [{"type": "website", "url": u} for u in a.link]
    c = request(cfg, "POST", "/api/v1/publish/creators", json_body=body)
    return c, f"creator {c['id']} ({c['name']}) saved"


def cmd_creator_list(cfg, a):
    r = request(cfg, "GET", "/api/v1/publish/creators")
    return r, "\n".join(f"{c['id']}\t{c['name']}" for c in r["creators"]) or "no creators (pinpub creator create ...)"


META_KEYS = ("id", "title", "creator", "category", "age_rating", "description", "links", "license")


def _meta_from(a, must_exist):
    try:
        m = json.loads(Path(a.from_).read_text(encoding="utf-8"))
    except (OSError, ValueError) as e:
        raise Fail(EXIT_USAGE, f"cannot read {a.from_}: {e}")
    meta = {k: m[k] for k in META_KEYS if k in m}
    if m.get("type") == "shell":
        meta["category"] = "Dashboards"
    if a.license_note is not None:
        meta["license_note"] = a.license_note
    if a.video_url is not None:
        meta["video_url"] = a.video_url
    if a.description_file:
        meta["description"] = Path(a.description_file).read_text(encoding="utf-8")
    return meta


def cmd_game_save(cfg, a, create):
    meta = _meta_from(a, not create)
    gid = meta.get("id")
    if not gid:
        raise Fail(EXIT_USAGE, "manifest has no id")
    exists = True
    try:
        request(cfg, "GET", f"/api/v1/publish/games/{urllib.parse.quote(gid)}")
    except Fail as e:
        if e.body and e.body.get("code") == "not_found":
            exists = False
        else:
            raise
    if create and exists:
        raise Fail(EXIT_REJECTED, f"game {gid} already exists; use `pinpub game update`")
    if not create and not exists:
        raise Fail(EXIT_REJECTED, f"game {gid} does not exist; use `pinpub game create`")
    d = request(cfg, "POST", "/api/v1/publish/games", json_body=meta)
    return d, f"game {d['id']} {'created' if create else 'updated'}: {cfg['server']}/game/{d['id']}"


def cmd_media_upload(cfg, a):
    p = Path(a.file)
    if not p.is_file():
        raise Fail(EXIT_USAGE, f"no such file: {p}")
    q = urllib.parse.urlencode({"kind": a.kind, "caption": a.caption or ""})
    ctype = mimetypes.guess_type(p.name)[0] or "application/octet-stream"
    with open(p, "rb") as f:
        r = request(cfg, "POST", f"/api/v1/publish/games/{urllib.parse.quote(a.game_id)}/media?{q}", body=f,
                    headers={"Content-Type": ctype}, length=p.stat().st_size, timeout=600)
    text = f"{r['kind']} uploaded: {cfg['server']}{r['url']}"
    for w in r.get("warnings", []):
        text += f"\n  warning: {w}"
    return r, text


def cmd_media_clear(cfg, a):
    r = request(cfg, "DELETE", f"/api/v1/publish/games/{urllib.parse.quote(a.game_id)}/screenshots")
    return r, "screenshots removed"


def _package_manifest(path: Path):
    """The package's manifest.json, or None if it cannot be read here (no `zstandard`, not a package)."""
    try:
        import tarfile
        import zstandard
        with open(path, "rb") as f:
            zr = zstandard.ZstdDecompressor(max_window_size=1 << 31).stream_reader(f)
            with tarfile.open(fileobj=zr, mode="r|") as tf:
                for mem in tf:
                    if mem.name.lstrip("./") == "manifest.json":
                        return json.loads(tf.extractfile(mem).read())
    except Exception:
        pass
    return None


# Features that were previews once and are not now: a package built while one was a preview still
# carries its marker, and is published like any other. Vulkan left preview in SDK 1.0.0-rc16.
PREVIEW_GRADUATED = ("vulkan",)


def _refuse_preview(path: Path):
    """Packages built with a preview feature (manifest "preview": [...]) are for private and
    developer use: no store takes them yet (docs/versioning.md, "Previews")."""
    m = _package_manifest(path)
    previews = m.get("preview") if isinstance(m, dict) else None
    if isinstance(previews, str):
        previews = [previews]
    previews = [str(p) for p in previews if str(p) not in PREVIEW_GRADUATED] if isinstance(previews, list) else []
    if previews:
        names = ", ".join(previews)
        raise Fail(EXIT_REJECTED, f"{path.name} is built with a preview feature ({names}) and cannot be published "
                                  "to a store yet; it stays a private/developer package (docs/versioning.md)")
    # A package that records where its licence stands (shader screensavers: docs/shader-savers.md)
    # is published only once that is settled.
    lt = m.get("license_terms") if isinstance(m, dict) else None
    if isinstance(lt, dict) and "status" in lt and lt["status"] != "confirmed":
        raise Fail(EXIT_REJECTED, f"{path.name}: its licence is not confirmed (license_terms.status is "
                                  f"\"{lt['status']}\") and it cannot be published to a store")


def _package_id(path: Path, explicit):
    if explicit:
        return explicit
    m = _package_manifest(path)              # read the manifest if `zstandard` is installed
    if isinstance(m, dict) and "id" in m:
        return m["id"]
    m = PKG_NAME_RE.match(path.name)
    if not m:
        raise Fail(EXIT_USAGE, f"cannot tell the game id from {path.name!r}: name it <id>-<version>.tar.zst "
                               "(as pinpkg does) or pass --id")
    return m.group("id")


def cmd_publish(cfg, a):
    p = Path(a.package)
    if not p.is_file():
        raise Fail(EXIT_USAGE, f"no such file: {p}")
    _refuse_preview(p)                       # before anything is sent
    gid = _package_id(p, a.id)
    ch = "release" if a.channel in ("release", "stable") else "dev"
    if ch == "release" and not a.json:
        print("pinpub: RELEASE channel: every console gets this version once it is approved "
              "(dev builds: leave out --channel release)", file=sys.stderr)
    if not a.json:
        print(f"uploading {p.name} ({p.stat().st_size} bytes) as {gid}; the server validates it and builds "
              "the delta from the previous version...", file=sys.stderr)
    with open(p, "rb") as f:
        r = request(cfg, "POST", f"/api/v1/publish/games/{urllib.parse.quote(gid)}/versions?channel={ch}", body=f,
                    headers={"Content-Type": "application/octet-stream"}, length=p.stat().st_size,
                    timeout=a.timeout)
    lines = [f"{r['id']} version {r['version']} ({r.get('version_name', '')}): {r.get('status', 'published')}"
             f", channel {r.get('channel', ch)}",
             f"  full:  {r['full']['url']}  {r['full']['size']} bytes  sha256 {r['full']['sha256']}"]
    if r.get("delta"):
        d = r["delta"]
        lines.append(f"  delta: {d['from']} -> {d['to']}  {d['size']} bytes  (verified on the server)")
    for w in r.get("warnings", []):
        lines.append(f"  warning: {w}")
    return r, "\n".join(lines)


def cmd_promote(cfg, a):
    r = request(cfg, "POST", f"/api/v1/publish/games/{urllib.parse.quote(a.game_id)}/versions/{a.version}/promote")
    if r.get("status") == "pending_approval":
        return r, f"{a.game_id} version {a.version}: release requested; it stays on the dev channel until an admin approves it"
    return r, f"{a.game_id} version {a.version}: now a release"


# --------------------------------------------------------------------------- libraries (docs/libraries.md)

def _lib_ver(v):
    if not re.match(r"^\d+\.\d+\.\d+-r\d+$", v or ""):
        raise Fail(EXIT_USAGE, f"version must be <MAJOR.MINOR.PATCH>-r<revision>, e.g. 5.4.6-r1 (got {v!r})")
    return v


def cmd_lib_publish(cfg, a):
    p = Path(a.archive)
    if not p.is_file():
        raise Fail(EXIT_USAGE, f"no such file: {p} (make it with `pin lib package`)")
    if not a.json:
        print(f"uploading {p.name} ({p.stat().st_size} bytes); the server checks lib.json, licences and "
              "every file's sha256...", file=sys.stderr)
    with open(p, "rb") as f:
        r = request(cfg, "POST", "/api/v1/publish/libs", body=f, length=p.stat().st_size,
                    headers={"Content-Type": "application/octet-stream"}, timeout=a.timeout)
    return r, (f"{r['name']} {r['version']}-r{r['revision']}: {r.get('status', 'published')}\n"
               f"  SDK {r['sdk']}  licence {r['license']}  {r['size']} bytes  sha256 {r['sha256']}")


def cmd_lib_yank(cfg, a):
    r = request(cfg, "POST", f"/api/v1/publish/libs/{urllib.parse.quote(a.name)}/versions/{_lib_ver(a.version)}/yank",
                json_body={"yanked": not a.undo})
    return r, f"{a.name} {a.version}: {'yanked' if r['yanked'] else 'available again'}"


def cmd_lib_sdk_cap(cfg, a):
    r = request(cfg, "POST", f"/api/v1/publish/libs/{urllib.parse.quote(a.name)}/versions/{_lib_ver(a.version)}/sdk",
                json_body={"max": a.max})
    return r, f"{a.name} {a.version}: SDK range now {r['sdk']}"


def cmd_lib_compat(cfg, a):
    r = request(cfg, "POST", f"/api/v1/admin/libs/{urllib.parse.quote(a.name)}/versions/{_lib_ver(a.version)}/compat",
                json_body={"sdk": a.sdk, "result": a.result, "log": a.log or ""})
    return r, f"{a.name} {a.version}: SDK {a.sdk} {a.result}"


def cmd_lib_info(cfg, a):
    r = request(cfg, "GET", f"/api/v1/libs/{urllib.parse.quote(a.name)}", auth=bool(cfg.get("token")))
    lines = [f"{r['name']}: {r['description']} (licence {r.get('license')}, owner {r.get('owner')})"]
    for v in r["versions"]:
        tested = ", ".join(f"{s} {c['result']}" for s, c in sorted(v.get("compat", {}).items())) or "not yet"
        lines.append(f"  {v['version']}-r{v['revision']}{' (yanked)' if v['yanked'] else ''}  SDK {v['sdk']}  "
                     f"tested: {tested}")
    return r, "\n".join(lines)


def cmd_status(cfg, a):
    if not a.game_id:
        r = request(cfg, "GET", "/api/v1/publish/games")
        rows = [f"{g['id']}\tv{g['latest_version']}\t{g['title']}" + ("\t(hidden)" if g.get("hidden") else "")
                for g in r["games"]]
        return r, "\n".join(rows) or "no games yet"
    d = request(cfg, "GET", f"/api/v1/publish/games/{urllib.parse.quote(a.game_id)}")
    lines = [f"{d['title']} ({d['id']}) by {d['creator']['name']}; latest public version: {d['latest_version']}",
             f"  store page: {cfg['server']}/game/{d['id']}" + ("  [hidden]" if d.get("hidden") else "")]
    for v in d["versions"]:
        lines.append(f"  v{v['version']} {v['version_name']}: {v['status']}, {v['size']} bytes, "
                     f"sdk_api {v['sdk_api']} sdk {v['sdk_version'] or '?'}")
    for x in d.get("deltas", []):
        lines.append(f"  delta {x['from']}->{x['to']}: {x['size']} bytes")
    return d, "\n".join(lines)


def cmd_plan(cfg, a):
    r = request(cfg, "GET", f"/api/v1/games/{urllib.parse.quote(a.game_id)}/update?from={a.from_v}", auth=False)
    return r, json.dumps(r, indent=2)


# --------------------------------------------------------------------------- main

def main(argv=None):
    common = argparse.ArgumentParser(add_help=False)   # accepted before or after the command
    common.add_argument("--server", default=argparse.SUPPRESS, help=f"public, nas or a marketplace URL (default: public, {DEFAULT_SERVER})")
    common.add_argument("--json", action="store_true", default=argparse.SUPPRESS,
                        help="machine-readable output on stdout")
    ap = argparse.ArgumentParser(prog="pinpub", description="Publish games to the Pinstant marketplace.",
                                 parents=[common])
    _add = argparse._SubParsersAction.add_parser

    def add_parser(self, *args, **kw):
        kw.setdefault("parents", [common])
        return _add(self, *args, **kw)
    argparse._SubParsersAction.add_parser = add_parser
    sub = ap.add_subparsers(dest="cmd", required=True)

    s = sub.add_parser("login", help="store an API token")
    s.add_argument("--token", required=True)
    sub.add_parser("whoami")

    s = sub.add_parser("creator")
    cs = s.add_subparsers(dest="sub", required=True)
    c = cs.add_parser("create", help="register (or edit) a creator profile you own")
    c.add_argument("--id", required=True)
    c.add_argument("--name", required=True)
    c.add_argument("--bio")
    c.add_argument("--url")
    c.add_argument("--link", action="append")
    cs.add_parser("list")

    s = sub.add_parser("game")
    gs = s.add_subparsers(dest="sub", required=True)
    for name in ("create", "update"):
        g = gs.add_parser(name, help=f"{name} store metadata from a manifest.json")
        g.add_argument("--from", dest="from_", required=True, metavar="manifest.json")
        g.add_argument("--description-file")
        g.add_argument("--license-note")
        g.add_argument("--video-url")

    s = sub.add_parser("media")
    ms = s.add_subparsers(dest="sub", required=True)
    m = ms.add_parser("upload")
    m.add_argument("game_id")
    m.add_argument("kind", choices=["icon", "hero", "logo", "card", "banner", "cover", "screenshot", "video"])
    m.add_argument("file")
    m.add_argument("--caption")
    m = ms.add_parser("clear-screenshots")
    m.add_argument("game_id")

    s = sub.add_parser("publish", help="upload a full package (<id>-<version>.tar.zst)")
    s.add_argument("package")
    s.add_argument("--id", help="game id (default: from the manifest or file name)")
    s.add_argument("--timeout", type=int, default=3600)
    s.add_argument("--channel", choices=["dev", "release", "stable"], default="dev",
                   help="dev (default: developer-mode consoles only, no review unless privileged) or release "
                        "(every console, after review; ask the user first)")
    s = sub.add_parser("promote", help="ask for a dev-channel version to become a release (admins: at once)")
    s.add_argument("game_id")
    s.add_argument("version", type=int)

    s = sub.add_parser("lib", help="library registry: publish / yank / sdk-cap / compat / info")
    ls = s.add_subparsers(dest="sub", required=True)
    x = ls.add_parser("publish", help="upload <name>-<version>-r<rev>.tar.zst (from `pin lib package`)")
    x.add_argument("archive")
    x.add_argument("--timeout", type=int, default=600)
    x = ls.add_parser("yank", help="hide a version from new resolution (locked games keep it)")
    x.add_argument("name"); x.add_argument("version", help="e.g. 5.4.6-r1"); x.add_argument("--undo", action="store_true")
    x = ls.add_parser("sdk-cap", help="narrow a version's SDK range to < MAX")
    x.add_argument("name"); x.add_argument("version"); x.add_argument("max")
    x = ls.add_parser("compat", help="CI (admin): record an SDK test result")
    x.add_argument("name"); x.add_argument("version"); x.add_argument("--sdk", required=True)
    x.add_argument("--result", choices=["ok", "failed"], required=True); x.add_argument("--log")
    x = ls.add_parser("info"); x.add_argument("name")

    s = sub.add_parser("status")
    s.add_argument("game_id", nargs="?")
    s = sub.add_parser("update-plan")
    s.add_argument("game_id")
    s.add_argument("--from", dest="from_v", type=int, required=True)

    a = ap.parse_args(argv)
    argparse._SubParsersAction.add_parser = _add
    a.json = getattr(a, "json", False)
    a.server = getattr(a, "server", None)
    cfg = load_config()
    if a.server:
        cfg["server"] = server_url(a.server)
        if not os.environ.get("PINPUB_TOKEN"):
            cfg["token"] = cfg["tokens"].get(cfg["server"])
    if (a.cmd, getattr(a, "sub", None)) in WRITES:
        ch = ""
        if a.cmd == "publish":
            ch = ", channel: " + ("RELEASE" if a.channel in ("release", "stable") else "dev")
        print(f"pinpub: store: {cfg['server']}{ch}", file=sys.stderr)
    handlers = {
        ("login", None): cmd_login, ("whoami", None): cmd_whoami,
        ("creator", "create"): cmd_creator_create, ("creator", "list"): cmd_creator_list,
        ("game", "create"): lambda c, x: cmd_game_save(c, x, True),
        ("game", "update"): lambda c, x: cmd_game_save(c, x, False),
        ("media", "upload"): cmd_media_upload, ("media", "clear-screenshots"): cmd_media_clear,
        ("publish", None): cmd_publish, ("promote", None): cmd_promote, ("status", None): cmd_status, ("update-plan", None): cmd_plan,
        ("lib", "publish"): cmd_lib_publish, ("lib", "yank"): cmd_lib_yank, ("lib", "sdk-cap"): cmd_lib_sdk_cap,
        ("lib", "compat"): cmd_lib_compat, ("lib", "info"): cmd_lib_info,
    }
    try:
        data, text = handlers[(a.cmd, getattr(a, "sub", None))](cfg, a)
    except Fail as e:
        if a.json:
            print(json.dumps({"ok": False, "exit_code": e.code, "error": e.message,
                              **({"response": e.body} if e.body else {})}))
        else:
            print(f"pinpub: error: {e.message}", file=sys.stderr)
            if e.body and e.body.get("code"):
                print(f"pinpub: code: {e.body['code']}", file=sys.stderr)
        return e.code
    except KeyboardInterrupt:
        return EXIT_USAGE
    print(json.dumps({"ok": True, "result": data}) if a.json else text)
    return EXIT_OK


if __name__ == "__main__":
    sys.exit(main())
