#!/bin/sh
# Builds build/TwoDecks.app (menu bar app, ad hoc signed) and build/twodecks (command line).
# BUILD_DIR=somewhere builds to another folder, so a running app is left alone.
set -e
cd "$(dirname "$0")/.."
B="${BUILD_DIR:-build}"
APP="$B/TwoDecks.app"
VERSION=0.0.6
mkdir -p "$APP/Contents/MacOS"
clang -O2 -Wall -Wextra -std=c11 src/engine.c src/cli.c -o "$B/twodecks" \
  -framework CoreAudio -framework CoreMIDI -framework CoreFoundation
clang -O2 -Wall -Wextra -std=c11 -c src/engine.c -o "$B/engine.o"
swiftc -O -swift-version 5 -parse-as-library -import-objc-header src/bridge.h src/App.swift "$B/engine.o" \
  -framework CoreAudio -framework CoreMIDI -framework AVFoundation -o "$APP/Contents/MacOS/TwoDecks"
cat > "$APP/Contents/Info.plist" <<PL
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>CFBundleIdentifier</key><string>audio.offtone.twodecks</string>
  <key>CFBundleName</key><string>TwoDecks</string>
  <key>CFBundleExecutable</key><string>TwoDecks</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>$VERSION</string>
  <key>CFBundleVersion</key><string>$VERSION</string>
  <key>LSMinimumSystemVersion</key><string>13.0</string>
  <key>LSUIElement</key><true/>
  <key>NSMicrophoneUsageDescription</key><string>TwoDecks reads the turntable inputs of your sound card.</string>
</dict></plist>
PL
codesign --force -s - "$APP"
echo "$APP"
echo "$B/twodecks"
