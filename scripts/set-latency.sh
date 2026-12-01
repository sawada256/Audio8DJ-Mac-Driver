#!/bin/bash
# Switches the Audio 8 DJ driver between its latency profiles.
#
#   ./set-latency.sh safe | mid | low | fast | show [--restart]
#
# The driver re-reads the profile whenever no app is using the device, so a
# change applies as soon as playback and recording stop -- no coreaudiod
# restart. --restart forces one (needed only for drivers older than that).
set -euo pipefail

CONF=/Users/Shared/audio8dj.conf

usage() {
    cat <<'EOF'
Usage: bash set-latency.sh [safe|mid|low|fast|show] [--restart]

safe : 2 ms x 4 transfers, largest USB queue, most tolerant
mid  : 2 ms x 3, intermediate queue
low  : 1 ms x 4, smaller queue (default)
fast : 1 ms x 3, 0.5 ms input slack; resynced on an M3 Pro / macOS 15
show : show configuration, live status and the event log tail

The profile applies once every app has stopped using the device.
--restart restarts coreaudiod to apply it at once (all audio stops briefly).
The DAW buffer size is separate. Go back to low or safe if you hear dropouts.

Measured on an M3 Pro / macOS 15 (48 kHz, buffer 64, 5 minutes, Chrome and
UA Connect quit): low 9.6 ms round trip, no resync; fast 8.2 ms, ~100
resyncs. Upstream measured fast clean on its Mac (6.7 ms at buffer 32).
EOF
}

# Replace the profile lines only; measured hardware latencies
# (hw_latency_in_us / hw_latency_out_us) and comments stay as they were.
write_profile() {
    local tmp
    tmp=$(mktemp)
    if [ -f "$CONF" ]; then
        grep -v -E '^[[:space:]]*(preset|uframes|nbuf|in_margin_us|out_margin_us)[[:space:]]*=|^# profile:' \
            "$CONF" > "$tmp" || true
    fi
    echo "# profile: $1" >> "$tmp"
    case "$1" in
    # Spelled out rather than preset=fast so drivers that predate the preset
    # name still apply it.
    fast) printf 'uframes=8\nnbuf=3\nin_margin_us=500\n' >> "$tmp" ;;
    *)    echo "preset=$1" >> "$tmp" ;;
    esac
    cat "$tmp" > "$CONF"
    rm -f "$tmp"
}

case "${1:-}" in
safe|mid|low|fast) write_profile "$1" ;;
show)
    if [ -f "$CONF" ]; then
        echo "config file $CONF:"
        cat "$CONF"
    else
        echo "no config file: the driver runs its default, low"
    fi
    echo
    echo "live status (/tmp/a8dj-status.txt):"
    [ -f /tmp/a8dj-status.txt ] && cat /tmp/a8dj-status.txt || echo "  (not running)"
    echo
    echo "event log tail (/tmp/a8dj-events.log):"
    [ -f /tmp/a8dj-events.log ] && tail -n 20 /tmp/a8dj-events.log || echo "  (none)"
    exit 0
    ;;
*) usage; exit 1 ;;
esac

chmod 666 "$CONF" 2>/dev/null || true
echo "wrote $1 to $CONF."
if [ "${2:-}" = --restart ]; then
    echo "restarting coreaudiod (needs sudo)..."
    sudo killall coreaudiod
    echo "done. Re-select the device before playing."
else
    echo "applies once every app using hn Audio 8 DJ has stopped (no coreaudiod restart needed)."
fi
