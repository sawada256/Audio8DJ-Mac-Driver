#!/bin/bash
# conflict_test: manage.sh finds and removes other Audio 8 DJ drivers, with a backup.
# Runs against a fake file tree (ROOT); never touches the real system.

set -euo pipefail
cd "$(dirname "$0")/.."

root=$(mktemp -d "${TMPDIR:-/tmp}/a8dj-conflict.XXXXXX")
trap 'rm -rf "$root"' EXIT

fake() { mkdir -p "$root$(dirname "$1")"; echo x > "$root$1"; }

fake '/Library/Audio/Plug-Ins/HAL/Audio8DJ.driver/Contents/Info.plist'
fake '/Library/LaunchAgents/com.sawada.audio8dj.midid.plist'
fake '/Library/Application Support/Audio8DJ/manage.sh'
fake '/usr/local/bin/a8dj-midid'
fake '/Library/Audio/Plug-Ins/HAL/OpenA8DJ.driver/Contents/Info.plist'
fake '/Library/LaunchAgents/org.opena8dj.midid.plist'
fake '/usr/local/bin/opena8dj-midid'
fake '/usr/local/bin/opena8dj-control'
fake '/Applications/OpenA8DJ Control Center.app/Contents/Info.plist'
fake '/usr/local/bin/unrelated-tool'

# sawada's older per-user agent in the console user's home
export CONSOLE_HOME=/Users/dj
fake '/Users/dj/Library/LaunchAgents/com.sawada.audio8dj.midid.plist'

listed=$(ROOT="$root" bash packaging/manage.sh list-conflicts)
for expected in /Users/dj/Library/LaunchAgents/com.sawada.audio8dj.midid.plist Audio8DJ.driver com.sawada.audio8dj.midid.plist OpenA8DJ.driver \
                org.opena8dj.midid.plist opena8dj-midid 'OpenA8DJ Control Center.app'; do
    grep -qF "$expected" <<<"$listed" || { echo "FAIL: not listed: $expected"; exit 1; }
done
grep -qF unrelated-tool <<<"$listed" && { echo 'FAIL: unrelated file listed'; exit 1; }

ROOT="$root" bash packaging/manage.sh remove-conflicts >/dev/null
for gone in '/Library/Audio/Plug-Ins/HAL/Audio8DJ.driver' '/Library/LaunchAgents/com.sawada.audio8dj.midid.plist' \
            '/Library/Application Support/Audio8DJ' '/usr/local/bin/a8dj-midid' \
            '/Library/Audio/Plug-Ins/HAL/OpenA8DJ.driver' '/Library/LaunchAgents/org.opena8dj.midid.plist' \
            '/usr/local/bin/opena8dj-midid' '/usr/local/bin/opena8dj-control' '/Applications/OpenA8DJ Control Center.app' \
            '/Users/dj/Library/LaunchAgents/com.sawada.audio8dj.midid.plist'; do
    [ ! -e "$root$gone" ] || { echo "FAIL: still present: $gone"; exit 1; }
done

[ -e "$root/usr/local/bin/unrelated-tool" ] || { echo 'FAIL: unrelated file removed'; exit 1; }
backup=$(find "$root/Library/Application Support/hnAudio8DJ/Backups" -path '*HAL/Audio8DJ.driver/Contents/Info.plist' | head -1)
[ -n "$backup" ] || { echo 'FAIL: no backup of the sawada driver'; exit 1; }
[ -z "$(ROOT="$root" bash packaging/manage.sh list-conflicts)" ] || { echo 'FAIL: conflicts remain'; exit 1; }

echo 'PASS: conflicting drivers listed, backed up and removed; unrelated files kept'
