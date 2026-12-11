#!/usr/bin/env python3
"""pinpkg - build a Pinstant game package (PLATFORM_PLAN.md section 5).

    pinpkg.py <staged game folder> [-o out_dir]

The folder must contain manifest.json (without "files"; any "files" list
is replaced), the entry ELF and the data. pinpkg:
  1. validates the manifest (docs/packaging.md),
  2. lists every file with its size and sha256 into manifest["files"],
  3. writes manifest.json back, and
  4. writes <id>-<version>.tar.zst: a ustar tar (manifest.json first, then
     all files sorted, mtime 0, uid/gid 0) compressed with zstd.

Needs Python 3.8+ and either the `zstandard` module (pip install zstandard)
or the `zstd` command-line tool.

SPDX-License-Identifier: MIT
Copyright (c) 2026 The Pinstant SDK authors
"""
import argparse
import hashlib
import io
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tarfile
import zlib

ID_RE = re.compile(r'^[a-z0-9]([a-z0-9-]*[a-z0-9])?(\.[a-z0-9]([a-z0-9-]*[a-z0-9])?)+$')
PEGI = {3, 7, 12, 16, 18}
# Game art, PLATFORM_PLAN.md 4a (same rules as the marketplace's art.py)
ART_FIXED = {'icon': (512, 512), 'hero': (1920, 620), 'card': (1280, 720), 'cover': (600, 900)}
LOGO_MAX = (1280, 400)
ART_REQUIRED = ('icon', 'hero', 'logo', 'card')     # cover is optional (falls back to card)
ART_KEYS = ('icon', 'hero', 'logo', 'card', 'cover')
ART_ALIASES = {'banner': 'card'}
# manifest "permissions" (PLATFORM_PLAN.md 6b), bits PIN_PERM_* in pin_abi.h
PERMISSIONS = ('storage.all', 'apps.manage', 'net', 'saves.all', 'system', 'input.inject')
SKIP_SUFFIXES = ('.pin-tmp',)
# Engines (PLATFORM_PLAN.md 6d)
APP_TYPES = ('game', 'shell', 'engine', 'os', 'app', 'bridge')
# "type": "app" (programs that are not games) must use one of these categories
# (docs/screensavers.md), as the store lists them; matched ignoring case, and
# "screensaver" is accepted for "Screen savers" (apps run over the idle dashboard).
APP_CATEGORIES = ('Media', 'Internet', 'Tools', 'Utilities', 'Streaming', 'Screen savers')
# docs/modal-apps.md: full = replaces the dashboard; modal = over it; micro = in the mini-dash too
PRESENTATIONS = ('full', 'modal', 'micro')
SCREENSAVER_CATEGORIES = ('screen savers', 'screensaver')
CHANNELS = ('stable', 'dev')
FORMAT_RE = re.compile(r'^[a-z0-9-]{1,32}$')
TAG_RE = re.compile(r'^[a-z0-9-]{1,32}$')
DERIVED_TAGS = ('emulated', 'native')      # derived by the marketplace / dashboard (6e)
FORMAT_KINDS = ('system', 'runtime')
SYSTEM_ART = ('icon', 'hero', 'logo', 'card')   # 4a sizes; shipped in the engine package
EXT_RE = re.compile(r'^\.[a-z0-9]{1,15}$')


class PackageError(Exception):
    pass


def png_size(path):
    with open(path, 'rb') as f:
        head = f.read(24)
    if len(head) < 24 or head[:8] != b'\x89PNG\r\n\x1a\n' or head[12:16] != b'IHDR':
        raise PackageError(f'{path}: not a PNG file')
    return struct.unpack('>II', head[16:24])


def png_info(path):
    """(width, height, has_transparent_pixels) for an 8-bit PNG. Pure Python
    (no Pillow): decodes the image to look at alpha / tRNS."""
    with open(path, 'rb') as f:
        d = f.read()
    if d[:8] != b'\x89PNG\r\n\x1a\n':
        raise PackageError(f'{path}: not a PNG file')
    i, idat, trns, plte, ihdr = 8, [], None, None, None
    while i + 8 <= len(d):
        n, t = struct.unpack('>I4s', d[i:i + 8])
        body = d[i + 8:i + 8 + n]
        if t == b'IHDR':
            ihdr = struct.unpack('>IIBBBBB', body)
        elif t == b'IDAT':
            idat.append(body)
        elif t == b'tRNS':
            trns = body
        elif t == b'PLTE':
            plte = body
        elif t == b'IEND':
            break
        i += 12 + n
    if not ihdr:
        raise PackageError(f'{path}: PNG without IHDR')
    w, h, depth, ctype, _, _, interlace = ihdr
    if depth != 8:
        raise PackageError(f'{path}: must be 8 bits per channel (is {depth})')
    if ctype in (0, 2):
        return w, h, trns is not None
    if ctype == 3:
        return w, h, trns is not None and any(b < 255 for b in trns)
    if interlace:
        raise PackageError(f'{path}: interlaced PNGs are not supported; save it non-interlaced')
    bpp = 2 if ctype == 4 else 4
    raw = zlib.decompress(b''.join(idat))
    stride = w * bpp
    prev = bytearray(stride)
    pos = 0
    for _ in range(h):
        ft = raw[pos]
        line = bytearray(raw[pos + 1:pos + 1 + stride])
        pos += 1 + stride
        if ft == 1:
            for x in range(bpp, stride):
                line[x] = (line[x] + line[x - bpp]) & 255
        elif ft == 2:
            for x in range(stride):
                line[x] = (line[x] + prev[x]) & 255
        elif ft == 3:
            for x in range(stride):
                a = line[x - bpp] if x >= bpp else 0
                line[x] = (line[x] + ((a + prev[x]) >> 1)) & 255
        elif ft == 4:
            for x in range(stride):
                a = line[x - bpp] if x >= bpp else 0
                c = prev[x - bpp] if x >= bpp else 0
                b = prev[x]
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                pr = a if pa <= pb and pa <= pc else (b if pb <= pc else c)
                line[x] = (line[x] + pr) & 255
        if min(line[bpp - 1::bpp]) < 255:
            return w, h, True
        prev = line
    return w, h, False


def check_art(path, key):
    """Errors (list of str) for one art file against PLATFORM_PLAN.md 4a."""
    try:
        w, h, transp = png_info(path)
    except (PackageError, zlib.error) as e:
        return [f'media.{key}: {e}']
    errs = []
    if key in ART_FIXED:
        want = ART_FIXED[key]
        if (w, h) != want:
            errs.append(f'media.{key}: is {w}x{h}, must be exactly {want[0]}x{want[1]} (PLATFORM_PLAN.md 4a)')
        if transp:
            errs.append(f'media.{key}: must be opaque (no transparent pixels)')
    elif key == 'logo':
        if w > LOGO_MAX[0] or h > LOGO_MAX[1] or w < 16 or h < 16:
            errs.append(f'media.logo: is {w}x{h}, must fit in {LOGO_MAX[0]}x{LOGO_MAX[1]}')
        if not transp:
            errs.append('media.logo: must have a transparent background (RGBA PNG); it is drawn over the hero')
    return errs


# Store bridges (docs/store-bridge.md): a package that is a script, a manifest and art.
BRIDGE_FORBIDDEN = ('entry', 'permissions', 'provides', 'requires', 'sdk_api', 'abi', 'presentation', 'background',
                    'content', 'suspend')
BRIDGE_KEYS = ('api', 'script', 'delivers', 'formats', 'id_prefix', 'hosts', 'folders', 'check_hours', 'max_item_mb')
BRIDGE_PREFIX_RE = re.compile(r'^[a-z0-9]+([.-][a-z0-9]+)*$')
BRIDGE_HOST_RE = re.compile(r'^(\*\.)?[a-z0-9]([a-z0-9-]*[a-z0-9])?(\.[a-z0-9]([a-z0-9-]*[a-z0-9])?)+$')
BRIDGE_FOLDER_RE = re.compile(r'^[a-z0-9-]{1,32}$')
BRIDGE_ART_EXT = ('.png', '.jpg')


def bridge_file_ok(rel, script):
    """A bridge package holds its script, art under media/ and a licence text."""
    if rel in (script, 'LICENSE', 'LICENSE.txt'):
        return True
    return rel.startswith('media/') and '/' not in rel[6:] and rel.lower().endswith(BRIDGE_ART_EXT)


def validate_bridge(m, root=None):
    """"type": "bridge". The console's bridge host is the authority on the
    "bridge" object (runtime/libpinbridge, `pin bridge check` runs it); these
    are the same rules, so a mistake shows before anything is built."""
    errs = []
    for k in BRIDGE_FORBIDDEN:
        if k in m:
            errs.append(f'manifest: a bridge has no "{k}" (it is a script, a manifest and art)')
    c = m.get('creator')
    if not isinstance(c, dict) or not all(isinstance(c.get(k), str) and c.get(k) for k in ('id', 'name')):
        errs.append('manifest: "creator" must be {"id", "name"}')
    d = m.get('description')
    if not isinstance(d, str) or not d:
        errs.append('manifest: missing "description" (say what the bridge shows and what it contacts)')
    elif len(d.encode()) > 4000:
        errs.append('manifest: "description" is longer than 4000 bytes')
    if not isinstance(m.get('license'), str) or not m.get('license'):
        errs.append('manifest: "license" must be an SPDX id string, e.g. "MIT"')
    if 'channel' in m and m['channel'] not in CHANNELS:
        errs.append('manifest: "channel" must be "stable" (default) or "dev"')
    b = m.get('bridge')
    if not isinstance(b, dict):
        return errs + ['manifest: a bridge needs a "bridge" object (docs/store-bridge.md)']
    for k in b:
        if k not in BRIDGE_KEYS:
            errs.append(f'manifest: unknown key "bridge.{k}"')
    if b.get('api') != 1:
        errs.append('manifest: "bridge.api" must be 1')
    script = b.get('script', 'bridge.lua')
    if not isinstance(script, str) or '/' in script or '\\' in script or not script.endswith('.lua'):
        errs.append('manifest: "bridge.script" must be a .lua file at the top of the package')
        script = 'bridge.lua'
    if b.get('delivers') != ['data']:
        errs.append('manifest: "bridge.delivers" must be ["data"]: a bridge delivers files an installed engine runs, '
                    'never programs')
    f = b.get('formats')
    if not isinstance(f, list) or not f or len(f) > 32 or not all(isinstance(x, str) and FORMAT_RE.match(x) for x in f):
        errs.append('manifest: "bridge.formats" must list 1..32 format names ([a-z0-9-])')
    p = b.get('id_prefix')
    if not isinstance(p, str) or len(p) > 31 or not BRIDGE_PREFIX_RE.match(p):
        errs.append('manifest: "bridge.id_prefix" must be like "bridged.example" ([a-z0-9.-], <= 31 characters)')
    h = b.get('hosts', [])
    if not isinstance(h, list) or len(h) > 16 or not all(isinstance(x, str) and len(x) < 128 and BRIDGE_HOST_RE.match(x) for x in h):
        errs.append('manifest: "bridge.hosts" must list up to 16 host names (https only; "*.example.org" allowed)')
    fo = b.get('folders', [])
    if not isinstance(fo, list) or len(fo) > 8 or not all(isinstance(x, str) and BRIDGE_FOLDER_RE.match(x) for x in fo):
        errs.append('manifest: "bridge.folders" must list up to 8 folder names ([a-z0-9-])')
    if isinstance(h, list) and isinstance(fo, list) and not h and not fo:
        errs.append('manifest: a bridge needs at least one entry in "bridge.hosts" or "bridge.folders"')
    for k, lo, hi in (('check_hours', 1, 24 * 30), ('max_item_mb', 1, 256)):
        v = b.get(k)
        if v is not None and (not isinstance(v, int) or isinstance(v, bool) or not lo <= v <= hi):
            errs.append(f'manifest: "bridge.{k}" must be an integer {lo}..{hi}')
    media = m.get('media')
    if media is not None:                              # optional here; the store wants it to list the bridge
        if not isinstance(media, dict):
            errs.append('manifest: "media" must be an object')
        else:
            for key, rel in media.items():
                if key not in ART_KEYS:
                    errs.append(f'manifest: unknown media key "{key}" (use {", ".join(ART_KEYS)})')
                elif not isinstance(rel, str) or not bridge_file_ok(rel, script) or not rel.startswith('media/'):
                    errs.append(f'manifest: media.{key} must be a PNG or JPEG directly under media/')
                elif root is not None and not os.path.isfile(os.path.join(root, rel)):
                    errs.append(f'manifest: media.{key} file "{rel}" not found')
                elif root is not None:
                    errs += ['manifest: ' + e for e in check_art(os.path.join(root, rel), key)]
    if root is not None:
        if not os.path.isfile(os.path.join(root, script)):
            errs.append(f'manifest: the script "{script}" is not in the package folder')
        for rel in list_files(root):
            if not bridge_file_ok(rel, script):
                errs.append(f'package: {rel} is not allowed in a bridge (its script, art under media/, LICENSE)')
    return errs


def validate_manifest(m, root=None):
    """Return a list of error strings (empty = valid)."""
    errs = []

    def need(key, typ):
        if key not in m:
            errs.append(f'manifest: missing "{key}"')
            return None
        if not isinstance(m[key], typ):
            errs.append(f'manifest: "{key}" must be {typ.__name__ if isinstance(typ, type) else typ}')
            return None
        return m[key]

    gid = need('id', str)
    if gid is not None and (len(gid) > 64 or not ID_RE.match(gid)):
        errs.append('manifest: "id" must be reverse-DNS, [a-z0-9.-], <= 64 chars, e.g. "com.example.mygame"')
    title = need('title', str)
    if title is not None and not (1 <= len(title) <= 63):
        errs.append('manifest: "title" must be 1..63 characters')
    v = need('version', int)
    if v is not None and (isinstance(v, bool) or v < 1):
        errs.append('manifest: "version" must be an integer >= 1 (build number, strictly increasing)')
    need('version_name', str)
    if m.get('type') == 'bridge':
        return errs + validate_bridge(m, root)
    # engine-run games have no ELF, so no sdk_api (the engine has one)
    api = need('sdk_api', int) if not ((m.get('type', 'game') in ('game', 'app') and 'requires' in m)
                                      or m.get('type') == 'os') else None
    if api is not None and api < 1:
        errs.append('manifest: "sdk_api" must be >= 1')
    typ = m.get('type', 'game')
    req = m.get('requires')
    # an engine-run game, or a data-only screensaver run by an engine (docs/shader-savers.md)
    engine_run = typ in ('game', 'app') and req is not None
    if typ == 'app' and req is not None and str(m.get('category', '')).lower() not in SCREENSAVER_CATEGORIES:
        errs.append('manifest: only a screensaver app ("category": "Screen savers") may be run by an engine ("requires")')
    if engine_run:
        # Engine-run game (6d): no ELF; content files run by an engine.
        entry = None
        if 'entry' in m:
            errs.append('manifest: an engine-run game ("requires") has no "entry"')
        errs += validate_engine_game(m, root)
    elif typ == 'os':
        # System package (PLATFORM_PLAN.md 3a): kernel8.img + os.json at the root, no ELF entry
        entry = None
        if 'entry' in m:
            errs.append('manifest: an "os" package has no "entry"')
        if not isinstance(m.get('abi'), dict):
            errs.append('manifest: an "os" package needs "abi": {"major", "minor"} = the ABI the kernel provides')
        if root is not None:
            for f in ('kernel8.img', 'os.json'):
                if not os.path.isfile(os.path.join(root, f)):
                    errs.append(f'manifest: an "os" package needs {f} at the package root')
            try:
                with open(os.path.join(root, 'os.json'), encoding='utf-8') as fh:
                    if not isinstance(json.load(fh), dict):
                        errs.append('manifest: os.json must be a JSON object')
            except (OSError, ValueError):
                pass
    else:
        entry = need('entry', str)
        if 'content' in m:
            errs.append('manifest: "content" is only for engine-run games (with "requires.format")')
    if typ == 'engine':
        errs += validate_provides(m.get('provides'), root)
    elif 'provides' in m:
        errs.append('manifest: "provides" is only for "type": "engine"')
    c = need('creator', dict)
    if c is not None:
        for k in ('id', 'name'):
            if not isinstance(c.get(k), str) or not c.get(k):
                errs.append(f'manifest: "creator.{k}" must be a non-empty string')
    cat = need('category', str)
    if typ == 'app' and cat is not None and cat.lower() not in [c.lower() for c in APP_CATEGORIES] + ['screensaver']:
        errs.append('manifest: the app "category" must be one of ' + ', '.join(APP_CATEGORIES))
    if typ == 'app' and isinstance(cat, str) and cat.lower() in SCREENSAVER_CATEGORIES and m.get('suspend', 'none') != 'none':
        errs.append('manifest: a screensaver is never suspended: leave "suspend" out (or "none")')
    pres = m.get('presentation')
    if pres is not None:
        if typ != 'app':
            errs.append('manifest: "presentation" is only for "type": "app"')
        elif pres not in PRESENTATIONS:
            errs.append('manifest: "presentation" must be one of ' + ', '.join(PRESENTATIONS))
        elif pres != 'full' and isinstance(cat, str) and cat.lower() in SCREENSAVER_CATEGORIES:
            errs.append('manifest: a screensaver always runs full screen: leave "presentation" out')
        elif pres != 'full' and m.get('suspend', 'none') != 'none':
            errs.append('manifest: modal apps and microapps are never suspended: leave "suspend" out (or "none")')
    bg = m.get('background')
    if bg is not None:
        if not isinstance(bg, bool):
            errs.append('manifest: "background" must be true or false')
        elif bg and pres != 'micro':
            errs.append('manifest: "background": true is only for microapps ("presentation": "micro")')
    ar = need('age_rating', dict) if typ != 'app' or 'age_rating' in m else None
    if ar is not None:
        if not isinstance(ar.get('system'), str):
            errs.append('manifest: "age_rating.system" must be a string ("PEGI")')
        val = ar.get('value')
        if not isinstance(val, int):
            errs.append('manifest: "age_rating.value" must be an integer')
        elif ar.get('system') == 'PEGI' and val not in PEGI:
            errs.append('manifest: PEGI "age_rating.value" must be one of 3, 7, 12, 16, 18')
    d = need('description', str)
    if d is not None and len(d.encode()) > 4000:
        errs.append('manifest: "description" is longer than 4000 bytes')
    if 'links' in m:
        if not isinstance(m['links'], list) or not all(
                isinstance(l, dict) and isinstance(l.get('type'), str) and isinstance(l.get('url'), str)
                for l in m['links']):
            errs.append('manifest: "links" must be a list of {"type","url"}')
    if 'tags' in m:
        errs += validate_tags(m['tags'])
    if 'abi' in m:      # the kernel ABI the program needs (docs/versioning.md)
        ab = m['abi']
        if not (isinstance(ab, dict) and set(ab) == {'major', 'minor'} and
                all(isinstance(ab[k], int) and not isinstance(ab[k], bool) for k in ab) and
                ab['major'] >= 1 and ab['minor'] >= 0):
            errs.append('manifest: "abi" must be {"major": N >= 1, "minor": N >= 0} (pin fills it in)')
        elif isinstance(api, int) and ab['major'] != api:
            errs.append('manifest: "abi.major" must equal "sdk_api"')
        if m.get('type', 'game') in ('game', 'app') and 'requires' in m:
            errs.append('manifest: an engine-run game has no "abi" (its engine does)')
    if 'license' in m and not isinstance(m['license'], str):
        errs.append('manifest: "license" must be an SPDX id string, e.g. "MIT", "GPL-2.0-only", "Proprietary"')
    errs += validate_license_terms(m)
    if typ not in APP_TYPES:
        errs.append('manifest: "type" must be "game" (default), "engine", "shell", "app", "bridge" or "os"')
    if 'channel' in m and m['channel'] not in CHANNELS:
        errs.append('manifest: "channel" must be "stable" (default) or "dev"')
    perms = m.get('permissions', [])
    if not isinstance(perms, list) or not all(isinstance(p, str) for p in perms):
        errs.append('manifest: "permissions" must be a list of strings')
    else:
        bad = [p for p in perms if p not in PERMISSIONS]
        if bad:
            errs.append(f'manifest: unknown permissions {bad} (known: {", ".join(PERMISSIONS)})')
        if perms and typ in ('game', 'os'):
            errs.append('manifest: "permissions" are for shells and engines only in v1 (PLATFORM_PLAN.md 6b/6d)')
        if typ == 'engine' and set(perms) - {'net'}:
            errs.append('manifest: engines may only request "net" (anything else is for shells)')
        if typ == 'app' and set(perms) - {'net', 'input.inject'}:
            errs.append('manifest: apps may only request "net" and "input.inject" (anything else is for shells)')
    media = need('media', dict)
    if media is not None:
        for k in list(media):
            if k in ART_ALIASES:
                if ART_ALIASES[k] in media and media[ART_ALIASES[k]] != media[k]:
                    errs.append(f'manifest: media.{k} is an alias of media.{ART_ALIASES[k]}; give only one')
            elif k not in ART_KEYS:
                errs.append(f'manifest: unknown media key "{k}" (use {", ".join(ART_KEYS)}; '
                            'screenshots/video go to the marketplace only)')
        art = {ART_ALIASES.get(k, k): v for k, v in media.items()}
        for key in ART_KEYS:
            rel = art.get(key)
            if rel is None:
                if key in ART_REQUIRED:
                    size = ART_FIXED.get(key, LOGO_MAX)
                    errs.append(f'manifest: "media.{key}" missing (PNG {size[0]}x{size[1]}'
                                f'{", transparent" if key == "logo" else ""}; `pin art` makes placeholders)')
                continue
            if not isinstance(rel, str) or not rel.startswith('media/'):
                errs.append(f'manifest: media.{key} must be a path under media/, e.g. "media/{key}.png"')
                continue
            if root is None:
                continue
            p = os.path.join(root, rel)
            if not os.path.isfile(p):
                errs.append(f'manifest: media.{key} file "{rel}" not found')
                continue
            errs += ['manifest: ' + e for e in check_art(p, key)]
    if entry is not None and root is not None and not os.path.isfile(os.path.join(root, entry)):
        errs.append(f'manifest: entry "{entry}" not found in the package folder')
    return errs


def validate_tags(tags):
    if not isinstance(tags, list) or not all(isinstance(t, str) for t in tags):
        return ['manifest: "tags" must be a list of strings']
    errs = []
    if len(tags) > 10:
        errs.append('manifest: at most 10 "tags"')
    bad = [t for t in tags if not TAG_RE.match(t)]
    if bad:
        errs.append(f'manifest: tags {bad} must be lowercase [a-z0-9-], <= 32 chars')
    derived = [t for t in tags if t in DERIVED_TAGS]
    if derived:
        errs.append(f'manifest: tags {derived} are derived automatically (PLATFORM_PLAN.md 6e); remove them')
    if len(set(tags)) != len(tags):
        errs.append('manifest: a tag is listed twice')
    return errs


def validate_system(w, sysm, fmt, root=None):
    """provides[].system for a "kind": "system" format (6e)."""
    if not isinstance(sysm, dict):
        return [f'{w}: a "kind": "system" format needs "system": {{"name", "maker", "year", '
                f'"generation", "description", "media": {{"icon","hero","logo","card"}}}}']
    errs = []
    for k in ('name', 'maker', 'description'):
        if not isinstance(sysm.get(k), str) or not sysm.get(k):
            errs.append(f'{w}.system.{k} must be a non-empty string')
    if isinstance(sysm.get('name'), str) and len(sysm['name']) > 63:
        errs.append(f'{w}.system.name is longer than 63 characters')
    if isinstance(sysm.get('description'), str) and len(sysm['description'].encode()) > 2000:
        errs.append(f'{w}.system.description is longer than 2000 bytes')
    for k, lo, hi in (('year', 1950, 2100), ('generation', 1, 20)):
        v = sysm.get(k)
        if v is not None and (not isinstance(v, int) or isinstance(v, bool) or not lo <= v <= hi):
            errs.append(f'{w}.system.{k} must be an integer {lo}..{hi}')
    if 'year' not in sysm:
        errs.append(f'{w}.system.year is required (first release year)')
    unknown = set(sysm) - {'name', 'maker', 'year', 'generation', 'description', 'media'}
    if unknown:
        errs.append(f'{w}.system: unknown keys {sorted(unknown)}')
    media = sysm.get('media')
    if not isinstance(media, dict):
        errs.append(f'{w}.system.media must be {{"icon","hero","logo","card"}} '
                    f'(e.g. "media/systems/{fmt}/icon.png"; `pin art` makes placeholders)')
        return errs
    for k in SYSTEM_ART:
        rel = media.get(k)
        if not isinstance(rel, str) or not rel.startswith('media/'):
            errs.append(f'{w}.system.media.{k} must be a path under media/, e.g. "media/systems/{fmt}/{k}.png"')
            continue
        if root is None:
            continue
        p = os.path.join(root, rel)
        if not os.path.isfile(p):
            errs.append(f'{w}.system.media.{k} file "{rel}" not found')
        else:
            errs += [f'{w}.system.media.{k}: ' + e for e in check_art(p, k)]
    for k in set(media) - set(SYSTEM_ART):
        errs.append(f'{w}.system.media: unknown key "{k}"')
    return errs


def validate_provides(prov, root=None):
    """Engine "provides": [{"format","name","extensions","format_api"}]."""
    errs = []
    if not isinstance(prov, list) or not prov:
        return ['manifest: an engine needs "provides": [{"format": "nes", "name": "NES", '
                '"extensions": [".nes"], "format_api": 1}]']
    seen = set()
    for i, e in enumerate(prov):
        w = f'manifest: provides[{i}]'
        if not isinstance(e, dict):
            errs.append(f'{w} must be an object')
            continue
        f = e.get('format')
        if not isinstance(f, str) or not FORMAT_RE.match(f):
            errs.append(f'{w}.format must match [a-z0-9-]{{1,32}} (e.g. "nes", "doom-wad")')
        elif f in seen:
            errs.append(f'{w}: format "{f}" listed twice')
        else:
            seen.add(f)
        n = e.get('name')
        if not isinstance(n, str) or not (1 <= len(n) <= 31):
            errs.append(f'{w}.name must be 1..31 characters (shown to players, e.g. "NES")')
        ex = e.get('extensions', [])
        if not isinstance(ex, list) or not all(isinstance(x, str) and EXT_RE.match(x) for x in ex):
            errs.append(f'{w}.extensions must be a list like [".nes"] (lowercase, with the dot)')
        kind = e.get('kind', 'runtime')
        if kind not in FORMAT_KINDS:
            errs.append(f'{w}.kind must be "system" (emulated hardware) or "runtime" (game data for an engine)')
        elif kind == 'system':
            errs += validate_system(w, e.get('system'), f, root)
        elif 'system' in e:
            errs.append(f'{w}.system is only for "kind": "system"')
        api = e.get('format_api', 1)
        if not isinstance(api, int) or isinstance(api, bool) or api < 1:
            errs.append(f'{w}.format_api must be an integer >= 1')
        unknown = set(e) - {'format', 'name', 'extensions', 'format_api', 'kind', 'system'}
        if unknown:
            errs.append(f'{w}: unknown keys {sorted(unknown)}')
    return errs


def validate_license_terms(m):
    """Optional "license_terms": who made the content and on what terms (docs/shader-savers.md).
    A non-commercial licence (an SPDX id with -NC) can never be given a price, whatever a store
    later supports: with "license_terms" the package must say "price": "free-only"; without it
    (packages older than this rule) a "price" other than 0 is refused."""
    errs = []
    lt = m.get('license_terms')
    nc = isinstance(m.get('license'), str) and '-NC' in m['license'].upper()
    if lt is None:
        if nc and 'price' in m and m['price'] not in (0, None):
            errs.append(f'manifest: "license" {m["license"]} is non-commercial: this package cannot carry a price')
        return errs
    if not isinstance(lt, dict):
        return ['manifest: "license_terms" must be an object']
    for k in ('attribution', 'author'):
        if not isinstance(lt.get(k), str) or not lt[k]:
            errs.append(f'manifest: "license_terms.{k}" must be a non-empty string')
    for k in ('non_commercial', 'share_alike'):
        if not isinstance(lt.get(k), bool):
            errs.append(f'manifest: "license_terms.{k}" must be true or false')
    if lt.get('price', 'free-only') not in ('free-only', 'any'):
        errs.append('manifest: "license_terms.price" must be "free-only" or "any"')
    if nc and lt.get('non_commercial') is not True:
        errs.append(f'manifest: "license" {m["license"]} is non-commercial: "license_terms.non_commercial" must be true')
    if (nc or lt.get('non_commercial') is True) and lt.get('price') != 'free-only':
        errs.append('manifest: a non-commercial package must have "license_terms.price": "free-only"')
    if isinstance(m.get('license'), str) and '-SA' in m['license'].upper() and lt.get('share_alike') is not True:
        errs.append(f'manifest: "license" {m["license"]} is share-alike: "license_terms.share_alike" must be true')
    if 'price' in m and (nc or lt.get('price', 'free-only') == 'free-only') and m['price'] not in (0, None):
        errs.append('manifest: this package is free-only and cannot carry a price')
    return errs


def validate_engine_game(m, root=None):
    """Engine-run game: "requires": {"format", "format_api"?}, "content": [...]."""
    errs = []
    req = m.get('requires')
    if not isinstance(req, dict) or not isinstance(req.get('format'), str) \
            or not FORMAT_RE.match(req['format']):
        errs.append('manifest: "requires" must be {"format": "<format id>"} ([a-z0-9-]{1,32})')
    elif set(req) - {'format', 'format_api'}:
        errs.append(f'manifest: "requires": unknown keys {sorted(set(req) - {"format", "format_api"})}')
    elif 'format_api' in req and (not isinstance(req['format_api'], int) or req['format_api'] < 1):
        errs.append('manifest: "requires.format_api" must be an integer >= 1')
    content = m.get('content')
    if not isinstance(content, list) or not content or not all(isinstance(c, str) for c in content):
        errs.append('manifest: an engine-run game needs "content": ["main file", ...] (main file first)')
        return errs
    for c in content:
        if c.startswith('/') or '\\' in c or any(part in ('', '.', '..') for part in c.split('/')):
            errs.append(f'manifest: content path "{c}" must be relative, "/"-separated, without . or ..')
        elif c == 'manifest.json' or c.startswith('media/'):
            errs.append(f'manifest: content path "{c}" cannot be the manifest or art')
        elif root is not None and not os.path.isfile(os.path.join(root, c)):
            errs.append(f'manifest: content file "{c}" not found in the package folder')
    if len(set(c.lower() for c in content)) != len(content):
        errs.append('manifest: "content" lists a file twice')
    return errs


def list_files(root):
    out = []
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames.sort()
        for fn in sorted(filenames):
            full = os.path.join(dirpath, fn)
            rel = os.path.relpath(full, root).replace(os.sep, '/')
            if rel == 'manifest.json' or rel.endswith(SKIP_SUFFIXES):
                continue
            out.append(rel)
    return sorted(out)


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def zstd_compress(src, dst, level=19):
    try:
        import zstandard
        cctx = zstandard.ZstdCompressor(level=level, write_checksum=True, threads=-1)
        with open(src, 'rb') as fi, open(dst, 'wb') as fo:
            cctx.copy_stream(fi, fo)
        return
    except ImportError:
        pass
    exe = shutil.which('zstd')
    if not exe:
        raise PackageError('need zstd: "pip install zstandard" (or install the zstd tool)')
    subprocess.run([exe, '-q', '-f', f'-{level}', '-T0', src, '-o', dst], check=True)


def build_package(root, out_dir=None, quiet=False):
    """Validate + hash + tar.zst. Returns (package_path, manifest)."""
    mpath = os.path.join(root, 'manifest.json')
    if not os.path.isfile(mpath):
        raise PackageError(f'{root}: no manifest.json')
    with open(mpath, encoding='utf-8') as f:
        m = json.load(f)
    errs = validate_manifest(m, root)
    if errs:
        raise PackageError('\n'.join(errs))
    files = []
    for rel in list_files(root):
        p = os.path.join(root, rel)
        files.append({'path': rel, 'size': os.path.getsize(p), 'sha256': sha256_file(p)})
    if m.get('entry') and not any(f['path'] == m['entry'] for f in files):
        raise PackageError(f'entry {m["entry"]} missing')
    m['files'] = files
    with open(mpath, 'w', encoding='utf-8', newline='\n') as f:
        json.dump(m, f, indent=2, ensure_ascii=False)
        f.write('\n')

    out_dir = out_dir or os.path.dirname(os.path.abspath(root))
    os.makedirs(out_dir, exist_ok=True)
    name = f'{m["id"]}-{m["version"]}.tar.zst'
    tar_path = os.path.join(out_dir, name[:-4] + '.tmp')
    with tarfile.open(tar_path, 'w', format=tarfile.USTAR_FORMAT) as tf:
        for rel in ['manifest.json'] + [f['path'] for f in files]:
            p = os.path.join(root, rel)
            ti = tarfile.TarInfo(rel)
            ti.size = os.path.getsize(p)
            ti.mtime = 0
            ti.mode = 0o644
            ti.uid = ti.gid = 0
            ti.uname = ti.gname = ''
            with open(p, 'rb') as fh:
                tf.addfile(ti, fh)
    pkg = os.path.join(out_dir, name)
    zstd_compress(tar_path, pkg)
    os.remove(tar_path)
    if not quiet:
        total = sum(f['size'] for f in files)
        print(f'pinpkg: {pkg}  ({len(files)} files, {total} bytes -> {os.path.getsize(pkg)} bytes)')
    return pkg, m


def main(argv=None):
    ap = argparse.ArgumentParser(description='Build a Pinstant .tar.zst package from a staged game folder.')
    ap.add_argument('folder')
    ap.add_argument('-o', '--out', help='output directory (default: next to the folder)')
    ap.add_argument('--check', action='store_true', help='only validate manifest.json')
    a = ap.parse_args(argv)
    try:
        if a.check:
            with open(os.path.join(a.folder, 'manifest.json'), encoding='utf-8') as f:
                errs = validate_manifest(json.load(f), a.folder)
            for e in errs:
                print(e, file=sys.stderr)
            return 1 if errs else 0
        build_package(a.folder, a.out)
        return 0
    except PackageError as e:
        print(f'pinpkg: error: {e}', file=sys.stderr)
        return 1


if __name__ == '__main__':
    sys.exit(main())
