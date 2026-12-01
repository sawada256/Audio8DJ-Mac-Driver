#!/bin/bash
# Shared by the ZIP installer and the pkg scripts. Never disables Gatekeeper.

set -euo pipefail
export PATH=/usr/bin:/bin:/usr/sbin:/sbin

SUPPORT='/Library/Application Support/hnAudio8DJ'
DRIVER='/Library/Audio/Plug-Ins/HAL/hnAudio8DJ.driver'
AGENT='/Library/LaunchAgents/de.hn-worx.a8dj.midid.plist'
BINARY='/usr/local/bin/a8dj-midid'
TOOLS=('/usr/local/bin/a8dj-ctl' '/usr/local/bin/a8dj-loopback')
APP='/Applications/hn Audio 8 DJ.app'
LABEL='de.hn-worx.a8dj.midid'

# Other Audio 8 DJ drivers claim the same USB device; only one may be installed.
# ROOT prefixes every path so tests can run against a fake tree.
ROOT=${ROOT:-}
CONFLICT_LABELS=('com.sawada.audio8dj.midid' 'org.opena8dj.midid')

conflicts() {
    local path
    for path in '/Library/Audio/Plug-Ins/HAL/Audio8DJ.driver' \
                '/Library/LaunchAgents/com.sawada.audio8dj.midid.plist' \
                '/Library/Application Support/Audio8DJ' \
                '/Library/Audio/Plug-Ins/HAL/OpenA8DJ.driver' \
                '/Library/LaunchAgents/org.opena8dj.midid.plist' \
                '/Applications/OpenA8DJ Control Center.app'; do
        [ -e "$ROOT$path" ] && printf '%s\n' "$path"
    done

    # sawada's MIDI agent shares our binary name; it is only foreign next to its plist.
    [ -e "$ROOT/Library/LaunchAgents/com.sawada.audio8dj.midid.plist" ] &&
        [ -e "$ROOT/usr/local/bin/a8dj-midid" ] && echo '/usr/local/bin/a8dj-midid'

    # Older sawada releases installed the agent per user; it would start our binary twice.
    if [ -n "${CONSOLE_HOME:-}" ]; then
        local legacy
        for legacy in "${CONFLICT_LABELS[@]}"; do
            path="$CONSOLE_HOME/Library/LaunchAgents/$legacy.plist"
            [ -e "$ROOT$path" ] && printf '%s\n' "$path"
        done
    fi

    for path in "$ROOT"/usr/local/bin/opena8dj-*; do
        [ -e "$path" ] && printf '%s\n' "${path#"$ROOT"}"
    done
    return 0
}

remove_conflicts() {
    local found
    found=$(conflicts)
    [ -n "$found" ] || return 0
    local backup="$ROOT$SUPPORT/Backups/$(date '+%Y%m%d-%H%M%S')-conflicts-$$"
    mkdir -p "$backup"
    if [ -z "$ROOT" ]; then
        local label
        for label in "${CONFLICT_LABELS[@]}"; do
            [ -n "$CONSOLE_HOME" ] && launchctl bootout "gui/$CONSOLE_UID/$label" 2>/dev/null || true
        done
    fi
    local path
    while IFS= read -r path; do
        mkdir -p "$backup$(dirname "$path")"
        ditto "$ROOT$path" "$backup$path"
    done <<<"$found"
    # OpenA8DJ's own uninstaller also cleans up its receipts and documentation.
    if [ -z "$ROOT" ] && [ -x /usr/local/bin/opena8dj-uninstall ]; then
        /usr/local/bin/opena8dj-uninstall || true
    fi
    while IFS= read -r path; do
        [ -e "$ROOT$path" ] && rm -rf "$ROOT$path"
        echo "removed: $path"
    done <<<"$found"
    echo "backup: $backup"
}

console_account() {
    CONSOLE_USER=$(stat -f '%Su' /dev/console)
    CONSOLE_UID=$(stat -f '%u' /dev/console)
    CONSOLE_HOME=''
    if [ "$CONSOLE_UID" -ge 501 ] && [ "$CONSOLE_USER" != loginwindow ]; then
        CONSOLE_HOME=$(dscl . -read "/Users/$CONSOLE_USER" NFSHomeDirectory | sed 's/^NFSHomeDirectory: //')
    fi
}

stop_agent() {
    if [ -n "$CONSOLE_HOME" ]; then
        launchctl bootout "gui/$CONSOLE_UID/$LABEL" 2>/dev/null || true
    fi
}

prepare() {
    # Back up before replacing anything. Backups survive uninstall.
    local backup="$SUPPORT/Backups/$(date '+%Y%m%d-%H%M%S')-$$"
    mkdir -p "$backup"
    chmod 755 "$SUPPORT" "$SUPPORT/Backups"
    for path in "$DRIVER" "$AGENT" "$BINARY" "${TOOLS[@]}" "$APP"; do
        if [ -e "$path" ]; then
            mkdir -p "$backup$(dirname "$path")"
            ditto "$path" "$backup$path"
        fi
    done
    if [ -n "$CONSOLE_HOME" ]; then
        local legacy="$CONSOLE_HOME/Library/LaunchAgents/$LABEL.plist"
        if [ -f "$legacy" ]; then
            ditto "$legacy" "$backup/legacy-user-agent.plist"
            rm -f "$legacy"
        fi
    fi

    stop_agent
    remove_conflicts
    echo "backup: $backup"
}

activate() {
    chown -R root:wheel "$DRIVER" "$APP"
    chmod -R go-w "$DRIVER" "$APP"
    chown root:wheel "$AGENT" "$BINARY" "${TOOLS[@]}" "$SUPPORT/manage.sh"
    chmod 644 "$AGENT"
    chmod 755 "$BINARY" "${TOOLS[@]}" "$SUPPORT/manage.sh"

    killall coreaudiod 2>/dev/null || true
    if [ -n "$CONSOLE_HOME" ]; then
        stop_agent
        local registered=0 detail=''
        for attempt in {1..10}; do
            if detail=$(launchctl bootstrap "gui/$CONSOLE_UID" "$AGENT" 2>&1); then
                registered=1
                break
            fi
            sleep 0.5
        done
        if [ "$registered" -ne 1 ]; then
            printf '%s\n' "$detail" >&2
            echo 'MIDI could not start; log out and back in.' >&2
        fi
    fi

    echo 'Installed. The audio device appears once the Audio 8 DJ is connected and its firmware is loaded.'
    echo 'The MIDI agent also starts at login.'
}

uninstall() {
    stop_agent
    # Remove only this driver's legacy per-user agent for the console user.
    if [ -n "$CONSOLE_HOME" ]; then
        rm -f "$CONSOLE_HOME/Library/LaunchAgents/$LABEL.plist"
    fi

    rm -rf "$DRIVER" "$APP"
    rm -f "$CONSOLE_HOME/Library/LaunchAgents/de.hn-worx.a8dj.app.plist" 2>/dev/null || true
    rm -f "$AGENT" "$BINARY" "${TOOLS[@]}" "$SUPPORT/manage.sh" "$SUPPORT/README.txt"

    pkgutil --forget de.hn-worx.a8dj.installer >/dev/null 2>&1 || true
    killall coreaudiod 2>/dev/null || true
    echo 'Removed the hn Audio 8 DJ driver, MIDI agent, tools and app.'
    echo 'Latency settings and the Backups folder were kept. Other logged-in users should log out.'
}

case "${1:-}" in
    --dry-run)
        echo "target: $DRIVER"
        echo "target: $BINARY"
        echo "target: $AGENT"
        echo "support files and backups: $SUPPORT"
        echo 'Restarts the audio service and starts the MIDI agent for the logged-in user.'
        conflicts | sed 's/^/removed (conflict): /'
        exit 0 ;;
    list-conflicts)
        [ -n "$ROOT" ] || console_account
        conflicts; exit 0 ;;
    remove-conflicts)
        if [ -n "$ROOT" ]; then remove_conflicts; exit 0; fi ;;
    prepare|activate|uninstall) ;;
    *) echo 'Usage: manage.sh prepare|activate|uninstall|list-conflicts|remove-conflicts|--dry-run' >&2; exit 2 ;;
esac

if [ "$(id -u)" -ne 0 ]; then
    echo 'Administrator privileges are required.' >&2
    exit 1
fi

console_account
"${1//-/_}"
