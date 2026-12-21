#!/usr/bin/env bash
# Mac only proof for docs/m5/multiprocess.md (approach A): can one Unix process hold
# several independent copies of Wine's unix libraries (ntdll.so + win32u.so)?
#   V1: verbatim copies in two directories (same install names)
#   V2: copy 1 with its own install names (@rpath/p1/...)
# Uses the macOS host build in build/wine-host (or WINE_HOST=<build dir>). Writes to build/mp-dyld.
set -euo pipefail
cd "$(dirname "$0")/../.."
ROOT="$(pwd)"
HOST="${WINE_HOST:-$ROOT/build/wine-host}/dlls"
OUT="$ROOT/build/mp-dyld"
mkdir -p "$OUT"
clang -O1 -o "$OUT/mp_dyld_test" "$ROOT/tests/mp-dyld/mp_dyld_test.c"
# offset of "static int nb_threads = 1" (dlls/ntdll/unix/thread.c) in this ntdll.so (__TEXT at 0)
OFF=0x$(nm "$HOST/ntdll/ntdll.so" | awk '$3 == "_nb_threads" { print $1 }')
cd "$OUT"
rm -rf plain renamed
for v in plain renamed; do
  for p in p0 p1; do mkdir -p $v/$p; cp "$HOST/ntdll/ntdll.so" "$HOST/win32u/win32u.so" $v/$p/; done
done
install_name_tool -id @rpath/p1/ntdll.so renamed/p1/ntdll.so 2>/dev/null
install_name_tool -id @rpath/p1/win32u.so -change @rpath/ntdll.so @rpath/p1/ntdll.so \
  -add_rpath @loader_path/.. renamed/p1/win32u.so 2>/dev/null
codesign -f -s - renamed/p1/*.so 2>/dev/null
echo "=== V1 plain copies (same install names)"
./mp_dyld_test "$OFF" plain/p0/ntdll.so plain/p0/win32u.so plain/p1/ntdll.so plain/p1/win32u.so
echo "=== V2 copy 1 renamed (install names @rpath/p1/...)"
./mp_dyld_test "$OFF" renamed/p0/ntdll.so renamed/p0/win32u.so renamed/p1/ntdll.so renamed/p1/win32u.so
