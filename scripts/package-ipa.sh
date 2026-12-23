#!/usr/bin/env bash
# Builds Diorama.ipa without a certificate for Sideloadly (Sideloadly does the signing).
set -euo pipefail
cd "$(dirname "$0")/.."

CONFIG="${CONFIG:-Release}"
BUILD="build"
mkdir -p "$BUILD"

command -v xcodegen >/dev/null || { echo "xcodegen missing: brew install xcodegen" >&2; exit 1; }
SPEC=project.yml; [ "${WINIOS_JIT_HELPER:-0}" = 1 ] && SPEC=project-jit-helper.yml   # built-in JIT: off by default
xcodegen generate --quiet --spec "$SPEC"

xcodebuild -project WiniOS.xcodeproj -scheme WiniOS -configuration "$CONFIG" \
  -sdk iphoneos -destination 'generic/platform=iOS' \
  -derivedDataPath "$BUILD/DerivedData" \
  CODE_SIGNING_ALLOWED=NO CODE_SIGNING_REQUIRED=NO CODE_SIGN_IDENTITY="" \
  build > "$BUILD/build.log" 2>&1 || { tail -40 "$BUILD/build.log" >&2; echo "Build failed, full log: $BUILD/build.log" >&2; exit 1; }

APP="$BUILD/DerivedData/Build/Products/$CONFIG-iphoneos/WiniOS.app"
[ -d "$APP" ] || { echo "Build failed: $APP not found" >&2; exit 1; }

# The built-in JIT needs its helper, with the debugger library in it.
HELPER="PlugIns/DioramaJITHelper.appex"
if [ "$SPEC" = project-jit-helper.yml ]; then
  nm "$APP/$HELPER/DioramaJITHelper" 2>/dev/null | grep debug_proxy_connect_rsd > /dev/null || {
    echo "The JIT helper is missing or has no debugger library: run scripts/bootstrap-idevice.sh first" >&2; exit 1; }
else
  rm -rf "$APP/$HELPER"    # left over from an earlier build with it
fi

rm -rf "$BUILD/Payload" "$BUILD/Diorama.ipa"
mkdir -p "$BUILD/Payload"
cp -R "$APP" "$BUILD/Payload/"
# Signed ad hoc (no certificate, no account): this only records which entitlements the app asks for, above all
# increased-memory-limit, so that a sideloader can see them. It signs the app again with the user's Apple ID.
[ ! -d "$BUILD/Payload/WiniOS.app/$HELPER" ] || codesign --force --sign - --entitlements App/JITHelper/JITHelper.entitlements "$BUILD/Payload/WiniOS.app/$HELPER"
codesign --force --sign - --entitlements App/Resources/WiniOS-FreeTeam.entitlements "$BUILD/Payload/WiniOS.app"
(cd "$BUILD" && zip -qry Diorama.ipa Payload)
rm -rf "$BUILD/Payload"
echo "IPA ready: $(pwd)/$BUILD/Diorama.ipa"
