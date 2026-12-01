#!/bin/bash
# Installs hn Audio 8 DJ from the extracted release ZIP: checks the checksums
# and signatures, offers to remove other Audio 8 DJ drivers, copies the payload
# and lets manage.sh activate driver and MIDI agent. Asks for the admin password.
#
# Usage: bash install.command [--dry-run]
#   --dry-run  checks the files and shows what would change; needs no sudo

set -euo pipefail
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
cd "$(dirname "$0")"

case "${1:-}" in
    ''|--dry-run) ;;
    *) echo 'Usage: bash install.command [--dry-run]' >&2; exit 2 ;;
esac

if [ ! -f SHA256SUMS ] || [ ! -d payload ]; then
    echo 'Run this from the fully extracted release ZIP (the script alone cannot install).' >&2
    exit 1
fi

shasum -a 256 -c SHA256SUMS
for required in \
    'payload/Library/Audio/Plug-Ins/HAL/hnAudio8DJ.driver/Contents/MacOS/Audio8DJ' \
    'payload/usr/local/bin/a8dj-midid' \
    'payload/Library/LaunchAgents/de.hn-worx.a8dj.midid.plist' \
    'payload/Library/Application Support/hnAudio8DJ/manage.sh'; do
    [ -f "$required" ] || { echo "missing: $required" >&2; exit 1; }
done

codesign --verify --strict 'payload/Library/Audio/Plug-Ins/HAL/hnAudio8DJ.driver'
codesign --verify --strict payload/usr/local/bin/a8dj-midid

if [ "${1:-}" = --dry-run ]; then
    bash 'payload/Library/Application Support/hnAudio8DJ/manage.sh' --dry-run
    exit 0
fi

major=$(sw_vers -productVersion | cut -d. -f1)
if [ "$major" -lt 11 ]; then
    echo 'macOS 11 or later is required.' >&2; exit 1
fi
case "$(uname -m)" in arm64|x86_64) ;; *) echo 'Unsupported CPU.' >&2; exit 1 ;; esac

echo 'Installing hn Audio 8 DJ audio and MIDI. System audio will pause briefly.'
if [ "$(id -u)" -ne 0 ]; then
    exec sudo /bin/bash "$PWD/install.command"
fi

found=$(bash 'payload/Library/Application Support/hnAudio8DJ/manage.sh' list-conflicts)
if [ -n "$found" ]; then
    echo 'Other Audio 8 DJ drivers found (only one driver can drive the device):'
    printf '%s\n' "$found" | sed 's/^/  /'
    read -r -p 'Remove them (with a backup) and continue? [y/N] ' answer
    case "$answer" in y|Y) ;; *) echo 'Cancelled.'; exit 1 ;; esac
fi

bash 'payload/Library/Application Support/hnAudio8DJ/manage.sh' prepare
for destination in \
    '/Library/Audio/Plug-Ins/HAL/hnAudio8DJ.driver' \
    '/Library/Application Support/hnAudio8DJ' \
    '/Library/LaunchAgents/de.hn-worx.a8dj.midid.plist' \
    '/usr/local/bin/a8dj-midid' \
    '/usr/local/bin/a8dj-ctl' \
    '/usr/local/bin/a8dj-loopback' \
    '/Applications/hn Audio 8 DJ.app'; do
    mkdir -p "$(dirname "$destination")"
    # Replace the complete bundle so obsolete files cannot survive an update.
    if [ "$destination" = /Library/Audio/Plug-Ins/HAL/hnAudio8DJ.driver ] ||
       [ "$destination" = '/Applications/hn Audio 8 DJ.app' ]; then
        rm -rf "$destination"
    fi
    ditto "payload$destination" "$destination"
done

bash '/Library/Application Support/hnAudio8DJ/manage.sh' activate
