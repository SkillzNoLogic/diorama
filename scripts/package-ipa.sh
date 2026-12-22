#!/usr/bin/env bash
# Builds an unsigned Diorama.ipa for Sideloadly (Sideloadly does the signing).
set -euo pipefail
cd "$(dirname "$0")/.."

CONFIG="${CONFIG:-Release}"
BUILD="build"
mkdir -p "$BUILD"

command -v xcodegen >/dev/null || { echo "xcodegen missing: brew install xcodegen" >&2; exit 1; }
xcodegen generate --quiet

xcodebuild -project WiniOS.xcodeproj -scheme WiniOS -configuration "$CONFIG" \
  -sdk iphoneos -destination 'generic/platform=iOS' \
  -derivedDataPath "$BUILD/DerivedData" \
  CODE_SIGNING_ALLOWED=NO CODE_SIGNING_REQUIRED=NO CODE_SIGN_IDENTITY="" \
  build > "$BUILD/build.log" 2>&1 || { tail -40 "$BUILD/build.log" >&2; echo "Build failed, full log: $BUILD/build.log" >&2; exit 1; }

APP="$BUILD/DerivedData/Build/Products/$CONFIG-iphoneos/WiniOS.app"
[ -d "$APP" ] || { echo "Build failed: $APP not found" >&2; exit 1; }

rm -rf "$BUILD/Payload" "$BUILD/Diorama.ipa"
mkdir -p "$BUILD/Payload"
cp -R "$APP" "$BUILD/Payload/"
(cd "$BUILD" && zip -qry Diorama.ipa Payload)
rm -rf "$BUILD/Payload"
echo "IPA ready: $(pwd)/$BUILD/Diorama.ipa"
