#!/bin/bash
# Builds the driver, the command line tools and the menu bar app into build/.
# Universal (arm64 + x86_64), ad-hoc signed, macOS 11 or later.
#
# Usage: bash scripts/build.sh   (or make build, which also packages)

set -euo pipefail

cd "$(dirname "$0")/.."

sh plugin/build.sh

mkdir -p build/bin

for name in a8dj-midid a8dj-audio a8dj-loopback a8dj-ctl; do
    case "$name" in
        a8dj-midid) frameworks=(-framework CoreAudio -framework CoreMIDI -framework CoreFoundation) ;;
        a8dj-audio) frameworks=(-framework CoreAudio -framework CoreFoundation) ;;
        a8dj-loopback) frameworks=(-framework CoreAudio -framework CoreFoundation -framework Accelerate) ;;
        a8dj-ctl) frameworks=(-framework CoreAudio -framework CoreMIDI -framework CoreFoundation -framework IOKit) ;;
        # Unused: no tools/a8dj.c exists, here or in upstream sawada256 since its
        # first public commit. Probably left from an earlier user-space USB tool.
        a8dj) frameworks=(-framework IOKit -framework CoreFoundation) ;;
    esac
    clang -O2 -Wall -Wextra -Wno-deprecated-declarations \
        -arch arm64 -arch x86_64 -mmacosx-version-min=11.0 -Iplugin \
        -o "build/bin/$name" "tools/$name.c" "${frameworks[@]}"
    codesign --force --sign - --timestamp=none "build/bin/$name"
done

bash scripts/build-app.sh
