#!/usr/bin/env bash
# Package the in-process wineserver test harness (tests/inproc-server/harness.c) as an iOS
# dylib so the app can run it on device (-inproc). Output: build/inproc-device/
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WT="$ROOT/vendor/wine-server-wt"
BUILD="$ROOT/build/wine-ios-probe"
OUT="$ROOT/build/inproc-device"
LIB="$ROOT/build/inproc-server-test/ios/libwineserver_inproc.a"
[ -f "$LIB" ] || "$ROOT/tests/inproc-server/build.sh" ios
mkdir -p "$OUT/nls"
SDK="$(xcrun --sdk iphoneos --show-sdk-path)"
xcrun --sdk iphoneos clang -target arm64-apple-ios27.0 -isysroot "$SDK" -std=gnu23 \
  -I"$WT/server" -I"$BUILD/include" -I"$WT/include" -D__WINESRC__ -DWINE_UNIX_LIB \
  -Dmain=wi_inproc_harness_main -Wall -g -O1 -dynamiclib \
  -install_name @rpath/libinproc_test.dylib \
  "$ROOT/tests/inproc-server/harness.c" "$LIB" -o "$OUT/libinproc_test.dylib"
cp "$WT/nls/l_intl.nls" "$OUT/nls/"
echo "built $OUT/libinproc_test.dylib"
