#!/bin/bash
# ctl_name_test: "a8dj-ctl name --default" rewrites the name line of a config
# file and keeps everything else, including the file mode. Uses A8DJ_CONF, so
# the real /Users/Shared/audio8dj.conf is never touched; no device needed.

set -euo pipefail
cd "$(dirname "$0")/.."

dir=$(mktemp -d "${TMPDIR:-/tmp}/a8dj-ctl-name.XXXXXX")
trap 'rm -rf "$dir"' EXIT

clang -O1 -Wall -Wextra -Werror -Wno-deprecated-declarations -Iplugin -o "$dir/a8dj-ctl" tools/a8dj-ctl.c \
    -framework CoreAudio -framework CoreMIDI -framework CoreFoundation -framework IOKit

export A8DJ_CONF="$dir/audio8dj.conf"
ctl() { "$dir/a8dj-ctl" "$@"; }

printf 'preset=low\n# comment\n' >"$A8DJ_CONF"
chmod 666 "$A8DJ_CONF"
ctl name --default "Studio" >/dev/null
[ "$(cat "$A8DJ_CONF")" = $'preset=low\n# comment\nname=Studio' ]
[ "$(stat -f %Lp "$A8DJ_CONF")" = 666 ]

ctl name --default "A8 Live" >/dev/null
[ "$(grep -c '^name=' "$A8DJ_CONF")" = 1 ] && grep -qx 'name=A8 Live' "$A8DJ_CONF"

ctl name --default "" >/dev/null
[ "$(cat "$A8DJ_CONF")" = $'preset=low\n# comment' ]

rm "$A8DJ_CONF"
ctl name --default "Studio" >/dev/null                 # no file yet: created
[ "$(cat "$A8DJ_CONF")" = 'name=Studio' ]

status=0; ctl name --default >/dev/null 2>&1 || status=$?
[ "$status" = 2 ]

echo "PASS: a8dj-ctl name --default writes, replaces and removes the name line, keeps other lines and the mode"
