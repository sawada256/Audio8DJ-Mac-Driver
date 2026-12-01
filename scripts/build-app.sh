#!/bin/bash
# Builds the menu bar app as a Universal, ad-hoc signed bundle (no Xcode project).

set -euo pipefail
cd "$(dirname "$0")/.."

APP='build/hn Audio 8 DJ.app'
rm -rf "$APP" build/app-obj
mkdir -p "$APP/Contents/MacOS" build/app-obj

cp app/Info.plist "$APP/Contents/Info.plist"
mkdir -p "$APP/Contents/Resources"
cp -R app/Resources/*.lproj "$APP/Contents/Resources/"

for arch in arm64 x86_64; do
    swiftc -swift-version 5 -O -target "$arch-apple-macos11" \
        -o "build/app-obj/hnAudio8DJ-$arch" app/Sources/*.swift
done

lipo -create -output "$APP/Contents/MacOS/hnAudio8DJ" build/app-obj/hnAudio8DJ-arm64 build/app-obj/hnAudio8DJ-x86_64
codesign --force --sign - --timestamp=none "$APP"
