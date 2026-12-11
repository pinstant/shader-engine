# Native launcher candidate

This branch prepares the switch for review. It does not activate another SDK
checkout or change PATH. Approval and integration are a separate step.

`tools/pin` and Windows `tools/{pin,pinctl,pinpub}.cmd` select SDK-relative
executables under `tools/native/windows-x86_64/` or
`tools/native/linux-x86_64-musl/`. POSIX users can invoke
`tools/bin/{pin,pinctl,pinpub}`. The latter names cannot occupy `tools/pinctl`
and `tools/pinpub`: those directories hold the Python reference packages.
No Python interpreter is used by the native path. A compiler is still required
to build games; `pin doctor` checks the toolchain.

The launchers preserve the working directory, arguments and existing environment.
They supply `PINSTANT_SDK` only when unset/empty. `PIN_PY=1` explicitly selects
the existing Python reference; `PIN_PYTHON` optionally names its interpreter
executable (not a command with options). `PIN_PY=1 PIN_REQUIRE_NATIVE=1` fails.
Missing binaries and unsupported hosts fail with installation/fallback guidance;
there is no implicit fallback. Supported native hosts are Windows AMD64 and
Linux x86_64 (static musl); Git Bash on AMD64 selects the Windows binaries.
ARM64 and macOS currently require the explicit Python reference.

## Install into the checkout being reviewed

Obtain the immutable d1c40f1 release archives. The installers validate their
pinned SHA256 before extraction and every file against SHA256SUMS afterward.
Windows also checks each executable against manifest.json. Linux authenticates
the complete manifest through the pinned archive hash. No network, package
installation or PATH change occurs. Existing platform directories are refused;
move an existing version aside explicitly before an upgrade. Binary directories
are gitignored, and no release executable is committed in this branch.

Windows PowerShell, from the isolated candidate SDK:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools/install-native-tools.ps1 -Platform windows-x86_64 -Archive ~/pinstant-coordination/native-tools-d1c40f1-windows-x86_64.zip
tools/pin.cmd doctor
tools/pinctl.cmd --help
tools/pinpub.cmd --help
$env:PIN_PY='1'; tools/pin.cmd --help; Remove-Item Env:PIN_PY
```

Linux, from the isolated candidate SDK:

```sh
sh tools/install-native-tools.sh /path/to/native-tools-d1c40f1-linux-x86_64-musl.tar.gz
tools/bin/pin doctor
tools/bin/pinctl --help
tools/bin/pinpub --help
PIN_PY=1 tools/bin/pin --help
```

The PowerShell installer can also stage the Linux archive with
`-Platform linux-x86_64-musl`; when transferring that directory to a Linux
filesystem, restore executable permissions with `chmod +x tools/native/linux-x86_64-musl/{pin,pinctl,pinpub}`.

Archive SHA256 values:

| Archive | SHA256 |
| --- | --- |
| native-tools-d1c40f1-windows-x86_64.zip | `33a29486d2e0b88852e24e871b83c169670566d6e19e55b74dbbb83cc680e4e1` |
| native-tools-d1c40f1-linux-x86_64-musl.tar.gz | `957cb5b98e67fe11d2cb0d8c76de84dbdeb161ab8ec37c5e55a9e93fbe62e33b` |

## Approval, activation and rollback

Review this branch's diff and host evidence first. Before activation, preserve
local launcher edits or commit them; do not overwrite a dirty shared checkout.
After approval, cherry-pick the launcher candidate commit into the desired SDK,
then run that checkout's installer for its host. Existing users of `tools/pin`
or `tools/pin.cmd` then use native binaries. POSIX `pinctl` and `pinpub` users
invoke `tools/bin/pinctl` and `tools/bin/pinpub`; no global PATH edit is needed.
Until that commit is integrated, another checkout's launchers are unaffected.

For an immediate per-command rollback set `PIN_PY=1`. To undo the persistent
switch, revert the candidate commit with `git revert <candidate-commit>`.
The ignored `tools/native` directory can remain; the restored Python launchers
do not execute it. If replacing an older native installation, rename its platform
directory aside before installation and restore that saved directory to roll
back its binaries. Never overwrite the immutable release archives.

## Host verification

After staging the appropriate archive, run:

```sh
python3 tests/host/native_launchers.py
python3 tests/host/native_installer.py /path/to/native-tools-d1c40f1-linux-x86_64-musl.tar.gz
```

On Windows use `python` and the Windows zip argument. The launcher suite runs
native help with no Python on PATH, doctor, real C game scaffolding and AArch64
compile/link, spaces/Unicode/ampersand arguments, caller cwd, SDK override,
explicit Python fallback, conflicting flags, unsupported architecture and missing
binary failures. The installer suite uses disposable directories and tests
corrupt archive rejection before writes, verified installation, executable help,
and preservation of an existing installation. No console is contacted.
