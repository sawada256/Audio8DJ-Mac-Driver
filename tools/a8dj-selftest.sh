#!/bin/bash
# a8dj-selftest — hardware self-test through loopback cables.
#
# Cabling: MIDI OUT -> MIDI IN, output A (1/2) -> input C (5/6),
#          output B (3/4) -> input D (7/8).
# Checks MIDI without audio, then each audio route (latency, level, dropouts)
# with a MIDI loop while the audio stream runs. Quit other audio apps first,
# and programs that open USB devices (Chrome, UA Connect): they cause dropouts.
#
# Usage: bash tools/a8dj-selftest.sh [seconds per route, default 20]

# No -e: failing checks are counted and reported, not fatal.
set -u

SECONDS_PER_ROUTE=${1:-20}
CTL=${A8DJ_CTL:-a8dj-ctl}
LOOPBACK=${A8DJ_LOOPBACK:-a8dj-loopback}
FAILS=0

pass() { printf 'PASS  %s\n' "$1"; }
fail() { printf 'FAIL  %s\n' "$1"; FAILS=$((FAILS + 1)); }
status() { "$CTL" status | awk -v k="$1" '$1 == k { sub(/^[^ ]+ +/, ""); print }'; }

# MIDI loop; $1 names the situation, $2 the expected streaming state.
midi_check() {
    local lost0 result lost1
    lost0=$(status midiLost)
    result=$("$CTL" midiloop)
    lost1=$(status midiLost)

    if [ "$(status streaming)" != "$2" ]; then
        fail "MIDI $1: streaming is $(status streaming), expected $2"
    elif [ "$result" = "midiloop: 10/10 notes came back" ] && [ "$lost1" = "$lost0" ]; then
        pass "MIDI $1: 10/10"
    else
        fail "MIDI $1: ${result#midiloop: }, lost bytes $((lost1 - lost0))"
    fi
}

# One audio route; $1 label, $2 first output channel, $3 first input channel.
route_check() {
    local log
    log=$(mktemp -t a8dj-selftest)
    "$LOOPBACK" --out "$2" --in "$3" --seconds "$SECONDS_PER_ROUTE" >"$log" 2>&1 &
    local pid=$!

    for _ in $(seq 50); do                     # wait up to 5 s for the stream
        [ "$(status streaming)" = 1 ] && break
        sleep 0.1
    done

    midi_check "during $1" 1

    if ! wait "$pid"; then
        fail "$1: a8dj-loopback failed: $(tail -1 "$log")"
        rm -f "$log"
        return
    fi

    local peak appms disturbed missing overloads resyncs
    peak=$(sed -n 's/^input peak \([-0-9.]*\) dBFS.*/\1/p' "$log")
    appms=$(sed -n 's/.*round trip as seen by apps ~ .* = \([0-9.]*\) ms.*/\1/p' "$log")
    disturbed=$(sed -n 's/.*disturbed blocks: \([0-9]*\).*/\1/p' "$log")
    missing=$(sed -n 's/.*missing blocks \([0-9]*\).*/\1/p' "$log")
    overloads=$(sed -n 's/.*CoreAudio overloads \([0-9]*\).*/\1/p' "$log")
    resyncs=$(( $(status resyncsIn) + $(status resyncsOut) ))   # counters of the session just ended

    if [ -z "$peak" ] || [ -z "$disturbed" ]; then
        fail "$1: could not read the a8dj-loopback output ($log)"
        return
    fi

    # The loopback's lag/correlation figures are unreliable on this device; the
    # app round trip and the driver's resync counters are not.
    if awk -v p="$peak" 'BEGIN { exit !(p > -40) }'; then
        pass "$1: signal ${peak} dBFS, round trip ${appms} ms"
    else
        fail "$1: no signal (peak ${peak} dBFS): check the cable"
    fi

    if [ "$disturbed" = 0 ] && [ "$missing" = 0 ] && [ "$overloads" = 0 ] && [ "$resyncs" = 0 ]; then
        pass "$1: no dropouts"
    else
        fail "$1: dropouts (disturbed ${disturbed}, missing ${missing}, overloads ${overloads}, resyncs ${resyncs})"
    fi

    rm -f "$log"
}

if [ "$(status connected)" != 1 ]; then
    echo "hn Audio 8 DJ not connected"
    exit 1
fi

foreign=$(status foreignClients)
if [ -n "$foreign" ]; then
    echo "$foreign holds the device: its USB requests cause dropouts. Quit it and run again."
    exit 1
fi

midi_check "without audio" 0
route_check "A 1/2 -> C 5/6" 1 5
route_check "B 3/4 -> D 7/8" 3 7

echo
if [ "$FAILS" = 0 ]; then echo "all checks passed"; else echo "$FAILS check(s) failed"; fi
exit $((FAILS > 0))
