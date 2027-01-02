#!/bin/sh
# Puts what build.sh made on a Mac into an app: tools/release/macos.sh VERSION. Leaves dist/bludcord.app.
# It is signed for this machine only (“ad hoc”): others have to allow it once.
set -eu
cd "$(dirname "$0")/../.."
app=dist/bludcord.app/Contents
rm -rf dist/bludcord.app
mkdir -p "$app/MacOS" "$app/Resources" "$app/Frameworks"
cp build/bludcord build/bludcord-av "$app/MacOS/"
cp build/libdave.dylib "$app/Frameworks/"
[ ! -f build/bludcord-sticker ] || cp build/bludcord-sticker "$app/MacOS/"
cp -R assets/fonts "$app/Resources/fonts"
cp -R build/licenses "$app/Resources/licenses"
cp assets/icon/bludcord.icns "$app/Resources/"
cat > "$app/Info.plist" <<P
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>CFBundleIdentifier</key><string>org.bludcord.bludcord</string>
  <key>CFBundleName</key><string>bludcord</string>
  <key>CFBundleExecutable</key><string>bludcord</string>
  <key>CFBundleIconFile</key><string>bludcord</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>$1</string>
  <key>CFBundleVersion</key><string>$1</string>
  <key>LSMinimumSystemVersion</key><string>15.0</string>
  <key>LSApplicationCategoryType</key><string>public.app-category.social-networking</string>
  <key>NSHighResolutionCapable</key><true/>
  <key>NSMicrophoneUsageDescription</key><string>Use your microphone in calls and voice messages.</string>
  <key>NSCameraUsageDescription</key><string>Share your camera in a call when you turn on video.</string>
  <key>NSCameraUseContinuityCameraDeviceType</key><true/>
  <key>NSAudioCaptureUsageDescription</key><string>Include sound from the screen or app you choose to share.</string>
</dict></plist>
P
codesign --force --sign - "$app/Frameworks/libdave.dylib"
codesign --force --sign - "$app/MacOS/bludcord-av"
[ ! -f "$app/MacOS/bludcord-sticker" ] || codesign --force --sign - "$app/MacOS/bludcord-sticker"
codesign --force --sign - dist/bludcord.app
codesign --verify --strict dist/bludcord.app
