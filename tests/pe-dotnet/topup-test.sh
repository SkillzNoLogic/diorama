#!/usr/bin/env bash
# Host test of the app's launch-time .NET top-up (App/Runtime/wi_wine.c refresh_mono), on the Mac:
# the real C function, compiled for macOS, run against a copy of the prefix template (= a bottle
# made before .NET was added) with a fake app bundle whose wine/share/wine/mono is a staged one.
# Then the console test program runs in that bottle on the Mac host Wine, the way the app would
# run it (Mono only through the link, keys and files only from the top-up).
#
#   tests/pe-dotnet/topup-test.sh [<staged runtime>]   (default build/wine-runtime-dotnet;
#        WINE_RUNTIME=<dir> scripts/stage-all.sh --x64 --apps --dotnet stages one)
# Environment: WINE_HOST (default build/wine-host-dotnet, else build/wine-host-display), BOX64_DYNAREC.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${HERE}/../.." && pwd)"
RT="${1:-${ROOT}/build/wine-runtime-dotnet}"
MONO_DIR="${RT}/wine/share/wine/mono"
WORK="${ROOT}/build/dotnet-topup"
TEMPLATE="${PREFIX_TEMPLATE:-${ROOT}/build/prefix-template}"
CLONE="${WINE_HOST:-${ROOT}/build/wine-host-dotnet}"
[[ -x "${CLONE}/wine" ]] || CLONE="${ROOT}/build/wine-host-display"
BOX64EC="${ROOT}/build/box64-host-perf/arm64ec/box64ec.dll"
[[ -f "${MONO_DIR}/prefix/system.reg.add" ]] || { echo "error: no staged Wine Mono in ${RT}" >&2; exit 1; }
fail() { echo "FAIL: $*" >&2; exit 1; }

rm -rf "${WORK}"; mkdir -p "${WORK}/bundle/wine/share/wine" "${WORK}/home"
ln -s "${MONO_DIR}" "${WORK}/bundle/wine/share/wine/mono"
cat > "${WORK}/topup.c" <<'EOF'
#include "wi_wine.c"
int main(int argc, char **argv) { refresh_mono(argv[1]); return 0; }
EOF
# the rest of the launcher (JIT, signed code, display) is not used: empty stand-ins
xcrun clang -w -c -I"${ROOT}/App/Runtime" -o "${WORK}/topup.o" "${WORK}/topup.c"
nm -u "${WORK}/topup.o" | sed -n 's/^_\(wi_[a-z_]*\)$/void \1(void) {}/p' > "${WORK}/stubs.c"
xcrun clang -w -o "${WORK}/bundle/topup" "${WORK}/topup.o" "${WORK}/stubs.c"

P="${WORK}/prefix"
cp -Rc "${TEMPLATE}" "${P}"
grep -q 'NET Framework Setup' "${P}/system.reg" && echo "note: the template already has the .NET keys (built with them)"
"${WORK}/bundle/topup" "${P}" 2>&1 | sed 's/^/  1st launch: /'
"${WORK}/bundle/topup" "${P}" 2>&1 | sed 's/^/  2nd launch: /'
link="$(readlink "${P}/drive_c/windows/mono/mono-2.0")"
[[ "${link}" == "${WORK}/bundle/wine/share/wine/mono/wine-mono-"* ]] || fail "link is '${link}'"
n=$(grep -c '^\[Software\\\\Microsoft\\\\NET Framework Setup\\\\NDP\\\\v4\\\\Full\]' "${P}/system.reg")
[[ ${n} -eq 1 ]] || fail "NDP\\v4\\Full appears ${n} times in system.reg"
[[ -f "${P}/drive_c/windows/Microsoft.NET/Framework64/v4.0.30319/fusion.dll" ]] || fail "no Framework64 fusion.dll"
# a moved bundle (app reinstalled): the link follows
mv "${WORK}/bundle" "${WORK}/bundle2"
"${WORK}/bundle2/topup" "${P}" 2>&1 | sed 's/^/  after reinstall: /'
[[ "$(readlink "${P}/drive_c/windows/mono/mono-2.0")" == "${WORK}/bundle2/"* ]] || fail "link not updated"
echo "ok: link, registry keys once, Microsoft.NET files"

# run the console test in that bottle (as an app-made bottle: program under C:\Programs)
cp "${BOX64EC}" "${P}/drive_c/windows/system32/box64ec.dll"
mkdir -p "${P}/drive_c/Programs/dotnet"; cp "${HERE}/build/dnhello-x64.exe" "${P}/drive_c/Programs/dotnet/"
export WINEPREFIX="${P}" HOME="${WORK}/home" USER=winios WINEDEBUG="${WINEDEBUG:-err+all,fixme-all}"
export WINEDLLOVERRIDES="wineboot.exe,winemenubuilder.exe=d;winemac.drv=d"; unset DISPLAY
S="${CLONE}/server/wineserver"; trap '"${S}" -k 2>/dev/null || true' EXIT
(cd "${P}/drive_c" && perl -e 'alarm 300; exec @ARGV' "${CLONE}/wine" 'C:\Programs\dotnet\dnhello-x64.exe') > "${WORK}/dnhello.log" 2>&1 || true
"${S}" -k 2>/dev/null || true; "${S}" -w 2>/dev/null || true
grep -a '^\[dotnet\] ok' "${WORK}/dnhello.log" >/dev/null || { tail -20 "${WORK}/dnhello.log"; fail "dnhello-x64 in the topped-up bottle"; }
grep -a 'LoadLibraryShim' "${WORK}/dnhello.log" && fail "mscoree still misses the .NET keys"
echo "ok: dnhello-x64.exe ran in the topped-up bottle ($(grep -a 'start:' "${WORK}/dnhello.log" | sed 's/.*start: //'))"
