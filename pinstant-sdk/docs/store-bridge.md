# Store bridges

A **bridge** makes another catalogue look like a Pinstant store. It is a
small Lua script plus a manifest. The **bridge host** (`runtime/libpinbridge`)
runs the script under limits and answers the same requests a real store
answers, so the console's store screens, installer and update checks work
with it unchanged.

Two bridges ship as examples:

| Bridge | Source | Network |
|---|---|---|
| `apps/bridges/folder` | Game files in a folder the user chose | none |
| `apps/bridges/homebrew-hub` | [Homebrew Hub](https://hh.gbdev.io), the gbdev community's homebrew archive | `hh3.gbdev.io` only |

Status: **Phase 1**. A bridge is a package (`"type": "bridge"`) that
installs like anything else. Once installed, the dashboard lists it as a
store at `bridge://<package id>` and runs its script inside the shell
library (`runtime/libpinshell/shell_bridge.c`). All of this is built and
tested on a PC with the console's real store, installer and shell code; it
has **not yet run on a console** (see "Limits" at the end).

## What a bridge can and cannot do

A bridge script can:

- answer four questions: who are you (`info`), what do you have (`list`),
  tell me about one item (`detail`), get me one item (`fetch`);
- make HTTPS GET requests to the hosts its manifest declares;
- read files in folders its manifest declares **and** the user approved;
- keep small values in its own cache.

It cannot do anything else. In particular:

- It cannot choose what gets installed. `fetch` hands content files to the
  host; the **host** writes the package manifest from a fixed template:
  always `"type": "game"`, always `"requires": {"format": ...}` (an engine
  runs it), never `entry`, never `permissions`. A bridged item is data for an
  engine the user already has. It is never a program.
- It cannot reach an undeclared host, a non-public address (loopback,
  private, link-local, carrier NAT, multicast; checked on the DNS answer at
  connect time, and again for every redirect), a port other than 443, or
  plain `http`.
- It cannot read outside an approved folder (`..`, absolute paths and
  backslashes are refused), write anywhere but its cache, or see other
  stores, accounts, tokens or installed games.
- It has no `io`, `os`, `debug`, `package`, `require`, `load` of binary
  code, or coroutines. Memory, run time and pattern steps are capped
  ([lua-runtime.md](lua-runtime.md)).

A store learns only about its own items: requests for a bridged item go to
that bridge and nowhere else.

## Writing one

```
pin bridge new org.example.bridge.mine            # a web bridge
pin bridge new org.example.bridge.mine --kind folder
```

### bridge.json

```json
{
  "id": "org.pinstant.bridge.homebrew-hub",
  "type": "bridge",
  "title": "Homebrew Hub",
  "version": 1,
  "bridge": {
    "api": 1,
    "script": "bridge.lua",
    "delivers": ["data"],
    "formats": ["gb", "gbc", "gba", "nes"],
    "id_prefix": "bridged.hh",
    "hosts": ["hh3.gbdev.io"],
    "folders": [],
    "check_hours": 24,
    "max_item_mb": 64
  }
}
```

| Field | Rule |
|---|---|
| `type` | `"bridge"`. |
| `entry`, `permissions`, `provides`, `requires`, `sdk_api`, `abi` | Refused. A bridge is not a program. |
| `bridge.api` | `1`. |
| `bridge.script` | Default `bridge.lua`. A path inside the package. |
| `bridge.delivers` | What the bridge's items are. Phase 0 implements `"data"` (content for an engine) only. |
| `bridge.formats` | The engine formats its items may use (1 to 32). An item with another format is dropped. |
| `bridge.id_prefix` | Installed items get the id `<id_prefix>.<item id>`. |
| `bridge.hosts` | Up to 16 public host names, lowercase. No addresses, no `localhost`, no `.local` / `.lan` / `.home.arpa` / single-label names, no ports, no paths. |
| `bridge.folders` | Up to 8 names (not paths) of folders the bridge wants. The user points each name at a real folder; until then it cannot be read. |
| `bridge.check_hours` | How often the console may ask the bridge for updates (1 to 720, default 24). |
| `bridge.max_item_mb` | Largest item the bridge may build (default 64, at most 256). |

### bridge.lua

```lua
function info()
  return { name = "My source", description = "...", home = "https://example.org",
           sections = { "All" }, page_size = 20 }
end

function list(q)        -- q.page (from 1), q.query, q.section, q.format: the last three may be nil
  return { items = { item, ... }, pages = 3, total = 57 }
end

function detail(id)     -- one item, or nil
end

function fetch(id, pkg) -- add the item's content; raise an error to fail
  assert(pkg:add_url("content/" .. id .. ".gb", "https://example.org/files/" .. id .. ".gb"))
end
```

An **item** is a table:

| Field | |
|---|---|
| `id` | Required. `a-z`, `0-9`, `-`; `<id_prefix>.<id>` at most 64 characters. `util.slug(text)` makes one. Must be stable: it is how an installed item is found again. |
| `title` | Required. |
| `format` | Required; one of `bridge.formats`. |
| `version` | Integer >= 1 that grows when the content changes (a date as `20261111`, a file time). Default 1. |
| `version_name`, `creator`, `license`, `section`, `description`, `size`, `tags` | Optional, shown as given. `license` is shown when the source states one. |
| `home` | Optional `https://` link. |
| `art` | Optional `{ icon=, card=, hero=, logo=, cover= }` addresses. Only addresses on the bridge's declared hosts are passed on. |

Any other field is ignored. An item that breaks a rule is dropped and the
reason is logged; the rest of the page is kept.

### What the script can call

| Call | Result |
|---|---|
| `http.get(url [, {max = bytes}])` | `{status, body, content_type}`, or `nil, message`. HTTPS, declared hosts, public addresses; at most 2 MiB (lower with `max`); 20 s; up to 3 redirects, each re-checked; 48 requests per call of `list`/`detail`/`fetch`. The script waits; the console does not. |
| `files.list(folder [, subfolder])` | `{ {name, stem, ext, size, mtime, dir}, ... }`, or `nil, message`. At most 5,000 entries. |
| `files.read(folder, path [, max])` | Text, or `nil, message`. At most 1 MiB. |
| `cache.get(key [, max_age_seconds])`, `cache.put(key, text)` | The bridge's own cache: 256 KiB a value, 512 values. |
| `json.decode(text)`, `json.encode(value)` | `nil, message` on bad input. Nesting at most 48 deep; JSON `null` becomes `nil`. |
| `util.slug(text [, max])`, `util.urlencode(text)`, `util.sha256(text)` | |
| `time.now()` | Seconds since 1970. |
| `log(text)`, `print(...)` | To the console's log (`pin bridge test -v` shows it). |
| `pkg:add_url(name, url)` | Download straight into the package (never through script memory). Same rules as `http.get`, but up to `max_item_mb`. |
| `pkg:add_file(name, folder, path)` | Copy a file from an approved folder. |
| `pkg:add_data(name, text)` | At most 1 MiB. |

`name` in the `pkg` calls is `content/<path>` or
`media/<icon|hero|logo|card|cover>.<png|jpg>`. Anything else (`game.elf`,
`manifest.json`, a path with `..`) is refused. At most 64 files.

No zip or gzip helper exists. Neither example needs one: both sources serve
the game file itself. A source that only offers archives needs one first
(not built).

## Checking and testing on a PC

The tools build the bridge host for the PC on first use (Windows, host
clang) and run a bridge in a stand-in card under
`~/.pinstant/bridge-work/<id>`.

```
pin bridge check   <dir>                    # manifest rules, script loads, memory
pin bridge test    <dir> [--fetch] [--item ID] [--query TEXT] [--folder NAME=PATH] [--no-net]
pin bridge request <dir> <path>             # one raw store request, e.g. /api/v1/store
pin bridge serve   <dir> [--port 8377] [--folder NAME=PATH]
```

```
> pin bridge check apps/bridges/homebrew-hub
id: org.pinstant.bridge.homebrew-hub
...
hosts: hh3.gbdev.io
script: ok
script_memory: 40078
check: OK

> pin bridge test apps/bridges/folder --folder games=D:/my-homebrew --fetch
ok   store identity: GET /api/v1/store -> 200
ok   sections: GET /api/v1/categories -> 200
ok   list: GET /api/v1/games?per_page=100&q=&category=&creator= -> 200
       3 item(s) on page 1 of 1, total 3
ok   detail: GET /api/v1/games/bridged.folder.big-one-v2-1e9b94 -> 200
ok   prepare (fetch + package): GET /api/v1/games/bridged.folder.big-one-v2-1e9b94?prepare=1 -> 200
ok   download /files/bridged.folder.big-one-v2-1e9b94-1796847626.tar.zst (303127 bytes) and a ranged read
ok   package: manifest.json, content/big-one-v2-1e9b94.gba
ok   update plan: GET /api/v1/games/bridged.folder.big-one-v2-1e9b94/update?from=0 -> 200
ok   unknown path: GET /api/v1/me/library -> 404
test: OK
```

`test --fetch` builds the package and verifies it the way the installer
does: size, SHA-256, `manifest.json` first, every file's size and hash, and
no `entry` or `permissions` in the manifest.

### Packaging and installing

```
> pin bridge package apps/bridges/folder
dist/org.pinstant.bridge.folder-1.tar.zst  (1,949 bytes)
```

`pin package` and `pin check` do the same when the folder has a
`bridge.json` and no `pin.json`. The package holds `manifest.json` (your
`bridge.json` with `"type": "bridge"` and the file list), the script, a
`LICENSE` if there is one and art under `media/`. Nothing else is allowed
in: no `entry`, no program, no permissions. `pin check`, the store server
and the console's installer each apply that rule.

On the console the package installs the ordinary ways (from a store, or
copied into `pinstant/games/<id>/`). The shell then:

1. adds a store entry `bridge://<package id>`, named after the package's
   title. Its store id is derived from the package id, so it is the same on
   every console;
2. removes the entry, the bridge's cache and its update-check record when
   the package is uninstalled. Games installed through it stay, and stop
   getting updates;
3. keeps the entry out of "Add a store": typing a `bridge://` address is
   refused, and other programs asking libpinsys for one get "bad URL". Only
   the shell registers the scheme.

A bridge that lists `folders` gets `pinstant/bridge-folders/<package
id>/<folder name>/` on the game card, created the first time the bridge is
opened. A file `pinstant/system/bridges/<package id>.json` of the form
`{"folders": {"games": "some/other/folder"}}` points a name elsewhere on
the card. There is no screen for choosing a folder yet.

### What the installer accepts from a bridge

An item installed from a bridge store is checked before anything is kept:

- `"type": "game"`, with `requires.format`: an installed engine runs it;
- its id starts with the bridge's `id_prefix` and a dot;
- only `content/` files and art; no `entry`, `permissions`, `provides`,
  `sdk_api` or `abi`.

Anything else is refused with a message naming the rule. The same check
runs again on every automatic update. A bridge's own update installs
without asking only while its `hosts`, `folders`, `delivers` and
`id_prefix` are unchanged.

### Trying it from a PC (`pin bridge serve`)

`pin bridge serve` puts the bridge behind a plain HTTP server on the PC, so
a console can add it like any other store:

```
> pin bridge serve apps/bridges/homebrew-hub
Serving the bridge "Homebrew Hub" as a store at http://192.168.0.10:8377
On the console: Settings > Stores > Add a store, and enter that address.
The console and this PC must be on the same network. Press Ctrl+C to stop.
```

(The address is this PC's own; `--host` and `--port` override it.)

1. PC and console on the same network; allow the port through the PC's
   firewall for private networks.
2. On the console: **Settings › Stores › Add a store**, enter the address
   exactly as printed, including `http://` and the port. Today's console
   accepts plain `http` store addresses.
3. Open the store from the store switcher. Browse, open an item, install.

In this mode the PC does the fetching and the packaging; the console talks
to it as it would to any store. It shows how a bridge looks and installs on
a real console. It is a developer tool: plain HTTP, one request at a time,
no sign-in. Stop it with Ctrl+C; remove the store in Settings when done.

## How it works

```
console store code ──HTTP-shaped requests──▶ bridge host ──▶ bridge.lua
   (unchanged)          /api/v1/...            (C)            info/list/detail/fetch
```

The host's interface (`pin_bridge.h`) mirrors the HTTP client's
(`http.h`): a request with a method, a path and an optional byte range;
callbacks for headers, data and completion; a poll function called once per
frame. The shell registers the `bridge` scheme with the HTTP client
(`http_set_scheme`), so `bridge://<package id>/...` addresses reach the host
from inside `http_request()` and nothing above that changes. A script's own
`http.get` is an ordinary request started while the client is polling; a
test covers that path through the real shell.

In the shell (`shell_bridge.c`):

| | |
|---|---|
| Open bridges | at most 4 script states; the least recently used is closed for a fifth |
| Idle close | 60 s without a request |
| Script memory | 8 MiB per bridge |
| Time per frame | about 1 ms of script and packaging work, for one bridge per frame in turn |
| Game launch | every bridge is closed first, so a game gets the memory |
| Offline | a bridge with no `hosts` works without a network; one with hosts shows as offline |
| Errors | script error: 502 with the message; too slow: 504. The store screens show the text, and the bridge is marked as failing until a request succeeds |
| Update checks | every `check_hours` (24 by default) per bridge, doubling after each failed round up to 8 times the interval; the time of the last check is kept on the card |
| Cache | built packages, capped by size, least recently used first; removed with the bridge |

Installing from a bridge asks for `GET /api/v1/games/<id>?prepare=1`. While
the bridge fetches and packs, the download reports a total of 0 bytes and
the dashboard shows "Getting it ready".

**Categories.** The row of categories on the Store screen is that of the
store being browsed. Inside a bridge it is the bridge's `info().sections`
and nothing else; a bridge with no sections has no row. With every store
shown it is all of them together.

**Automatic updates.** A bridged game is updated by the console's idle
updater like any store game, at the bridge's own pace (`check_hours`). The
updater asks the bridge for `GET /api/v1/games/<id>?prepare=newer&from=N`:
the bridge builds a package only when its source is past version `N`, and
the answer then lists both versions, the new one with its size and hash.
The rules are those for a store game: the installed files must be the
ones the bridge says that version had, the package must match the size and
hash announced, and the new version must still be engine-run data with the
bridge's id prefix, for the same format and asking for nothing more. A
game whose format changed is not replaced by itself; updating it by hand
still works.

**Privacy.** A store, bridged or not, is only told about games that came
from it: the game list sent with a console's hello, and the look-ups for an
installed game, go to that game's origin store and no other. A sideloaded
game is not mentioned to any store. Tests watch the requests of two stores
to prove it.

| Request | Answer |
|---|---|
| `GET /api/v1/store` | Store identity. `store_id` is a UUID-shaped value derived from the bridge's package id. |
| `GET /api/v1/categories` | `info().sections`. |
| `GET /api/v1/games?q=&category=&page=&per_page=` | `list()`, joined over script pages when the client asks for more than the bridge's page size (at most 10 script pages, 200 items). `type=engine`, `creator=` and formats the bridge does not have give an empty list. |
| `GET /api/v1/games/<id>` | `detail()`. |
| `GET /api/v1/games/<id>?prepare=1` | `detail()`, then `fetch()`, then the package; the answer carries `full: {version, url, size, sha256}`. |
| `GET /api/v1/games/<id>?prepare=newer&from=N` | `detail()`; a package is built only when the version is newer than `N`. `versions` then lists `N` and, once built, the newer one with `size` and `sha256` (what the automatic updater reads). |
| `GET /api/v1/games/<id>/update?from=N` | `detail()`; a package is built only when the version is newer than `N`. The plan has one channel, `stable`, and no deltas. |
| `GET /api/v1/games/<id>/versions/<v>/manifest` | The manifest of a package the bridge built, plus `origin`. If the cache no longer has it, the installed copy's own manifest, when that copy is version `v`. |
| `GET /files/<id>-<v>.tar.zst` | The built package. `Range` supported (206 / 416). |
| anything else | 404 in the store's error shape. Not GET/HEAD: 405. |

The script's state is created on the first request and dropped after 60 s
without one. A script error is a 502 with the message; a script that runs
too long is a 504.

### The package

`.tar.zst`, the installer's format: a ustar archive in a zstd frame of
stored (uncompressed) blocks, `manifest.json` first, the other files sorted
by path. ROM-sized content gains little from compression and the console
does not spend time on it.

The manifest is written by the host from the item the script described and
the files it added:

```json
{
  "id": "bridged.hh.pocket-dragster", "type": "game", "title": "Pocket Dragster",
  "version": 20261111, "version_name": "1.1",
  "creator": { "id": "jaensche", "name": "Jaensche" },
  "category": "Game Boy", "description": "...", "license": "GPL-3.0-only",
  "requires": { "format": "gb" },
  "content": ["content/pocket-dragster.gb"],
  "tags": ["racing", "arcade"],
  "links": [ { "type": "homepage", "url": "https://hh.gbdev.io/game/pocket-dragster" } ],
  "bridge": { "id": "org.pinstant.bridge.homebrew-hub", "store_id": "522a3b0f-...", "source_id": "pocket-dragster" },
  "files": [ { "path": "content/pocket-dragster.gb", "size": 32768, "sha256": "..." } ]
}
```

Built packages are kept in the bridge's cache (`pkg/`), with a small record
of size and hash, so a retried or resumed download does not fetch again.

## Tests

```
python tests/host/run_bridge_tests.py          # guards, contract, real installer
python tests/host/run_bridge_tests.py --live   # + Homebrew Hub over the network
python tests/fuzz/run_fuzz.py --seconds 60     # json, manifest, template, url, lua
```

- `tests/host/test_bridge.c`: address ranges, the guarded transport (also
  through the real HTTP engine with a resolver that answers with inward
  addresses), outbound address rules, path rules, manifest validation, the
  manifest template with hostile text in every field.
- The probe bridge (`tests/host/bridge/probe`, tests only) tries each
  forbidden thing from inside a script against a local server: undeclared
  host, redirects out, oversized answers, path traversal, unapproved
  folders, endless loop, memory bomb, forbidden globals, forbidden package
  files.
- `tests/host/bridge/client_requests.json` is the list of requests the
  console's store code makes, with the source line each comes from; they are
  replayed against the folder bridge.
- The real installer: the unchanged libpinsys client (`test_pinsys.c`) adds
  the bridge over `pin bridge serve`, installs an item, and the test checks
  the installed files byte for byte and the origin record.

`tests/host/run_shell_bridge_tests.py` drives the console's real shell,
store and installer code (libpinshell, libpinsys, libpinbridge) on a PC, in
sections: install a bridge package and see its store entry; browse 253
items across pages; the folder bridge with the network off; prepare,
install and origin record; update; a script's own download; the installer's
refusals; privacy on the wire against two stores; uninstall clean-up; a
broken script; the scheme being shell-only; update cadence and back-off;
idle close; the category row per store; and a complete automatic update of
a bridged game (the source file changes, the idle updater checks, the
bridge builds, the package is downloaded, verified, staged and committed
with nothing asking for it), again after the bridge's cache was cleared,
and not again inside the bridge's waiting time.

## Limits

- **Not yet run on a console.** Everything above is proven on a PC.
- Time per frame. A bridge runs on the shell's own thread: the OS's worker
  threads may not make file or network calls, and its loading jobs belong
  to a game's start, so there is nowhere else to put a bridge's file work
  yet. Instead every piece is small: a script runs in slices, a file is
  read, hashed and written 16 KiB at a time, and each call that opens,
  creates, closes, renames or removes a file gets a poll to itself. The
  cache's index is read one entry a poll and then kept in memory. On the
  test PC, building an 8 MiB package took at most 6.5 to 9.3 ms in one poll
  before this and 3.1 ms after (the poll's own 3 ms budget in the PC tool;
  the shell's is 1 ms), with no single step over 1.8 ms. What is left in
  one piece: one file call (on a card, a create or rename can take tens of
  milliseconds by itself), and the start of an outbound request (name
  lookup and connection set-up, 6 to 66 ms on the PC, where the lookup
  blocks; on the console it does not). **The Pi is unmeasured.** The shell
  logs `bridge: closed <id> (longest poll N us in "<step>"; longest build
  step N us in "<step>")`, which names what to look at.
- A bridge package copied onto the card by hand is listed like one from the
  store. The consent screen and switches for bridges that did not come from
  the default store are not built yet.
- `delivers` other than `"data"` is refused.
- Bridged games are checked for updates only while the console is online,
  also for a bridge that needs no network (updating by hand works offline).
- Finding an engine for a format still asks the default store. The request
  carries the format name, never an item id.
- No folder picker (see above).
- Installed bridged items carry art only if the script adds `media/` files
  of the sizes the dashboard expects; the examples add none.
- The folder bridge uses a file's modification time as its version. The PC
  host provides it; whether the console's directory listing fills it has not
  been checked on hardware.
- The PC tools are Windows + host clang only, like the SDK's other host
  tests. The native Rust `pin` does not have `bridge` yet: it needs the same
  five subcommands, which means building or shipping `pinbridge-host` and
  porting about 500 lines of Python (work folder, request runner, package
  verifier, HTTP server).
