#!/bin/bash
# Builds tests/pe-runtimes/build/rtcheck-x86_64.exe and rtcheck-aarch64.exe with vendor/llvm-mingw.
set -euo pipefail
cd "$(dirname "$0")"
BIN=../../vendor/llvm-mingw/bin
mkdir -p build
"$BIN/x86_64-w64-mingw32-clang" -O1 -o build/rtcheck-x86_64.exe rtcheck.c
"$BIN/aarch64-w64-mingw32-clang" -O1 -o build/rtcheck-aarch64.exe rtcheck.c
ls -la build/*.exe | awk '{print $5, $9}'
