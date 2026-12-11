# Pinstant marketplace API (v1)

The marketplace is the store the console downloads games from. It also hosts
accounts, libraries, ratings and cloud saves, and it is where you publish your
own games. This page covers every endpoint, with `curl` examples.

- Base URL of the default store: `https://pinstant.ezmuze.co.uk` (the
  examples below use this public HTTPS origin). The former default NAS endpoint
  is retired. Anyone can run another store with the same API
  (`Pi400ConsoleProject/server/SELF_HOSTING.md`), and a console can use several
  (PLATFORM_PLAN.md §7a). Nothing in this API assumes it's the only store.
- Web UI on the same address: browse the store, sign up, link a console,
  create API tokens, manage your games.
- Interactive schema: `/api/docs`.
- Server source: `Pi400ConsoleProject/server/` (MIT). The authoritative
  contract is `Pi400ConsoleProject/PLATFORM_PLAN.md` §4, §5 (packages and
  deltas), §7 (API) and §8 (save sync).

The quickest way to publish is the `pinpub` command-line tool
(`tools/pinpub/pinpub.py`; see [Publishing with pinpub](#publishing-with-pinpub)).
The raw HTTP API is below.

## Conventions

- Requests and responses are JSON unless stated otherwise.
- **Errors** always look like this:

  ```json
  {"error": "version 2 is not greater than the latest published version 3; bump manifest.version",
   "code": "version_not_increasing", "latest": 3}
  ```

  `error` is a sentence meant for a person or an agent, saying what to change.
  `code` is stable and meant for programs. Some errors add fields (`latest`,
  `current`, `field`).
- Every response has a `Date` header. The console has no clock and uses it.
- URLs in responses that start with `/` (`icon_url`, `full.url`, delta URLs,
  screenshots) are relative to the **store's base URL** (the `url` in
  `GET /api/v1/store`; stores are served at the root of their host). Resolve
  them against the store you asked, never a fixed host. `video_url` and
  `terms_url` may be absolute external URLs.
- **Auth:** `Authorization: Bearer <token>`. Tokens look like `pst_...`. You
  get one from the console sign-in (device flow) or, for tools, from the web
  UI: **Account -> Create an API token**. Tokens are stored hashed on the
  server and can be revoked on the Account page.

| HTTP | Typical `code`s | Meaning |
|------|-----------------|---------|
| 400 | `bad_param`, `invalid_body`, `bad_header`, device-flow codes | malformed request |
| 401 | `auth_required`, `invalid_token` | no token / token revoked |
| 403 | `not_owner`, `not_owned`, `forbidden`, `creator_taken` | not allowed |
| 404 | `not_found`, `deleted` | no such thing (or hidden / pending approval) |
| 409 | `version_not_increasing`, `username_taken` | conflicts with what exists |
| 412 | `conflict` | save revision conflict |
| 413 | `too_large`, `quota` | over a size limit |
| 415 | `bad_media` | wrong media type |
| 422 | `bad_art_size`, `art_not_opaque`, `logo_not_transparent`, `video_too_long`, `video_too_large`, `too_many_screenshots` | art does not follow §4a |
| 422 | `invalid_package`, `invalid_entry`, `unsupported_sdk_api`, `source_link_required`, `id_mismatch`, `creator_mismatch`, `invalid_field`, `bad_path`, ... | validation failed; read `error` |
| 428 | `precondition_required` | a save write without If-Match / If-None-Match |

## Store (public, no auth)

### `GET /api/v1/store`

The store's identity. A console fetches it when the user adds a store, and
shows the name, operator and icon before adding it.

```json
{"store_id":"887cfe62-9518-4f05-8fc5-dc844b2ead5e","name":"pinstant store",
 "description":"The default pinstant store, on the home network.",
 "url":"https://pinstant.ezmuze.co.uk","api_version":1,
 "icon":"/static/ds/pinstant-icon.png","icon_variants":null,
 "operator":null,"terms_url":null,
 "features":["accounts","device_flow","library","ratings","saves","publishing",
             "deltas","engines","systems","tags","abi_check"],
 "abi_majors":[1],"signing_key":null}
```

- `store_id` is a UUID generated on the store's first start and never
  changed. The console identifies an installed game by **(store_id, game
  id)**.
- `icon_variants` is `{"512","256","128"}` once the admin has uploaded an icon.
- `app_categories` is the fixed list of app categories, in display order:
  `["Media","Internet","Tools","Utilities","Streaming","Screen savers"]`.
- `signing_key` is reserved for ed25519 package signing (planned):
  `{"alg":"ed25519","public_key":"<base64>"}`.
- Admins edit name, description, operator and terms under Admin › Store
  settings, or with `POST /api/v1/admin/store` and
  `POST /api/v1/admin/store/icon` (see [Admin](#admin)).

**Origin.** Game summaries and details, `update?from=` plans and
`/versions/{v}/manifest` carry `"origin": {"store_id", "url"}`. The console
writes it into the installed game's record. Updates, deltas and cloud saves
for that game then come only from that store. In `/versions/{v}/manifest`,
`origin` is added by the store and is not part of the package's
`manifest.json`.

### `GET /api/v1/system/updates?os=<id>:<v>&shell=<id>:<v>&channel=stable`

The boot-time check (PLATFORM_PLAN.md §3a). Only the **system store**
answers it (`"system_store": true` and `"system_updates"` in `features` of
`GET /api/v1/store`); other stores return 404 `not_system_store`. Send the
console's ABI as `X-Pinstant-ABI: 1.2` (or `&abi=1.2`).

- `os=org.pinstant.os:3`: the installed OS id and version. `os=3` (no id)
  works when the store has a single OS package, or one called
  `org.pinstant.os`. Leave `os` out and the store still reports its OS.
- `shell=<id>:<v>`: the active dashboard and its version.
- `channel`: `stable` (default) or `dev`. `dev` also gets stable releases.

```json
{"store_id":"887cfe62-...","channel":"stable","console_abi":{"major":1,"minor":0},
 "os":{"id":"org.pinstant.os","current":1,"update":true,"current_withdrawn":false,
       "latest":{"version":2,"version_name":"os.2","abi":{"major":1,"minor":2},"sdk_version":null,
                 "channel":"stable","published":"2026-12-05T...",
                 "full":{"version":2,"url":"/files/packages/org.pinstant.os/org.pinstant.os-2.tar.zst",
                         "size":123456,"sha256":"..."}},
       "deltas":[{"from":1,"to":2,"url":"/files/deltas/...","size":2345,"sha256":"..."}],
       "newer_needs_os_update":null},
 "shell":{"id":"org.pinstant.dash","current":1,"update":false,"latest":{"version":1,...},
          "newer_needs_os_update":{"version":2,"version_name":"...","abi":{"major":1,"minor":2}}}}
```

- `latest` is the newest released (approved, not withdrawn) version in the
  channel. For a shell it must also be compatible with the console's ABI
  (same major, minor <= the console's). `newer_needs_os_update` names a newer
  dashboard that needs a newer kernel ABI: install the OS update first, then
  check again.
- `update: true`: install `latest`. Use `deltas` (a chain from `current`,
  applied in order as in §5.1) when it isn't empty, else `full`.
- `current_withdrawn: true` with `rollback: true`: an admin pulled the
  installed version. `latest` is then the newest good version, which may be
  older. Install it (dashboards: switch to an installed older version if you
  still have it).
- A component that isn't on the store has `error`. `os` is `null` when the
  store has no OS package yet.

### `GET /api/v1/downloads/core?channel=stable` (core USB key image)

The system store hosts the core image: `core-<os version>.zip`, unzipped onto a
FAT32 key labelled `PINSTANTSYS` (firmware, `config.txt`, `os/current/`, an
empty `system/`, and a root `core.json`). The console installs the dashboard
on first boot. Built by `mkbootdrive core-zip`.

```sh
curl -s 'https://pinstant.ezmuze.co.uk/api/v1/downloads/core?channel=stable'
# {"kind":"core","version":3,"version_name":"2026.12.05","channel":"stable","file":"core-3.zip",
#  "url":"/files/downloads/core/core-3.zip","size":7340032,"sha256":"...","published":"...",
#  "withdrawn":false,"os":{"id":"org.pinstant.os","version":3,"version_name":"2026.12.05"},
#  "abi":{"major":1,"minor":0}}
```

`channel=dev` also sees stable images. 404 `not_found` when there is none, and
404 `not_system_store` on other stores. `GET /api/v1/downloads` returns
`{"core": {"stable": entry|null, "dev": entry|null}}`. For people and docs,
`/downloads/core.zip` (and `?channel=dev`) redirects to the newest file, and the
web page `/usb-key` ("Make a pinstant USB key") shows the download and the steps.

### `GET /api/v1/time`

```sh
curl -s https://pinstant.ezmuze.co.uk/api/v1/time
# {"time":"2026-12-05T11:53:03Z","unix":1796471583,"unix_ms":1796471583368}
```

### `GET /api/v1/games?q=&category=&creator=&format=&type=&tag=&emulated=&system=&abi=&page=&per_page=`

Search (title, description, creator, id), filter, paginate (`per_page`
default 50, max 100). `format=nes` returns engine-run games that require the
format **and** engines that provide it (merged format ids are followed).
`type=` filters by a comma list of `game`, `shell`, `engine` (e.g.
`type=game` for games only; with no `type` every type is listed, so a store
UI that must not show engines as games passes `type=game,shell`). `os` packages (type `os`) are never shown as games.
`tag=homebrew` matches manifest tags; `tag=emulated` / `tag=native` match the
derived tags. `emulated=true|false` keeps games of a `system`-kind format (or
everything else). `system=a2600` returns the games of that system (aliases
followed). Filters combine.

**Console ABI:** a console sends `X-Pinstant-ABI: <major>.<minor>` (or
`?abi=1.2`) on store requests. Every game in the answer then has
`compatible` (same major, minor <= the console's) and
`needs_console_update` (the game needs a newer ABI than the console has). The
same header on `GET /games/{id}` and `/games/{id}/update` adds these fields
too. With a device token, the server remembers the last ABI each console
reported, so the web store can show "Needs console update" to that user.

```sh
curl -s 'https://pinstant.ezmuze.co.uk/api/v1/games?category=Shooter'
```
```json
{"games":[{"id":"com.idsoftware.quake","title":"Quake","latest_version":3,
  "version_name":"placeholder.3","category":"Shooter",
  "age_rating":{"system":"PEGI","value":16},
  "creator":{"id":"id-software","name":"id Software"},
  "icon_url":"/files/media/com.idsoftware.quake/icon-v1.png",
  "rating_avg":4.5,"rating_count":2,"size":6710776,"type":"game"}],
 "page":1,"per_page":50,"total":1,"pages":1}
```

`size` is the full package download size in bytes. `type` is `game`,
`shell` (an alternative dashboard) or `engine` (PLATFORM_PLAN.md §6d).
`requires` is `{"format","name"}` for engine-run games, else `null`; engines
also carry `provides` (`[{format,name,kind,extensions,format_api}]`,
canonical ids). `requires` has `kind` (`system`|`runtime`) too.

Tags (PLATFORM_PLAN.md §6e): `tags` (from the manifest), `derived_tags`
(`["emulated"]` for games of a system-kind format, `["native"]` for native
games, else `[]`), and `system` (`{id,name,icon_url}` for emulated games,
else `null`). `abi` is `{major,minor}` from the manifest (`minor` 0 and
`major` = `sdk_api` for packages without `abi`); `sdk_version` is the SDK
the game was built with.

Summaries also carry art for lists: `icon_url` (256x256), `card_url`
(640x360), `cover_url` (300x450 or null), `hero_url` (960x310 or null),
`logo_url` (half-size logo or null). Games published before the art rules
may only have a legacy `icon_url`/`card_url`.

### `GET /api/v1/games/{id}`

Everything in the summary plus `media` (below) and: `description`, `links` (`[{type,url,label?}]`;
`type: "source"` is the source code), `screenshots` (`[{url,caption}]`),
`video_url`, `banner_url`, `license` (SPDX), `license_note`, `permissions`,
`sdk_api`, `sdk_version`, `installed_size`, `full` (`{version,url,size,sha256}`),
`versions` (`[{version,version_name,size,sha256,sdk_api,sdk_version,license,type,permissions,status,published}]`).

#### `media`: the art set (PLATFORM_PLAN.md §4a)

```json
"media": {
  "icon":  {"512": "/files/media/<id>/icon-<h>-512.png", "256": "...", "128": "..."},
  "hero":  {"1920": "...png", "960": "...jpg"},
  "card":  {"1280": "...png", "640": "...jpg"},
  "cover": {"600": "...png", "300": "...jpg"},
  "logo":  {"full": "...png", "half": "...png"},
  "screenshots": [{"url": "...", "thumb_url": "... (640x360)", "caption": "Level 1"}],
  "video": {"url": "/files/media/<id>/video-....mp4", "mime": "video/mp4", "duration": 42.0, "width": 1920, "height": 1080}
}
```

Each art kind is `null` when missing (the UI falls back: cover -> card, hero
-> blurred card). Keys are pixel widths, except `logo` (variable size:
`full`, `half`). File names change when the art changes, so URLs can be cached
forever. Videos are served with Range support so players can seek.
`screenshots`, `video_url` and `banner_url` (= card 1280) are kept at the top
level for older clients.

### `GET /api/v1/games/{id}/update?from=V&channel=stable`

The update plan for a console that has version `V` installed.

```sh
curl -s 'https://pinstant.ezmuze.co.uk/api/v1/games/com.idsoftware.quake/update?from=1'
```
```json
{"id":"com.idsoftware.quake","from":1,"latest":3,
 "full":{"version":3,"url":"/files/packages/com.idsoftware.quake/com.idsoftware.quake-3.tar.zst","size":6710776,"sha256":"f5f0..."},
 "deltas":[{"from":1,"to":2,"url":"/files/deltas/com.idsoftware.quake/com.idsoftware.quake-1-2.delta.tar.zst","size":1483,"sha256":"dc8d..."},
           {"from":2,"to":3,"url":"/files/deltas/com.idsoftware.quake/com.idsoftware.quake-2-3.delta.tar.zst","size":1544,"sha256":"3c17..."}],
 "deltas_size":3027}
```

`deltas` is empty when `V` is unknown, already the latest, or a link in the
chain is missing. Rule: if `deltas` is non-empty and `deltas_size < full.size`,
apply the deltas in order; otherwise download `full`. The delta format and the
exact apply algorithm are in PLATFORM_PLAN.md §5.1.

### `GET /api/v1/games/{id}/versions/{v}/manifest`

The `manifest.json` of a published version, byte for byte.

### `GET /api/v1/formats`, `GET /api/v1/formats/{id}`

The format registry (PLATFORM_PLAN.md §6d). A format is registered by the
first public engine version that provides it (that engine's `name` and
`extensions` are kept; later engines don't rename it); admins curate it.
Hidden and merged-away formats are not listed; `GET /formats/{alias}` answers
with the canonical format.

```json
{"formats":[{"id":"nes","name":"NES","extensions":[".nes"],"format_api":1,
  "aliases":["famicom"],"hidden":false,"registered_by":"org.example.nesemu",
  "games":12,
  "engines":[{"id":"org.example.nesemu","title":"NES Engine","latest_version":3,
              "creator":{"id":"example","name":"Example"},"icon_url":"/files/..."}]}]}
```

`games` counts public engine-run games requiring the format; `engines` are
the public engines providing it. A console can use this to offer "Needs an
engine for NES" with an install button.

Formats also have `kind` (`system`|`runtime`), and system-kind formats a
`system` object (below).

### `GET /api/v1/systems`, `GET /api/v1/systems/{id}`, `GET /api/v1/tags`

The systems library (PLATFORM_PLAN.md §6e): formats of kind `system`.

```json
{"systems":[{"id":"a2600","name":"Atari 2600","kind":"system","extensions":[".a26"],
  "games":2,"engines":[...],
  "system":{"name":"Atari 2600","maker":"Atari","year":1977,"generation":2,
            "description":"...",
            "media":{"icon":{"512":"/files/systems/a2600/...","256":"...","128":"..."},
                     "hero":{"1920":"...","960":"..."},"logo":{"full":"...","half":"..."},
                     "card":{"1280":"...","640":"..."}}}}]}
```

Art kinds that aren't set are `null`. `GET /systems/{id}` adds `games_list`
(game summaries). `GET /tags` -> `{"tags":[{"tag","count"}]}` (manifest tags
of public games, most used first).

The kind, system metadata and art come from the **first engine package**
that provides the format. Later packages only fill fields and art kinds that
are still empty, and never text an admin has edited.

### `GET /api/v1/creators`, `GET /api/v1/creators/{id}`, `GET /api/v1/categories`

```sh
curl -s https://pinstant.ezmuze.co.uk/api/v1/creators/id-software
# {"id":"id-software","name":"id Software","bio":"...","url":"...","links":[],"games":[ ...summaries... ]}
curl -s https://pinstant.ezmuze.co.uk/api/v1/categories
# {"categories":[{"name":"Puzzle","count":1},{"name":"Shooter","count":1}]}
curl -s "https://pinstant.ezmuze.co.uk/api/v1/categories?type=app"
# every app category in order, empty ones too:
# {"categories":[{"name":"Media","count":0},...,{"name":"Screen savers","count":3}]}
curl -s "https://pinstant.ezmuze.co.uk/api/v1/games?type=app&category=Screen%20savers"
```

`?type=` (`game`, `app`, `shell`, `engine`, comma-separated) counts only those types.
Catalog art (`card_url`, `hero_url`, `icon_url`, screenshots, under `/files/`) needs no token and is
served with `Cache-Control: public, max-age=3600` and an `ETag`, so a screen saver can show it.

### `GET|HEAD /files/...`

Packages, deltas and media. Supports one `Range` per request (`bytes=a-b`,
`bytes=a-`, `bytes=-n`) -> `206` with `Content-Range`; out of range -> `416`.
`If-Range` (the `ETag` or a date) is honoured, so a resumed download restarts
from zero if the file changed. Always check the `sha256` from the API after
downloading.

```sh
U=https://pinstant.ezmuze.co.uk/files/packages/com.idsoftware.quake/com.idsoftware.quake-3.tar.zst
curl -s -r 0-2999999 -o q.tar.zst $U      # first 3 MB (206)
curl -s -C - -o q.tar.zst $U              # resume: Range: bytes=3000000- (206)
sha256sum q.tar.zst
```

## Console sign-in: device flow

No passwords on the console. It asks for a code, shows it, and polls while
the user approves it on a phone or PC (RFC 8628 shapes).

```sh
curl -s -X POST https://pinstant.ezmuze.co.uk/api/v1/auth/device \
     -H 'Content-Type: application/json' -d '{"client_name":"Living-room Pi 400"}'
```
```json
{"device_code":"dev_...","user_code":"TQ69-74YW",
 "verification_url":"https://pinstant.ezmuze.co.uk/link",
 "verification_url_complete":"https://pinstant.ezmuze.co.uk/link?code=TQ69-74YW",
 "interval":5,"expires_in":600}
```

Show `user_code` and `verification_url` (or a QR code of
`verification_url_complete`). Then poll every `interval` seconds:

```sh
curl -s -X POST https://pinstant.ezmuze.co.uk/api/v1/auth/token \
     -H 'Content-Type: application/json' -d '{"device_code":"dev_..."}'
```

| Response | Meaning |
|---|---|
| 400 `{"error":"authorization_pending"}` | keep polling |
| 400 `{"error":"slow_down","interval":10}` | poll more slowly |
| 400 `{"error":"expired_token"}` | start again |
| 400 `{"error":"access_denied"}` | the user pressed Deny |
| 400 `{"error":"invalid_grant"}` | unknown or already used device_code |
| 200 `{"access_token":"pst_...","token_type":"bearer","user":{"id","username","display","role"}}` | signed in |

The user approves at `/link` (signed in on the web UI). The console's token
shows up on their Account page, where they can sign it out.

`POST /api/v1/auth/logout` (with the token) revokes it.

## Account, library, ratings (auth)

```sh
T='Authorization: Bearer pst_...'
curl -s -H "$T" https://pinstant.ezmuze.co.uk/api/v1/me
# {"id":2,"username":"player","display":"Player","role":"user","creators":[]}
curl -s -H "$T" -X POST https://pinstant.ezmuze.co.uk/api/v1/me/library/com.idsoftware.quake
# {"ok":true,"id":"com.idsoftware.quake","acquired":"2026-12-05T11:55:36Z","price":0}
curl -s -H "$T" https://pinstant.ezmuze.co.uk/api/v1/me/library
# {"games":[{...summary..., "acquired":"...", "my_rating":5}]}
curl -s -H "$T" -X PUT https://pinstant.ezmuze.co.uk/api/v1/games/com.idsoftware.quake/rating \
     -H 'Content-Type: application/json' -d '{"stars":5}'
# {"ok":true,"stars":5,"rating_avg":5.0,"rating_count":1}
```

All games are free: "getting" one adds it to the library at price 0. Only
games in your library can be rated (`403 not_owned` otherwise); rating again
replaces your rating.

## Cloud saves (auth)

Per user, per game, per file. Each write makes a new integer revision `rev`.
Writes are conditional so two devices never overwrite each other blindly.
The console's sync rules are in PLATFORM_PLAN.md §8.

| Request | Notes |
|---|---|
| `GET /api/v1/me/saves` | games you have saves for |
| `GET /api/v1/me/saves/{id}` | `[{path,rev,sha256,size,modified,deleted}]`, one per file (current revision; `deleted:true` = tombstone) |
| `GET /api/v1/me/saves/{id}/{path}` | the bytes; headers `ETag: "<rev>"`, `X-Rev`, `X-Modified`, `X-Sha256`. Deleted -> 404 `{"code":"deleted","rev":N}` |
| `GET .../{path}?rev=N` | an older revision |
| `GET .../{path}?revs=1` | revision list, newest first |
| `PUT .../{path}` | body = file bytes. `If-Match: <rev>` to replace, `If-None-Match: *` to create (also after a delete). `X-Modified: <iso8601>` = when the save was made. -> `{rev,sha256,size,modified}` |
| `DELETE .../{path}` | `If-Match: <rev>`; writes a tombstone revision -> `{rev,deleted:true}` |
| `POST .../{path}?restore=N` | make revision N current again (as a new revision) |

- A wrong or stale revision -> `412` with the server's current state, so the
  client can decide without another request:
  `{"error":"revision conflict...","code":"conflict","current":{"path","rev","sha256","size","modified","deleted","uploaded"}}`
- No `If-Match`/`If-None-Match` -> `428`.
- Limits: 32 MiB per file, 256 MiB and 1000 files per game. The last 10
  revisions of each file are kept (deletions count).
- Paths: relative, `/`-separated, no `..`, FAT-safe characters, <= 240 bytes;
  `.sync.json` is reserved. URL-encode each component (`slot%201/data.bin`).

```sh
U=https://pinstant.ezmuze.co.uk/api/v1/me/saves/com.idsoftware.quake
curl -s -X PUT "$U/s0.sav" -H "$T" -H 'If-None-Match: *' -H 'X-Modified: 2026-12-05T12:00:00Z' --data-binary @s0.sav
# {"rev":1,"sha256":"3c77...","size":8,"modified":"2026-12-05T12:00:00Z"}
curl -s -X PUT "$U/s0.sav" -H "$T" -H 'If-Match: 1' -H 'X-Modified: 2026-12-05T12:05:00Z' --data-binary @s0.sav
# {"rev":2,...}
curl -s -X PUT "$U/s0.sav" -H "$T" -H 'If-Match: 1' --data-binary @s0.sav
# 412 {"error":"revision conflict: the server copy changed; sync first","code":"conflict","current":{"rev":2,...}}
curl -s "$U/s0.sav" -H "$T" -o s0.sav -D -      # ETag: "2"
curl -s -X DELETE "$U/s0.sav" -H "$T" -H 'If-Match: 2'
# {"rev":3,"deleted":true}
```

## Publishing

Anyone with an account can publish. The steps:

1. **Sign up** on the web UI and create an **API token** (Account page).
2. **Register a creator** (the name your games appear under). The creator id
   is permanent: `[a-z0-9-]`, up to 64 characters. Whoever registers an id
   owns it; only owners (and admins) can publish games under it.
3. **Build a package** with `pinpkg` (`<id>-<version>.tar.zst`, see
   `docs/packaging.md`).
4. **Upload it.** The first version of a new game id creates the game from
   the manifest. Later versions must have a higher `version`.
5. Optionally upload **media** (screenshots, banner, icon, demo video) and
   edit the store text.

### Endpoints

| Request | Body | Result |
|---|---|---|
| `POST /api/v1/publish/creators` | `{"id","name","bio"?,"url"?,"links"?:[{"type","url"}]}` | creator; registers a free id or edits one you own (`403 creator_taken` otherwise) |
| `GET /api/v1/publish/creators` | | creators you own |
| `POST /api/v1/publish/games` | `{"id","title","creator":{"id","name"?},"category","age_rating":{"system","value"},"description","links","license","license_note","video_url"}` | game detail; creates the game, or edits it (only fields you send change) |
| `GET /api/v1/publish/games` | | your games (incl. hidden / unpublished) |
| `GET /api/v1/publish/games/{id}` | | detail incl. pending versions and all deltas |
| `POST /api/v1/publish/games/{id}/media?kind=icon\|hero\|logo\|card\|cover\|screenshot\|video&caption=` | raw file body (or multipart field `file` + form `kind`) | `{"kind","url","urls"?,"thumb_url"?,"warnings"}`; see [Art](#art) |
| `DELETE /api/v1/publish/games/{id}/screenshots` | | removes all screenshots |
| `POST /api/v1/publish/games/{id}/versions` | the `.tar.zst` as the raw body (or multipart field `package`) | 201, see below |

```sh
T='Authorization: Bearer pst_...'
B=https://pinstant.ezmuze.co.uk
curl -s -H "$T" -X POST $B/api/v1/publish/creators -H 'Content-Type: application/json' \
     -d '{"id":"my-studio","name":"My Studio"}'
curl -s -H "$T" -X POST $B/api/v1/publish/games/com.example.mygame/versions \
     -H 'Content-Type: application/octet-stream' --data-binary @com.example.mygame-1.tar.zst
curl -s -H "$T" -X POST "$B/api/v1/publish/games/com.example.mygame/media?kind=screenshot&caption=Level%201" \
     -H 'Content-Type: image/png' --data-binary @shot1.png
```

Version upload result:

```json
{"id":"com.example.mygame","version":2,"version_name":"1.0.1","status":"published",
 "type":"game","permissions":[],
 "full":{"url":"/files/packages/com.example.mygame/com.example.mygame-2.tar.zst","size":123456,"sha256":"..."},
 "delta":{"from":1,"to":2,"url":"/files/deltas/...-1-2.delta.tar.zst","size":2345,"sha256":"...","window_log":20,"verified":true},
 "warnings":[]}
```

The server builds the delta from the previous version and **verifies it** by
applying it to the stored previous version and checking every file against
the new manifest. If that ever fails the version is still published, without
a delta (a warning says so), and consoles download the full package.

### What the server checks on upload

Every failure is a 4xx with an `error` sentence saying what to fix.

| Check | Code |
|---|---|
| valid zstd + ustar; only regular files and directories | `invalid_package` |
| `manifest.json` at the root, valid JSON, schema of PLATFORM_PLAN.md §4: `id` reverse-DNS `[a-z0-9.-]` <= 64; `title`; integer `version` >= 1; integer `sdk_api`; `entry`; `creator {id,name}`; `files` non-empty | `invalid_package` |
| every path relative, no `.`/`..`, FAT-safe (no `\ : * ? " < > |`), <= 240 bytes, no case-insensitive duplicates | `invalid_package` |
| the package holds exactly the files listed in `files` (+ manifest.json) with matching `size` and `sha256` | `invalid_package` |
| `media.icon` / `media.banner` refer to listed files | `invalid_package` |
| `type` is `game`, `app` (a program that is not a game, listed with `GET /api/v1/games?type=app`, never with games; its `category` is one of `Media`, `Internet`, `Tools`, `Utilities`, `Streaming`, `Screen savers`, default `Utilities`, and a new version moves it to its manifest's category), `shell`, `engine` or `os`; `permissions` only known names | `invalid_package` |
| `type: "os"` (system package): `kernel8.img` and `os.json` at the root, no ELF `entry`, `abi {major,minor}` = the ABI the kernel provides; `os.json` must be a JSON object. It may also carry `certs/cacert.pem` (Mozilla's roots, MPL-2.0) + `certs/README.md`, listed in `os.json` as `ca_bundle {path, date, sha256, size, license}`; the console installs them as `sys:/system/certs/` when newer than its copy (`mkbootdrive os-package` adds the SDK's bundle by default). Only **admins** may publish it, and only on the **system store** | `invalid_package`, `admin_only` (403), `not_system_store` |
| `channel`: `stable` (default) or `dev` | `invalid_package` |
| `suspend`: `image` (default), `state` or `none`; `suspend_state_max`: integer bytes >= 0 (suspend-design.md §6) | `invalid_package` |
| `sdk_api` (or `abi`) is required for native programs (with `entry`). It is optional for engine-run games (`requires` + no `entry`), but checked if given | `invalid_package` |
| engines: `entry` ELF plus `provides` = non-empty `[{format,name,extensions?,format_api?}]`; `format` matches `[a-z0-9-]{1,32}`, no duplicates; `extensions` like `".nes"`; `format_api` integer >= 1 | `invalid_package` |
| engines: each `provides` item may have `kind` (`system`|`runtime`; default `system` if it has `system`, else `runtime`) and `system {name, maker?, year?, generation?, description?, media? {icon,hero,logo,card}}`; media paths must be in `files`, and art must have the §4a sizes (else 422 `bad_art_size` etc.) | `invalid_package` |
| `tags`: up to 10, each `[a-z0-9-]{1,32}`, no duplicates | `invalid_package` |
| `abi`: `{major, minor}` integers; `major` equals `sdk_api` (`sdk_api` may be left out when `abi` is given) | `invalid_package` |
| engine-run games: `requires {format}` and `content` (non-empty, main file first, every path in `files`); **no** `entry` (no ELF check); `requires`/`content` only on `type: game`, `provides` only on engines | `invalid_package` |
| the id in the URL matches the manifest | `id_mismatch` |
| `sdk_api` is supported (currently `1`) | `unsupported_sdk_api` |
| `entry` (when present) is an ELF64, little-endian, `EM_AARCH64` (183), `ET_DYN` (static PIE) | `invalid_entry` |
| you own the game's creator; `creator.id` matches the game's | `not_owner`, `creator_mismatch` |
| `version` greater than every earlier upload of this id | `version_not_increasing` (409) |
| GPL-family `license` (GPL/LGPL/AGPL) has a `links` entry with `"type":"source"` (in the manifest or the game's metadata) | `source_link_required` |
| size <= 4 GiB | `too_large` (413) |

Art in `manifest.media` is checked too (see [Art](#art)); wrong sizes reject
the upload. Missing art kinds are accepted with a warning.

A missing `license` is accepted with a warning; please set an SPDX id
(`MIT`, `GPL-2.0-only`, `Proprietary`, ...). `sdk_version` is shown on the
game page.

### Art

One art set serves the dashboard and the store (PLATFORM_PLAN.md §4a). Sizes
are exact; the server makes the smaller variants itself.

| Kind | Size | Format | Where it comes from |
|---|---|---|---|
| `icon` | 512x512 | PNG, opaque | package `media/` (manifest `media.icon`) or upload |
| `hero` | 1920x620 | PNG, opaque; no text; subject in the right two-thirds | package or upload |
| `logo` | <= 1280x400 | PNG with transparency, trimmed to its edges | package or upload |
| `card` | 1280x720 | PNG, opaque (`banner` is an alias) | package or upload |
| `cover` | 600x900 | PNG, opaque; optional | package or upload |
| `screenshot` | 1920x1080 | PNG or JPEG; 3-10 per game (max 10) | upload only |
| `video` | <= 90 s, <= 1080p | MP4 (H.264) or WebM | upload only |

- Art inside a package becomes the store art when that version is published
  (or approved), replacing earlier art of the same kind. Uploads replace it
  until the next version with art.
- Errors (422 unless noted): `bad_art_size` (says the size it got and wanted),
  `art_not_opaque`, `logo_not_transparent`, `video_too_long`,
  `video_too_large`, `too_many_screenshots`; `bad_media` (415) for an
  unreadable file or wrong format. A logo with empty borders gets a warning.
- Uploading screenshots adds to the list; `DELETE .../screenshots` clears it.

```sh
pinpub media upload com.example.mygame hero art/hero.png
pinpub media upload com.example.mygame screenshot shots/01.png --caption "Level 1"
pinpub media upload com.example.mygame video trailer.mp4
```

### Shells and permissions need approval

A package with `"type": "shell"` (an alternative dashboard) or any
`permissions` (`storage.all`, `apps.manage`, `net`, `saves.all`, `system`,
`input.inject`; see PLATFORM_PLAN.md §6b) is stored with `"status": "pending_approval"`.
`input.inject` (virtual input devices) is only accepted from apps and shells: a game,
engine or os package asking for it is refused with 422, and an admin can never approve it
for a game. It is
not listed, not offered as an update and its files are not downloadable until
an admin approves it. Shells are listed under the **Dashboards** category, and
requested permissions are shown on the game page.

### Release channels and withdrawn versions

Every version has a `channel`: `stable` (default) or `dev` (set it with
`"channel": "dev"` in the manifest). The store page, `latest_version` and the
default `update?from=` plan use stable releases only. `?channel=dev` adds dev
releases. When you publish a version after a dev release, the server also
builds a delta from the newest stable version, so stable consoles keep
getting deltas.

An admin can **withdraw** a bad version, or move it between channels, on
Admin › System releases, or with
`POST /api/v1/admin/games/{id}/versions/{v} {"withdrawn": true|false, "channel": "stable"|"dev"}`.
Withdrawn versions drop out of listings, update plans and system updates.
Their files stay downloadable. Plans from a withdrawn version say
`"withdrawn_from": true`. Version lists show `"status": "withdrawn"` and the
`channel`.

### Engines

An engine (`"type": "engine"`) is published like a game: same endpoints,
versions, deltas, `update?from=` plans and library. It is listed under the
**Engines** category and in the store's Engines shelf, never among games.
Engines need no admin approval unless they request `permissions`. An
engine-run game whose format no engine provides yet is accepted with a
warning (players can't run it until an engine exists).

### Admin

| Request | |
|---|---|
| `GET /api/v1/admin/pending` | versions awaiting approval |
| `POST /api/v1/admin/games/{id}/versions/{v}/approve` | publish it |
| `POST /api/v1/admin/games/{id}/versions/{v}/reject` | delete it (and its deltas) |
| `POST /api/v1/admin/games/{id}/hide` `{"hidden":true\|false}` | hide / unhide a game |
| `POST /api/v1/admin/creators/{id}/hide` `{"hidden":true\|false}` | hide / unhide a creator and their games |
| `DELETE /api/v1/admin/games/{id}` | remove a game and all its files |
| `POST /api/v1/admin/games/{id}/versions/{v}` `{"withdrawn"?: bool, "channel"?: "stable"\|"dev"}` | withdraw / restore a release, or change its channel |
| `POST /api/v1/admin/downloads/core` (zip body or multipart `file`) | publish a core image (system store; reads `core.json`; 409 if the version exists) |
| `POST /api/v1/admin/downloads/core/{v}` `{"withdrawn"?: bool, "channel"?: "stable"\|"dev"}` | withdraw / restore a core image, or change its channel |
| `POST /api/v1/admin/store` `{"name"?, "description"?, "operator"?, "terms_url"?}` | edit the store identity |
| `POST /api/v1/admin/store/icon` (512x512 image body) | set the store icon |
| `POST /api/v1/admin/formats/{id}/media?kind=icon\|hero\|logo\|card` (image body) | set a system's art (§4a sizes) |
| `POST /api/v1/admin/formats/{id}` `{"name"?, "merge_into"?, "hidden"?, "kind"?, "maker"?, "year"?, "generation"?, "description"?}` | rename a format; merge it into another id (`""` un-merges; games and engines of both then count as the target); hide / unhide it; edit kind and system text (marks it curated) |

The web UI's Admin page does the same, and can also add owners to a creator
and change user roles.

## Cloud suspends

A suspended game's snapshot (`suspend.pss`, docs/suspend-design.md in the console repo) synced with
the game's store, under the user's token. The store lists `"suspends"` in `features` and its
per-snapshot limit in `suspend_max_bytes`. The server never reads the content.

| Method and path | |
|---|---|
| `GET /api/v1/me/suspends` | `{"suspends":[entry + "previous": entry\|null], "max_bytes", "used_bytes", "quota_bytes", "store_max_bytes"}` |
| `GET /api/v1/me/suspends/{game_id}` | one entry (`ETag: "<rev>"`): `{game_id, rev, kind, size, sha256, created, uploaded, device:{id,name}, game_version, engine, abi, meta, claimed:{device, at}\|null, data_url, thumb_url, previous}` |
| `GET .../{game_id}/data[?rev=N]`, `.../thumb[?rev=N]` | the snapshot (Range supported) and its PNG thumbnail; `?rev` reaches the previous one |
| `POST .../{game_id}/uploads` `{size, sha256, meta:{kind:"image"\|"state", created, device, game_version, engine, abi}, thumb?: base64 PNG}` | 201 `{upload_id, chunk_size, received, expires_in}`; 413 `too_large` past the player's limit, 413 `quota` |
| `PUT .../uploads/{upload_id}` + `Content-Range: bytes a-b/size` | a chunk (at most `chunk_size`); `a` may not be past the bytes received so far (416 + `received`), so chunks can be re-sent |
| `GET .../uploads/{upload_id}` | `{received}`: where to resume. Unfinished uploads expire after 24 h |
| `POST .../uploads/{upload_id}/commit` + `If-Match: <rev>` or `If-None-Match: *` | checks size + sha256 -> the entry; 412 + `current` on a conflict (the upload stays, retry the commit), 409 `incomplete` |
| `POST .../{game_id}/claim` `{rev, device:{id,name}}` | marks it continued on that console; 412 if the rev changed |
| `DELETE .../{game_id}` + `If-Match: <rev>` | deletes the current one (the previous stays until it expires) |
| `GET/POST /api/v1/me/suspend-settings` `{max_bytes}` | the player's limit for one snapshot: 0 (never) .. `suspend_max_bytes`, default 64 MB |

Per game the server keeps the current snapshot and the previous one; a replaced snapshot is kept 7 days.
Revisions never repeat. Current + previous of all games count against the user's quota (512 MB by
default). The account page lists and deletes them and sets the limit.

## Remote install and launch

A signed-in player can send "install" or "play" from a game page on the web store to one of the
consoles linked to their account. A linked console is a device token from the device-code flow; its
`id` is that token's id. Commands queue on the store and expire. The console fetches them with its
own device token and reports progress, which the web page shows as it happens. A store that supports
this lists `"remote"` in `features`.

**Who may call what**

* Queueing and cancelling need the web session cookie **and** an `X-CSRF-Token` header. Any bearer
  token (console or API) is refused with 403 `session_only`. So a console can never command
  another console, and neither can a script.
* The `/console/...` endpoints take only a device token (403 `device_only` for API tokens or a cookie).
  A console sees and reports only its own commands (404 for anything else).

**Console side** (device token)

| Method and path | |
|---|---|
| `POST /api/v1/console/hello` `{state:"dashboard"\|"game"\|"idle", running?: game_id, installed?: {game_id: version} or [{id, version}], dashboard?: "id@version", abi?: "1.2", can_switch?: bool}` | presence: send it at boot, after an install or uninstall, and when a game starts or stops. `installed` replaces the list when present. Returns `{console, poll:{wait, online_secs}}` |
| `GET /api/v1/console/commands?wait=0..30` | the console's unfinished commands: `{commands:[cmd + expires_ts, sig], cancelled:[ids], wait, server_time}`. Queued commands become `delivered`. With `wait`, the request is held until something arrives or `wait` seconds pass (long-poll). Every call counts as "online" for 75 s |
| `POST /api/v1/console/commands/{id}` `{status, progress?, detail?, version?}` | report a status: `acknowledged`, then `downloading` (`progress` 0-100) and `installed` for an install; `busy` or `launched` for a launch; `failed` (+ `detail`) for either. 409 `final` once finished, except one correction: `failed` after `launched` (the game did not start or crashed at once; accepted at any time, also after a console restart; the console leaves the game state). Late or out-of-order reports are ignored |

A command is `{id, console, action:"install"|"launch", game_id, version, title, status, progress,
detail, created, updated, expires, final}`. `version` is the store's latest version when it was queued
(a hint; install through the normal store path on the console's channel).

`sig` = hex HMAC-SHA256 with key = hex `sha256(device token)` (ASCII) over
these lines joined with `\n` (no trailing newline): `pinstant-remote-v1`, `{id}`, `{console}`,
`{action}`, `{game_id}`, `{version}` (empty if null), `{expires_ts}`. `console`, `version` and `expires_ts` are
JSON numbers: sign them as decimal text, exactly as written (`console` is the console id, e.g. `17`).
Drop a command whose `sig` doesn't match, or whose `expires_ts` has passed.

Statuses: `queued`, then `delivered`, `acknowledged`, `downloading`, `busy`, and finally one of
`installed`, `launched`, `failed`, `expired` or `cancelled`. A command that isn't finished
(including `busy`) is sent on every poll until it finishes or expires. Ids listed in `cancelled`
(cancelled or expired in the last hour) should be dropped if the console still holds them.

**Web side** (session + `X-CSRF-Token`, except the reads)

| Method and path | |
|---|---|
| `GET /api/v1/me/consoles` | `{consoles:[{id, name, linked, online, last_seen, state, running, installed, abi, dashboard, can_switch, remote}]}` (session or bearer) |
| `POST /api/v1/me/consoles/{id}/commands` `{action, game_id}` | 201 command + `console_online`, `console_state`. An install also adds the game to the library. Errors: 409 `not_installed` (launch needs the game in the console's `installed`), 404, 429 `rate_limited` (10 a minute, 60 an hour per account, `retry_after`), 429 `too_many_pending` (8 unfinished per console). If the same action for the same game is already unfinished, that command comes back with `duplicate: true` |
| `GET /api/v1/me/remote/{id}?since=<stamp>&wait=0..30` | the command + `stamp`. With `since` and `wait`, the request is held until the status or progress changes (long-poll) |
| `POST /api/v1/me/remote/{id}/cancel` | cancels it unless it is finished; 409 `too_late` once downloading |
| `GET /api/v1/me/remote-log` | `{log:[{at, who:"web"\|"console", event, detail, console, command}]}`, newest first |

The account page lists the consoles (online status, last seen), renames and unlinks them (an unlinked
console's token is revoked and its unfinished commands are cancelled), and shows the remote activity log.

## Send to console (phone uploads)

A phone can send a file to a console: today, a dashboard background image. The console asks the
store for a one-time upload code and shows the link as a QR code. The phone opens the link, signs
in to the account the console is linked to, and uploads. The console long-polls and downloads the
result. A store that supports this lists `"send_to_console"` in `features`.

**Console** (device token only; 403 `device_only` otherwise)

| Method and path | |
|---|---|
| `POST /api/v1/console/uploads` `{kind: "background"}` | 201 `{session, kind, status:"waiting", code, url, expires, expires_in}`. `url` is `<store>/u/<code>`; show it as a QR code. The code works once and expires after 10 minutes. A new code cancels this console's earlier waiting one. Limit: 10 codes per console per 10 minutes (429 `rate_limited`) |
| `GET /api/v1/console/uploads/{session}?wait=0..30` | `{session, status, expires, expires_in, item}`, where status is `waiting`, `uploaded`, `expired` or `cancelled`. With `wait`, the call is held until the upload arrives (long-poll). Once the status is `uploaded`, `item` is set |
| `POST /api/v1/console/uploads/{session}/cancel` | the user left the screen: the code stops working |

**The account's files** (device token, API token, or the web session; DELETE with a cookie needs `X-CSRF-Token`)

| Method and path | |
|---|---|
| `GET /api/v1/me/files[?kind=background]` | `{files:[item], count, used_bytes, max_files:50, max_bytes:209715200}`, newest first, so the console can offer earlier backgrounds again |
| `GET /api/v1/me/files/{id}` | the converted file (`X-Sha256`, `Cache-Control: private`) |
| `GET /api/v1/me/files/{id}/original`, `.../thumb` | the photo as uploaded (rotated upright, longest side at most 4096 px, as a JPEG), and a 320x180 thumbnail |
| `DELETE /api/v1/me/files/{id}` | deletes it; the account page also does this |

An item is `{id, kind, name, mime, size, width, height, sha256, fit, created, url, original_url, thumb_url}`.

**Kind `background`**
- The phone's picker asks for `image/jpeg,image/png,image/webp`. iPhones convert HEIC photos to JPEG
  for that list, so HEIC never reaches the store. Anything else is a 415 `unsupported_type`.
- The upload limit is 20 MB (413 `too_large`).
- The store applies the camera rotation, then re-encodes, so EXIF, GPS and other metadata are
  dropped. Transparency becomes black.
- The result is a 1920x1080 JPEG. The page offers a `fit`: `cover` (fill the screen and crop the
  edges; the default) or `contain` (the whole photo, with black bars).
- Each account holds at most 50 files or 200 MB (413 `quota`) and can upload 30 per hour (429).

**Phone page** `GET/POST /u/<code>` (the web store)
- When signed out, it sends the user to sign in first.
- When the console belongs to another account, or has been unlinked, it refuses with 403
  `wrong_account`.
- Used or expired codes get 410.
- The page posts multipart (`file`, `fit`, `csrf`). It answers `201 {item, console}` to
  `Accept: application/json`, or a "Sent" page otherwise.

Other kinds can be added later as rows in the store's `KINDS` table (accept list, checks,
conversion); the endpoints stay the same.

## Libraries (system store only)

The library registry behind `pin add` (user guide: `libraries.md`). Only the
system store hosts libraries for now; other stores answer 404
`not_system_store`. Library archives are source packages
`<name>-<version>-r<revision>.tar.zst` (a tar with `lib.json` at the root,
made by `pin lib package`).

| Method and path | |
|---|---|
| `GET /api/v1/libs?q=words` | `{"libs":[{name, description, homepage, license, owner, approved, hidden, latest:{version, revision}, versions:[...]}]}` |
| `GET /api/v1/libs/{name}` | one library; `versions` newest first, each `{version, revision, sdk, abi_min_minor, license, attribution, features, dependencies, provides, built_with, compat:{"<sdk>":{result, log?, at}}, url, size, sha256, yanked, published}` |
| `GET /files/libs/{name}/{name}-{version}-r{rev}.tar.zst` | the archive (`url` above) |
| `POST /api/v1/publish/libs` (archive body, or multipart field `package`) | publish a version; the library is created on first publish (a new owner's library waits for admin approval of the name; admins' are approved) |
| `POST /api/v1/publish/libs/{name}/versions` | the same, for an existing library |
| `POST /api/v1/publish/libs/{name}/versions/{version}-r{rev}/yank` `{"yanked": true\|false}` | owner: hide a version from new resolution (locked games keep it) |
| `POST /api/v1/publish/libs/{name}/versions/{version}-r{rev}/sdk` `{"max": "1.3"}` | owner: narrow the SDK range to `< max` (it can only shrink) |
| `POST /api/v1/admin/libs/{name}/versions/{version}-r{rev}/compat` `{"sdk", "result": "ok"\|"failed", "log"?}` | admin, or a CI token (Admin page "CI tokens": accepted only here, shown once, revocable): record an SDK test result |
| `POST /api/v1/admin/libs/{name}` `{"approved"?, "hidden"?}` | admin: approve or hide a library |

On upload the server checks: `lib.json` fields (name, MAJOR.MINOR.PATCH
version, revision, SPDX `license`, `license_files` present, `attribution`,
`sdk` range with a minimum), every file in `lib.json` `files` is present with
its size and sha256 (and nothing else), safe paths only, versions are
immutable (re-publishing the same version-revision is refused), at most
128 MB packed / 512 MB unpacked. The web UI lists libraries at `/libs`.

## Channels (dev builds) and your own pending versions

- Every game version is on the **release** channel (`"stable"` in the data;
  `"release"` is accepted) or the **dev** channel. The publisher picks it:
  `POST /api/v1/publish/games/{id}/versions?channel=dev|release` (or the
  manifest's `"channel"`; default release). Dev versions need no approval
  (also on a store that reviews everything), unless they are dashboards or
  ask for privileged permissions.
- **Dev view:** send `X-Pinstant-Channel: dev` (a console in developer mode
  does) or `?channel=dev`. The catalogue, game details and update plans then
  include dev versions (newest of either channel). Without it you see each
  game at its newest release, and games with only dev versions not at all.
  Summaries carry `"channel": "release"|"dev"`; versions `"channel"` and
  `"promote_pending"`. The OS and dashboards' update channel (`?channel=` on
  `/system/updates`) is separate and unaffected.
- **Promote:** `POST /api/v1/publish/games/{id}/versions/{v}/promote` (owner):
  `{"status":"pending_approval"}` until an admin approves it in the queue
  (`GET /admin/pending` lists it with `"promote": true`); an admin's own
  request applies at once (`"channel":"release"`). Rejecting a promotion
  keeps the version on dev.
- **Your own versions awaiting approval:** with your token (or website
  session), the catalogue, details and update plans include your games'
  versions that are pending approval, with `"status": "pending_approval"`,
  and you can download their files (send the token on `/files/...` too).
  Nobody else sees them. Admin rejections take `{"reason": "..."}`
  (`POST /admin/games/{id}/versions/{v}/reject`); your game's details then
  list `"rejected": [{"version", "version_name", "reason", "channel",
  "rejected"}]`.

## Publishing with pinpub

`tools/pinpub/pinpub.py` wraps the publishing API. Python 3.8+, standard
library only (if the `zstandard` module is installed it reads the game id from
the package; otherwise from the `<id>-<version>.tar.zst` file name or `--id`).

```sh
pinpub login --token pst_...                    # once; saved to ~/.config/pinpub/config.json
pinpub whoami
pinpub creator create --id my-studio --name "My Studio" --url https://example.org
pinpub game create --from build/manifest.json   # optional: the first publish also creates it
pinpub publish com.example.mygame-1.tar.zst
pinpub media upload com.example.mygame hero     art/hero.png     # icon/hero/logo/card/cover normally ship in the package
pinpub media upload com.example.mygame video    trailer.mp4
pinpub media upload com.example.mygame screenshot shots/1.png --caption "Level 1"
pinpub game update --from build/manifest.json --license-note "Music: CC-BY 4.0, see credits"
pinpub status com.example.mygame
pinpub update-plan com.example.mygame --from 1
pinpub lib publish dist/zlib-1.3.1-r1.tar.zst    # libraries (see "Libraries" above)
pinpub lib info zlib
pinpub lib yank zlib 1.3.1-r1                    # --undo to restore
pinpub lib sdk-cap zlib 1.3.1-r1 1.4
pinpub lib compat zlib 1.3.1-r1 --sdk 1.0.0 --result ok     # admin / CI
```

- The default server is the public store `https://pinstant.ezmuze.co.uk`.
  `pinpub publish` sends to the **dev channel** unless `--channel release`
  (see "Channels" below); `pinpub promote <id> <version>` asks for a dev
  version to become a release. Commands that change something print
  `pinpub: store: <url>` (and the channel) first. Tokens are per server.
- `--server URL` (or `PINPUB_SERVER`) picks another marketplace;
  `PINPUB_TOKEN` overrides the saved token (handy in CI and for agents).
- `--json` prints one JSON object: `{"ok":true,"result":{...}}` or
  `{"ok":false,"exit_code":3,"error":"...","response":{"error","code",...}}`.
- Exit codes: `0` ok, `1` usage or local error, `2` not signed in / not
  allowed (401/403), `3` rejected by the server's validation (4xx), `4` server
  or network error.
- `game create|update --from manifest.json` sends `id`, `title`, `creator`,
  `category`, `age_rating`, `description`, `links` and `license` from the
  manifest (`type: shell` sets the category to Dashboards). Use
  `--description-file`, `--license-note`, `--video-url` for the rest.
