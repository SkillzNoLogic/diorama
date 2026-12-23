#!/usr/bin/env bash
# Build + install WiniOS on a USB device signed with a (free) Personal Team.
#   scripts/device-build.sh <udid> <team-id>
set -euo pipefail
cd "$(dirname "$0")/.."
DEV="$1"; TEAM="$2"
mkdir -p build
SPEC=project.yml; [ "${WINIOS_JIT_HELPER:-0}" = 1 ] && SPEC=project-jit-helper.yml   # built-in JIT: off by default
xcodegen generate --quiet --spec "$SPEC"
xcodebuild -project WiniOS.xcodeproj -scheme WiniOS -configuration Debug \
  -destination "id=$DEV" -derivedDataPath build/DeviceData \
  -allowProvisioningUpdates DEVELOPMENT_TEAM="$TEAM" CODE_SIGN_STYLE=Automatic \
  WINIOS_ENTITLEMENTS=App/Resources/WiniOS-FreeTeam.entitlements \
  WINIOS_BUNDLE_ID="dev.winios.app.$TEAM" build > build/device.log 2>&1 \
  || { grep -E "error:" build/device.log | sort -u >&2; exit 1; }
xcrun devicectl device install app --device "$DEV" build/DeviceData/Build/Products/Debug-iphoneos/WiniOS.app >/dev/null
echo "installed dev.winios.app.$TEAM"
