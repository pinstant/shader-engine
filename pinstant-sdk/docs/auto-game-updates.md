# Idle automatic game updates

Dashboard10 adds Settings → System → Auto update games. The setting defaults
on for new and existing preference files. Failed preference writes leave the
previous policy in effect. A quiet footer chip reports actual update work;
catalog checks, skips and failures do not open dialogs or wake a screensaver.

The shell library exposes `pin_auto_update.h`; this is a library feature and
does not add kernel ABI entries. The dashboard grants work only in ordinary
frames or existing `PIN_EV_BG_TICK` screensaver slices. It cancels before all
launch/resume paths, modal launches and overlay frames. Returning to the
dashboard automatically starts a fresh check. Incomplete private downloads are
discarded and restarted; HTTP Range resumption is deliberately not used.

Installed games, engines needed by installed games, and ordinary nonresident apps are candidates. OS/dashboard packages use their separate updater. Apps with background capability, screensaver categories, malformed background flags or unknown presentation modes are skipped: the existing ABI cannot prove those residents stopped. The rule is enforced for both old and target manifests.
An origin must resolve to exactly one enabled store with the same stable ID;
a moved URL with that ID is supported. Unknown or ambiguous origins, unpublished
or withdrawn base versions, unknown channels, channel changes and locally
modified packages are skipped. Store detail `versions[]` proves the base and
target channel/status; the installed-version store manifest authenticates the
entire installed file map and metadata. The full-package plan must agree with
the selected version's size and SHA256. Only origin-relative package URLs are
accepted, preventing bearer forwarding to unrelated hosts.

RAM and disk suspensions protect the matching game; any suspension protects
shared engines. Unrelated games can update while another game is suspended.
Snapshot discovery is checked at selection and immediately before commit.
Unknown snapshot support or an overflowing/error snapshot list fails closed.
Manual download/install/inbox jobs and kernel long jobs take priority.

Network callbacks accept at most4KiB per poll. Hashing, decompression, stage
verification and recovery advance in small slices without busy-hook callbacks
or yielding. Manifests are capped at128KiB/512files; directory depth and paths
are limited to the collector's supported bounds. Metadata tokenization and
snapshot discovery remain single bounded operations; filesystem latency is
not a hard realtime guarantee. Archives are capped at256MiB. Store errors
back off for60seconds; a completed installed-app sweep waits15minutes.

Files are prepared in private cache directories. The automatic installer checks
permissions, unchanged dependencies, SDK/ELF compatibility, persisted-file
hashes, and the installed base again before commit. Two renames commit without
yield/callback boundaries. Saves are never moved or deleted. A hash-anchored
journal keeps the old tree until the new current tree is verified; recovery
validates or restores it before garbage collection. Unresolved recovery errors
remain sticky and prevent a new transaction. Recovery also pauses while a game
or modal owns the foreground.

Run `python3 tests/host/auto_updates/run_stage.py` and `run_controller.py` on a
POSIX host with gcc, system libzstd (or Python zstandard), and ASan/UBSan. The
controller suite uses the production scheduler, HTTP parser, installer and a
local synthetic store. These host proofs do not establish target filesystem
power-fail guarantees or physical dashboard/game launch timing.

## Legacy package metadata

Old packages may omit optional `type` (meaning `game`) and `sdk_min`.
The catalog derives `sdk_min` from `sdk_version`, which records build provenance
and may say `1.0.0` even for packages predating the release candidates. The
scheduler permits that exact inferred value provisionally. The staged raw
manifest remains authoritative: every explicit minimum is checked strictly.
Without an explicit minimum, only a supported provenance version or the known
legacy `1.0.0` is eligible. Native entries must still pass actual ELF ABI note
major/table validation and any declared manifest ABI major/minor must be served.
Engine-run content retains its unchanged format requirements. Unknown/future
versions, malformed optional fields and explicit unsupported minima fail closed.

`run_public_pair.py FIXTURE_DIRECTORY` replays captured public metadata and
archives against an actual installed tree without contacting a console/store.
Large or proprietary package fixtures remain external and are not committed.
