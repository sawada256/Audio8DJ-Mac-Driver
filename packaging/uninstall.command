#!/bin/bash
# Removes hn Audio 8 DJ through manage.sh: the installed copy if present,
# otherwise the one in the extracted release ZIP. Asks for the admin password.
#
# Usage: bash uninstall.command [--dry-run]
#   --dry-run  shows what would be removed; needs no sudo

set -euo pipefail
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
cd "$(dirname "$0")"

manager='/Library/Application Support/hnAudio8DJ/manage.sh'
if [ ! -f "$manager" ]; then
    manager="$PWD/payload/Library/Application Support/hnAudio8DJ/manage.sh"
fi
if [ ! -f "$manager" ]; then
    echo 'Uninstaller not found. Run this from the extracted release ZIP.' >&2; exit 1
fi

case "${1:-}" in
    --dry-run) exec /bin/bash "$manager" --dry-run ;;
    '') ;;
    *) echo 'Usage: bash uninstall.command [--dry-run]' >&2; exit 2 ;;
esac

if [ "$(id -u)" -ne 0 ]; then
    exec sudo /bin/bash "$PWD/uninstall.command"
fi

bash "$manager" uninstall
