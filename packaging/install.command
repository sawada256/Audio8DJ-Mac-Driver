#!/bin/bash
set -euo pipefail
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
cd "$(dirname "$0")"
case "${1:-}" in
    ''|--dry-run) ;;
    *) echo 'Usage: bash install.command [--dry-run]' >&2; exit 2 ;;
esac
if [ ! -f SHA256SUMS ] || [ ! -d payload ]; then
    echo '配布ZIPをすべて展開したフォルダで実行してください（スクリプトだけでは導入できません）。' >&2
    exit 1
fi
shasum -a 256 -c SHA256SUMS
for required in \
    'payload/Library/Audio/Plug-Ins/HAL/hnAudio8DJ.driver/Contents/MacOS/Audio8DJ' \
    'payload/usr/local/bin/a8dj-midid' \
    'payload/Library/LaunchAgents/de.hn-worx.a8dj.midid.plist' \
    'payload/Library/Application Support/hnAudio8DJ/manage.sh'; do
    [ -f "$required" ] || { echo "不足: $required" >&2; exit 1; }
done
codesign --verify --strict 'payload/Library/Audio/Plug-Ins/HAL/hnAudio8DJ.driver'
codesign --verify --strict payload/usr/local/bin/a8dj-midid
if [ "${1:-}" = --dry-run ]; then
    bash 'payload/Library/Application Support/hnAudio8DJ/manage.sh' --dry-run
    exit 0
fi
major=$(sw_vers -productVersion | cut -d. -f1)
if [ "$major" -lt 11 ]; then
    echo 'macOS 11以降が必要です。' >&2; exit 1
fi
case "$(uname -m)" in arm64|x86_64) ;; *) echo '未対応のCPUです。' >&2; exit 1 ;; esac
echo 'Audio 8 DJの音声・MIDIをインストールします。Mac全体の音声が一時停止します。'
if [ "$(id -u)" -ne 0 ]; then
    exec sudo /bin/bash "$PWD/install.command"
fi
found=$(bash 'payload/Library/Application Support/hnAudio8DJ/manage.sh' list-conflicts)
if [ -n "$found" ]; then
    echo 'Andere Audio-8-DJ-Treiber gefunden (nur einer kann das Gerät bedienen):'
    echo 'Other Audio 8 DJ drivers found (only one can drive the device):'
    printf '%s\n' "$found" | sed 's/^/  /'
    read -r -p 'Entfernen (mit Sicherung) und fortfahren? / Remove (backed up) and continue? [y/N] ' answer
    case "$answer" in y|Y|j|J) ;; *) echo 'Abgebrochen. / Cancelled.'; exit 1 ;; esac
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
