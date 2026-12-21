#!/usr/bin/env bash
# Host tests of the input system's core (App/Input/Core: PC key table, input hub, joystick
# maths, profiles, controller mapping, script parser). Runs on the Mac, never touches a device.
#
#   tests/input/run.sh            # sources from App/
#   APP_DIR=<other App dir> tests/input/run.sh
set -euo pipefail
cd "$(dirname "$0")/../.."
ROOT="$(pwd)"
APP_DIR="${APP_DIR:-$ROOT/App}"
OUT="$ROOT/build/input-test"
mkdir -p "$OUT"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/winios-input.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

swiftc -O -swift-version 5 -o "$OUT/input-test" "$APP_DIR"/Input/Core/*.swift "$ROOT/tests/input/main.swift"
"$OUT/input-test" "$WORK"
