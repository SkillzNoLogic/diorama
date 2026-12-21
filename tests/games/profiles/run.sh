#!/usr/bin/env bash
# Host test of the per-program Box64 settings (App/Models/PerformanceProfile.swift). Mac only.
#   tests/games/profiles/run.sh
set -euo pipefail
cd "$(dirname "$0")/../../.."
ROOT="$(pwd)"
OUT="$ROOT/build/perf-profile-test"
mkdir -p "$OUT"
swiftc -O -swift-version 5 -o "$OUT/perf-profile-test" "$ROOT/App/Models/PerformanceProfile.swift" "$ROOT/tests/games/profiles/main.swift"
"$OUT/perf-profile-test" "$ROOT/vendor/box64/src/include/env.h"
