#!/usr/bin/env bash
# Host tests of the built-in JIT helper: the debugger loop against a fake debugserver, and the
# on-device pairing against a fake iPhone (over loopback). Mac only: no phone, no real debugger.
set -euo pipefail
cd "$(dirname "$0")/../.."
OUT=build/jit-helper-test; mkdir -p "$OUT"
swiftc -swift-version 5 -o "$OUT/loop" App/JITHelper/DebugLoop.swift tests/jit-helper/main.swift
"$OUT/loop"
if [ -d tests/jit-helper/pairing ]; then
  swiftc -O -swift-version 5 -o "$OUT/pairing" App/JIT/Pairing/*.swift App/JIT/PairingRecord.swift tests/jit-helper/pairing/main.swift
  "$OUT/pairing" "$PWD/tests/jit-helper/pairing"
fi
