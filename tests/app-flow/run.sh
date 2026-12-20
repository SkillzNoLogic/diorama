#!/usr/bin/env bash
# Host test of the app's import / zip / run-record / on-screen keyboard logic (the files under App/Models that
# need nothing but Foundation and zlib). Runs on the Mac, never touches a device.
#
#   tests/app-flow/run.sh            # sources from App/
#   APP_DIR=<other App dir> tests/app-flow/run.sh
#
# Uses build/apps/npp-dl/npp.zip and build/apps/npp (Notepad++ portable, not in git) when
# they exist; those checks are skipped otherwise.
set -euo pipefail
cd "$(dirname "$0")/../.."
ROOT="$(pwd)"
APP_DIR="${APP_DIR:-$ROOT/App}"
OUT="$ROOT/build/app-flow-test"
mkdir -p "$OUT"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/winios-app-flow.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

python3 -I "$ROOT/tests/app-flow/make-zips.py" "$WORK/zips"

swiftc -O -swift-version 5 -o "$OUT/app-flow-test" \
  "$APP_DIR/Models/Bottle.swift" "$APP_DIR/Models/PEInfo.swift" "$APP_DIR/Models/ZipReader.swift" \
  "$APP_DIR/Models/ProgramImporter.swift" "$APP_DIR/Models/RunRecord.swift" \
  "$APP_DIR/Models/KeyboardInput.swift" \
  "$ROOT/tests/app-flow/main.swift"

"$OUT/app-flow-test" "$WORK" "$ROOT"
