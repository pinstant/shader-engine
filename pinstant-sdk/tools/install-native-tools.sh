#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu
if [ "$#" -ne 1 ]; then echo 'Usage: tools/install-native-tools.sh RELEASE-linux-x86_64-musl.tar.gz' >&2; exit 2; fi
archive=$(CDPATH= cd "$(dirname "$1")" && pwd)/$(basename "$1")
expected=957cb5b98e67fe11d2cb0d8c76de84dbdeb161ab8ec37c5e55a9e93fbe62e33b
actual=$(sha256sum "$archive"); actual=${actual%% *}
[ "$actual" = "$expected" ] || { echo 'Archive SHA256 mismatch; nothing installed.' >&2; exit 2; }
tools=$(CDPATH= cd -P "$(dirname "$0")" && pwd)
destination=$tools/native/linux-x86_64-musl
[ ! -e "$destination" ] || { echo "Destination exists: $destination. Move it aside explicitly before replacing it." >&2; exit 2; }
mkdir -p "$tools/native"
stage=$(mktemp -d "$tools/native/.stage-XXXXXXXX")
trap 'rm -rf "$stage"' EXIT HUP INT TERM
# The pinned archive hash authenticates its member names before extraction.
tar -xzf "$archive" -C "$stage"
(cd "$stage" && sha256sum -c SHA256SUMS)
for tool in pin pinctl pinpub; do [ -f "$stage/$tool" ] || exit 2; chmod +x "$stage/$tool"; done
mv "$stage" "$destination"
trap - EXIT HUP INT TERM
echo "Installed verified d1c40f1 tools: $destination"
