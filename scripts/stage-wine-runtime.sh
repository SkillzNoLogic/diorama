#!/usr/bin/env bash
# Collects what the app needs from the iOS Wine build into build/wine-runtime/, which
# project.yml bundles (every entry optional: the app builds without it).
#
#   scripts/stage-wine-runtime.sh [--no-strip] [--min-nls] [--dlls "a.dll b.dll"] [--x64]
#                                 [--no-prefix-template] [--gui]
#
#   --gui: also stage what a windowed program needs (docs/m3/display-driver.md): win32u.so and
#          the UIKit display driver wineuikit.so (unix side, signed dylibs next to ntdll.so),
#          the PE side of user32/gdi32/win32u/wineuikit.drv and their imports ($GUI_DLLS), and
#          the GUI test programs (tests/pe-hello hello-gui-*.exe, tests/pe-gui).
#
#   --x64: also stage x86-64 emulation: Box64's box64ec.dll ($BOX64EC, default
#          vendor/box64-build-ios/arm64ec/box64ec.dll) as aarch64-windows/xtajit64.dll (the
#          ARM64EC emulator DLL Wine loads), plus tests/hello-x86_64.exe and hello-arm64ec.exe.
#   --no-prefix-template: don't bundle build/prefix-template even if it exists.
#
# Layout (mirrors an installed Wine, because ntdll.so derives every other path from its
# own location: dll_dir = dirname(ntdll.so) minus "/aarch64-unix", data_dir =
# dll_dir/../../share/wine; see dlls/ntdll/unix/loader.c init_paths()):
#
#   build/wine-runtime/
#     wine/lib/wine/aarch64-unix/ntdll.so        unix modules (signed dylibs in the app)
#     wine/lib/wine/aarch64-windows/*.dll        PE DLLs (ARM64X: aarch64 + arm64ec)
#     wine/share/wine/nls/*.nls                  NLS tables (ntdll + server)
#     Frameworks/libwineserver_inproc.dylib      in-process wineserver (dlopen'ed)
#     include/wineserver_inproc.h
#     tests/hello-aarch64.exe                    tests/pe-hello build
#     prefix-template/                           copy of build/prefix-template (agent B), if any
#     MANIFEST.txt                               sizes + provenance
#
# Sources:
#   Wine build: $WINE_BUILD (default build/wine-ios). ntdll.so there must have the
#   in-process server client (winios/m2-merge or later). If it does not (the tree was
#   built from winios/ios-build), ntdll.so is rebuilt here from $NTDLL_BRANCH
#   (default HEAD, i.e. what scripts/build-wine-ios.sh builds; normally winios/m3) of
#   vendor/wine, exported with `git archive` (vendor/ is never modified), reusing the build
#   tree's config + generated headers. The same ref is what the app's copies of the
#   interface headers are compared with.
#
# Normally run through scripts/stage-all.sh, which also stages the fonts and the signed code.
#   Server: build/inproc-server-test/ios/libwineserver_inproc.a (tests/inproc-server/build.sh ios).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WB="${WINE_BUILD:-$ROOT/build/wine-ios}"
OUT="${WINE_RUNTIME:-$ROOT/build/wine-runtime}"   # WINE_RUNTIME: stage somewhere else, e.g. to inspect
NTDLL_BRANCH="${NTDLL_BRANCH:-HEAD}"
STRIP=1; ALL_NLS=1; X64=0; PREFIX_TEMPLATE=1; GUI=0; APPS=0
# PE modules for a windowed program: user32's import closure, plus what user32/win32u load
# on demand for a plain window or MessageBox (see +loaddll in a device run).
GUI_DLLS="${GUI_DLLS:-user32.dll gdi32.dll win32u.dll advapi32.dll sechost.dll msvcrt.dll imm32.dll version.dll uxtheme.dll ole32.dll combase.dll rpcrt4.dll coml2.dll wineuikit.drv}"
# Unix modules that go with them (signed by the "Bundle Wine runtime" build phase).
GUI_UNIXLIBS="${GUI_UNIXLIBS:-win32u.so wineuikit.so}"
# Box64: the -O3 + ThinLTO build when it exists (docs/perf/results.md: +19 % interpreted on the
# device, dynarec unchanged), else the plain build of scripts/build-box64-ios.sh.
# fastest build that exists: -O3 + ThinLTO tuned for A12 and newer (the oldest chip iOS 26 runs on), then
# the untuned -O3 + ThinLTO one (docs/perf/results.md)
for BOX64EC_LTO in "$ROOT/build/box64-ios-perf-lto-a12/arm64ec/box64ec.dll" \
                   "$ROOT/build/box64-ios-perf-lto/arm64ec/box64ec.dll"; do
  if [ -z "${BOX64EC:-}" ] && [ -f "$BOX64EC_LTO" ]; then BOX64EC="$BOX64EC_LTO"; fi
done
BOX64EC="${BOX64EC:-$ROOT/vendor/box64-build-ios/arm64ec/box64ec.dll}"
# Minimal set for an ARM64 console hello.exe (transitive imports + what ntdll loads
# itself): ntdll + apisetschema (loaded by ntdll.so), kernel32 + kernelbase (process
# init), ucrtbase (api-ms-win-crt-* via apisetschema). Extend as +loaddll shows more.
DLLS="ntdll.dll apisetschema.dll kernel32.dll kernelbase.dll ucrtbase.dll"
while [ $# -gt 0 ]; do
  case "$1" in
    --no-strip) STRIP=0 ;;
    --min-nls) ALL_NLS=0 ;;
    --all-nls) ALL_NLS=1 ;;
    --dlls) DLLS="$DLLS $2"; shift ;;
    --x64) X64=1 ;;
    --gui) GUI=1 ;;
    --apps) GUI=1; APPS=1 ;;
    --no-prefix-template) PREFIX_TEMPLATE=0 ;;
    *) echo "unknown option $1" >&2; exit 2 ;;
  esac
  shift
done

LLVM="$ROOT/vendor/llvm-mingw/bin"
SDK="$(xcrun --sdk iphoneos --show-sdk-path)"
CC=(xcrun --sdk iphoneos clang -target arm64-apple-ios27.0 -isysroot "$SDK")
[ -d "$WB/dlls/ntdll" ] || { echo "no Wine build at $WB (scripts/build-wine-ios.sh)" >&2; exit 1; }

rm -rf "$OUT"
mkdir -p "$OUT/wine/lib/wine/aarch64-unix" "$OUT/wine/lib/wine/aarch64-windows" \
         "$OUT/wine/share/wine/nls" "$OUT/Frameworks" "$OUT/include" "$OUT/tests"
MAN="$OUT/MANIFEST.txt"
echo "# WiniOS Wine runtime, staged $(date '+%Y-%m-%d %H:%M:%S') from $WB" > "$MAN"

# ---- ntdll.so ---------------------------------------------------------------------
has_inproc() { grep -aq "must be started by the host application" "$1"; }
NTDLL_SO="$WB/dlls/ntdll/ntdll.so"
if has_inproc "$NTDLL_SO"; then
  echo "ntdll.so: from $WB (has the in-process server client)" | tee -a "$MAN"
else
  NB="$ROOT/build/ntdll-inproc"
  SRC="$NB/src"
  REV=$(git -C "$ROOT/vendor/wine" rev-parse --short "$NTDLL_BRANCH")
  echo "ntdll.so: $WB copy lacks the in-process client; rebuilding from vendor/wine $NTDLL_BRANCH ($REV)" | tee -a "$MAN"
  if [ "$(cat "$NB/rev" 2>/dev/null)" != "$REV" ] || [ ! -f "$NB/ntdll.so" ]; then
    rm -rf "$NB"; mkdir -p "$SRC" "$NB/obj"
    git -C "$ROOT/vendor/wine" archive "$NTDLL_BRANCH" dlls/ntdll include | tar -x -C "$SRC"
    python3 -I - "$WB" "$ROOT/vendor/wine" "$SRC" "$NB/obj" > "$NB/compile.sh" <<'PY'
import json, shlex, sys
wb, vsrc, src, obj = sys.argv[1:]
# compile_commands.json keeps make variables unexpanded (-DDATADIR=\"${datadir}\"):
# resolve the install-dir ones from the Makefile, or ntdll looks for ".../${datadir}/wine/nls".
mk = {}
for line in open(f"{wb}/Makefile"):
    for v in ("prefix", "exec_prefix", "bindir", "libdir", "datadir", "datarootdir", "system_dllpath"):
        if line.startswith(v + " ="):
            mk[v] = line.split("=", 1)[1].strip()
def expand(t):
    for _ in range(5):
        for k, v in mk.items():
            t = t.replace("${%s}" % k, v)
    return t
for c in json.load(open(f"{wb}/compile_commands.json")):
    if "/dlls/ntdll/unix/" not in c["file"]: continue
    args = shlex.split(expand(c["command"]))
    o = args.index("-o")
    name = c["file"].rsplit("/", 1)[1]
    args[o + 1] = f"{obj}/{name[:-2]}.o"
    out = []
    for a in args:
        if a == c["file"]:
            a = c["file"].replace(vsrc, src) if name != "version.c" else f"{wb}/dlls/ntdll/unix/version.c"
        elif a.startswith("-I") and not a.startswith("-I/"):
            a = f"-I{wb}/{a[2:]}"            # build-tree generated headers (config.h, ...)
        elif a.startswith("-I" + vsrc):
            a = "-I" + src + a[2 + len(vsrc):]
        out.append(a)
    print(" ".join(shlex.quote(a) for a in out) + " &")
    last = (out, f"{obj}/{name[:-2]}.o", src + c["file"][len(vsrc):])
# version.c is generated in the build tree and not in compile_commands.json
out, o, f = last
out = [f"{obj}/version.o" if a == o else f"{wb}/dlls/ntdll/unix/version.c" if a == f else a for a in out]
print(" ".join(shlex.quote(a) for a in out) + " &")
print("wait")
PY
    (cd "$WB" && bash "$NB/compile.sh")
    "${CC[@]}" -o "$NB/ntdll.so" -dynamiclib -install_name @rpath/ntdll.so -Wl,-rpath,@loader_path/ \
      "$NB"/obj/*.o -framework CoreFoundation
    echo "$REV" > "$NB/rev"
  fi
  NTDLL_SO="$NB/ntdll.so"
  has_inproc "$NTDLL_SO" || { echo "rebuilt ntdll.so still lacks the in-process client" >&2; exit 1; }
fi
cp "$NTDLL_SO" "$OUT/wine/lib/wine/aarch64-unix/ntdll.so"
# Agent A's host-hooks export (docs/m2/ntdll-host-hooks.md), if this ntdll has it.
if nm -gU "$NTDLL_SO" 2>/dev/null | grep -q __wine_winios_set_host_hooks; then
  echo "ntdll.so: exports __wine_winios_set_host_hooks" | tee -a "$MAN"
else
  echo "ntdll.so: no __wine_winios_set_host_hooks (launch runs without JIT hooks)" | tee -a "$MAN"
fi

# ---- GUI unix modules (win32u.so, wineuikit.so) ---------------------------------------------
if [ $GUI = 1 ]; then
  DLLS="$DLLS $GUI_DLLS"
  for so in $GUI_UNIXLIBS; do
    p=$(ls "$WB"/dlls/*/"$so" 2>/dev/null | head -1)
    [ -n "$p" ] || { echo "--gui: missing unix module $so in $WB (scripts/build-wine-ios.sh)" >&2; exit 1; }
    cp "$p" "$OUT/wine/lib/wine/aarch64-unix/$so"
    echo "gui: $so from ${p#$ROOT/}" | tee -a "$MAN"
  done
fi

# ---- desktop application set (--apps): scripts/dll-sets/apps.txt + their unix modules -------
if [ $APPS = 1 ]; then
  APP_DLLS=$(cat "$ROOT/scripts/dll-sets/apps.txt" "$ROOT/scripts/dll-sets/accessories.txt" "$ROOT/scripts/dll-sets/runtimes.txt" "$ROOT/scripts/dll-sets/dotnet.txt" "$ROOT/scripts/dll-sets/input.txt" "$ROOT/scripts/dll-sets/steam.txt" | grep -v '^#' | tr '\n' ' ')
  grep -qs MoltenVK "$WB/include/config.h" && APP_DLLS="$APP_DLLS $(grep -v '^#' "$ROOT/scripts/dll-sets/graphics.txt" | tr '\n' ' ')"   # Vulkan builds only (docs/m4/graphics.md)
  if [ -f "$WB/dlls/winecoreaudio.drv/winecoreaudio.so" ]; then APP_DLLS="$APP_DLLS $(grep -v '^#' "$ROOT/scripts/dll-sets/audio.txt" | tr '\n' ' ')"; cp "$WB/dlls/winecoreaudio.drv/winecoreaudio.so" "$OUT/wine/lib/wine/aarch64-unix/"; echo "apps: winecoreaudio.so + audio.txt (sound builds only, docs/m4/audio.md)" | tee -a "$MAN"; cp "$ROOT"/tests/pe-audio/build/*.exe "$OUT/tests/" 2>/dev/null || true; [ -f "$ROOT/build/audio-test/openal-soft/arm64ec/OpenAL32.dll" ] && cp "$ROOT/build/audio-test/openal-soft/arm64ec/OpenAL32.dll" "$OUT/wine/lib/wine/aarch64-windows/openal32.dll"; fi
  DLLS="$DLLS $APP_DLLS"
  for d in $APP_DLLS; do
    b="${d%.*}"
    for p in "$WB/dlls/$b/$b.so" "$WB/dlls/$d/$b.so"; do
      [ -f "$p" ] || continue
      [ -f "$OUT/wine/lib/wine/aarch64-unix/$b.so" ] || { cp "$p" "$OUT/wine/lib/wine/aarch64-unix/$b.so"; echo "apps: $b.so" | tee -a "$MAN"; }
    done
  done
  # nsi.dll calls the driver's unix library itself: there is no winedevice.exe (network tables, adapter lists)
  cp "$WB/dlls/nsiproxy.sys/nsiproxy.so" "$OUT/wine/lib/wine/aarch64-unix/"; echo "apps: nsiproxy.so" | tee -a "$MAN"
  DLLS=$(printf '%s\n' $DLLS | awk '!seen[$0]++' | tr '\n' ' ')
fi

# ---- PE DLLs -------------------------------------------------------------------------
find_pe() {
  local n="$1" b="${1%.*}"
  for d in "$WB/dlls/$b/aarch64-windows/$n" "$WB/programs/$b/aarch64-windows/$n" \
           "$WB/dlls/$n/aarch64-windows/$n"; do
    [ -f "$d" ] && { echo "$d"; return; }
  done
}
for d in $DLLS; do
  p=$(find_pe "$d")
  [ -n "$p" ] || { echo "missing PE module $d" >&2; exit 1; }
  dst="$OUT/wine/lib/wine/aarch64-windows/$d"
  if [ $STRIP = 1 ]; then "$LLVM/llvm-strip" --strip-debug -o "$dst" "$p"; else cp "$p" "$dst"; fi
done

# ---- NLS ------------------------------------------------------------------------------
if [ $ALL_NLS = 1 ]; then
  cp -L "$WB"/nls/*.nls "$OUT/wine/share/wine/nls/"
else
  for n in locale.nls l_intl.nls sortdefault.nls normnfc.nls normnfd.nls c_1252.nls c_437.nls c_850.nls; do
    cp -L "$WB/nls/$n" "$OUT/wine/share/wine/nls/"
  done
fi

# ---- root certificates (docs/m5/root-certificates.md) --------------------------------------
# crypt32.so on iOS (patches/wine/apps/0031) reads <data dir>/ca-certificates.crt into the
# Windows ROOT store of every prefix; a newer file here updates existing bottles.
CA_BUNDLE="${CA_BUNDLE:-$(ls "$ROOT"/scripts/root-certs/cacert-*.pem | sort | tail -1)}"
cp "$CA_BUNDLE" "$OUT/wine/share/wine/ca-certificates.crt"

# ---- in-process wineserver -------------------------------------------------------------
LIB="${INPROC_SERVER_LIB:-$ROOT/build/inproc-server-test/ios/libwineserver_inproc.a}"
[ -f "$LIB" ] || "$ROOT/tests/inproc-server/build.sh" ios
"${CC[@]}" -dynamiclib -install_name @rpath/libwineserver_inproc.dylib \
  -fvisibility=hidden "$ROOT/shared/slots/mp_slot_zone.c" \
  -Wl,-all_load "$LIB" -o "$OUT/Frameworks/libwineserver_inproc.dylib"   # (its memory goes when it is unloaded)
git -C "$ROOT/vendor/wine" show "$NTDLL_BRANCH:server/wineserver_inproc.h" > "$OUT/include/wineserver_inproc.h"
echo "server: $LIB -> libwineserver_inproc.dylib" >> "$MAN"
# Host-hooks header (agent A, docs/m2/ntdll-host-hooks.md). The app compiles against its own
# copy, App/Runtime/winios_host.h; warn when it drifts.
if git -C "$ROOT/vendor/wine" cat-file -e "$NTDLL_BRANCH:include/wine/winios_host.h" 2>/dev/null; then
  git -C "$ROOT/vendor/wine" show "$NTDLL_BRANCH:include/wine/winios_host.h" > "$OUT/include/winios_host.h"
  tail -n +3 "$ROOT/App/Runtime/winios_host.h" | cmp -s - "$OUT/include/winios_host.h" \
    || echo "WARNING: App/Runtime/winios_host.h differs from $NTDLL_BRANCH's include/wine/winios_host.h" | tee -a "$MAN"
fi

if [ $GUI = 1 ]; then
  # Display driver <-> app interface (docs/m3/display-driver.md); the app has its own copy. Compared with
  # the committed header of the tree $WB was built from (its Makefile's srcdir). An older header there is
  # fine if the app's copy only adds lines to it (the host table grows at its end, docs/m4/graphics.md).
  WSRC=$(sed -n 's/^srcdir = //p' "$WB/Makefile" 2>/dev/null | head -1); [ -d "${WSRC:-}" ] || WSRC="$ROOT/vendor/wine"
  git -C "$WSRC" show HEAD:include/wine/winios_display.h > "$OUT/include/winios_display.h" 2>/dev/null \
    || cp "$WSRC/include/wine/winios_display.h" "$OUT/include/winios_display.h"
  if ! tail -n +3 "$ROOT/App/Runtime/winios_display.h" | cmp -s - "$OUT/include/winios_display.h"; then
    if tail -n +3 "$ROOT/App/Runtime/winios_display.h" | diff "$OUT/include/winios_display.h" - | grep -q '^<'; then
      echo "WARNING: App/Runtime/winios_display.h differs from ${WSRC#$ROOT/} include/wine/winios_display.h" | tee -a "$MAN"
    else
      echo "note: App/Runtime/winios_display.h only adds to ${WSRC#$ROOT/}'s include/wine/winios_display.h (compatible)" | tee -a "$MAN"
    fi
  fi
fi

# ---- test program + prefix template ------------------------------------------------------
HELLO="$ROOT/tests/pe-hello/build/hello-aarch64.exe"
[ -f "$HELLO" ] && cp "$HELLO" "$OUT/tests/"
# Variant with 64 KB section alignment (like Wine's own DLLs): code and data never share a
# 16 KB host page, which ntdll can't make both writable and executable (first-device-run.md).
"$LLVM/aarch64-w64-mingw32-clang" -O2 -Wl,--section-alignment,0x10000 \
  -o "$OUT/tests/hello-aarch64-64k.exe" "$ROOT/tests/pe-hello/hello.c"
if [ $X64 = 1 ]; then
  [ -f "$BOX64EC" ] || { echo "--x64: no $BOX64EC (scripts/build-box64-ios.sh)" >&2; exit 1; }
  # Debug sections of a PE file are mapped with it: 24 MB of private memory in every x64 process, and
  # dbghelp reads them all into its heap for programs with a crash reporter (steamcmd: 100 MB more).
  # Symbols for a backtrace: the file in build/ has them, at the same addresses.
  if [ $STRIP = 1 ]; then "$LLVM/llvm-strip" --strip-debug -o "$OUT/wine/lib/wine/aarch64-windows/xtajit64.dll" "$BOX64EC"
  else cp "$BOX64EC" "$OUT/wine/lib/wine/aarch64-windows/xtajit64.dll"; fi
  echo "x64: $BOX64EC ($(git -C "$ROOT/vendor/box64" rev-parse --short HEAD 2>/dev/null)) -> xtajit64.dll" >> "$MAN"
  for t in hello-x86_64.exe hello-arm64ec.exe; do
    [ -f "$ROOT/tests/pe-hello/build/$t" ] && cp "$ROOT/tests/pe-hello/build/$t" "$OUT/tests/"
  done
fi
if [ $GUI = 1 ]; then
  for t in "$ROOT"/tests/pe-hello/build/hello-gui-*.exe "$ROOT"/tests/pe-gui/build/*.exe \
           "$ROOT"/tests/pe-crash/build/*.exe "$ROOT"/tests/perf/build/*.exe "$ROOT"/tests/pe-gfx/build/*.exe \
           "$ROOT"/tests/pe-input/build/*.exe "$ROOT"/tests/pe-multiproc/build/*.exe; do
    [ -f "$t" ] && cp "$t" "$OUT/tests/"
  done
fi
if [ $PREFIX_TEMPLATE = 1 ] && [ -d "$ROOT/build/prefix-template/drive_c" ]; then
  mkdir -p "$OUT/prefix-template"
  cp -R "$ROOT/build/prefix-template/." "$OUT/prefix-template/"   # the contents, also when it is a link
  echo "prefix template: build/prefix-template" >> "$MAN"
fi

# ---- manifest ------------------------------------------------------------------------------
(cd "$OUT" && find . -type f ! -name MANIFEST.txt | sort | while read -r f; do
   printf "%10d  %s\n" "$(stat -f %z "$f")" "${f#./}"; done) >> "$MAN"
printf "total: %s\n" "$(du -sh "$OUT" | cut -f1)" >> "$MAN"
grep -v "nls/c_" "$MAN"
