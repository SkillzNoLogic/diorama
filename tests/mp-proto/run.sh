#!/usr/bin/env bash
# Mac only prototype for docs/m5/multiprocess.md: several Windows processes in ONE unix process.
# One in-process wineserver thread; each Windows process gets its own copy of the unix
# libraries ("slot"), and CreateProcess comes back to the launcher (mp_launch.c) instead of
# fork/exec. Nothing here touches vendor/wine: the Wine tree is a worktree in build/mp-wine-src.
#
#   tests/mp-proto/run.sh            # build what's missing, run the tests below
#
# Tests (output in build/mp-proto/*.out|*.err):
#   parent    mp_parent.exe starts mp_child.exe: named event, shared section, ReadProcessMemory,
#             child exit code, parent keeps running after the child ended
#   fault     the same, then a handled access violation in the parent with a vectored handler,
#             with signal routing per ntdll copy on and off (MP_NO_ROUTING=1)
#   gui       window messages between processes (SendMessage, PostMessage, WM_COPYDATA); null display
#             driver; win32u starts explorer.exe for the desktop as a third process
#   reuse     three children one after the other in the same slot (ntdll.so unloaded and reloaded)
#   boot      hello-aarch64.exe with the normal session start: wineboot -> services -> winedevice
#   mem       footprint of the unix process with 1, 2, 4 and 7 idle Windows processes
set -euo pipefail
cd "$(dirname "$0")/../.."
ROOT="$(pwd)"
SRC="$ROOT/build/mp-wine-src" BLD="$ROOT/build/mp-wine-host" OUT="$ROOT/build/mp-proto" HOST="$ROOT/build/wine-host"
MINGW="$ROOT/vendor/llvm-mingw/bin/aarch64-w64-mingw32-clang"
export PATH="/opt/homebrew/opt/bison/bin:$ROOT/vendor/llvm-mingw/bin:$PATH"
mkdir -p "$OUT/pe" "$OUT/server/obj"
[[ -x "$HOST/wine" ]] || { echo "needs the macOS host Wine in $HOST (scripts/build-prefix-template.sh)"; exit 1; }

# 1. Wine worktree: winios/prefix-host + the in-process server commits + the prototype diff
if [[ ! -d "$SRC" ]]; then
  git -C "$ROOT/vendor/wine" worktree add -b mp/host "$SRC" winios/prefix-host
  for c in 212f637 f1c871f 7ae80a3 512b4e1 d316324 5822050 4738ab8; do
    git -C "$SRC" -c user.name=winios -c user.email=winios@localhost cherry-pick -x "$c" >/dev/null
  done
  git -C "$SRC" apply "$ROOT/tests/mp-proto/ntdll-mp-proto.diff"
fi
# 2. host ntdll.so with the prototype changes (configured like build/wine-host)
if [[ ! -f "$BLD/Makefile" ]]; then
  mkdir -p "$BLD"
  (cd "$BLD" && "$SRC/configure" --with-wine-tools="$ROOT/vendor/wine-build-tools" \
    --enable-archs=aarch64,arm64ec --with-mingw=llvm-mingw --disable-tests --without-x --without-freetype \
    --without-fontconfig --without-gnutls --without-gstreamer --without-cups --without-sane --without-gphoto \
    --without-krb5 --without-netapi --without-opencl --without-pcap --without-pcsclite --without-sdl --without-usb \
    --without-v4l2 --without-vulkan --without-wayland --without-capi --without-dbus --without-inotify --without-pulse \
    --without-alsa --without-oss --without-udev --without-opengl --without-ffmpeg --without-coreaudio \
    CFLAGS="-O2 -g -D__WINIOS__" aarch64_CFLAGS="-g -O2 -D__WINIOS__" arm64ec_CFLAGS="-g -O2 -D__WINIOS__" > configure.log 2>&1)
fi
make -C "$BLD" -j8 dlls/ntdll/ntdll.so > "$BLD/ntdll-build.log" 2>&1
# 3. in-process wineserver object (same sources as tests/inproc-server, from the worktree)
CC=(xcrun --sdk macosx clang -arch arm64)
CFLAGS=(-std=gnu23 -I"$SRC/server" -I"$BLD/include" -I"$SRC/include" -D__WINESRC__ -DWINE_UNIX_LIB
        -DWINESERVER_LIBRARY -fvisibility=hidden -fno-strict-aliasing -fno-stack-protector -fno-common -g -O2 -w)
if [[ ! -f "$OUT/server/wineserver_inproc.o" ]]; then
  for src in $(awk '/^SOURCES/{f=1;next} f&&/^$/{f=0} f' "$SRC/server/Makefile.in" | tr -d '\\\t ' | grep '\.c$'); do
    extra=(); [[ $src == unicode.c ]] && extra=(-DBINDIR='"/usr/local/bin"' -DDATADIR='"/usr/local/share"')
    "${CC[@]}" "${CFLAGS[@]}" ${extra[@]+"${extra[@]}"} -c "$SRC/server/$src" -o "$OUT/server/obj/${src%.c}.o"
  done
  printf '%s\n' _wineserver_thread_start _wineserver_thread_stop _wineserver_inproc_new_client \
    _wineserver_inproc_setenv _wineserver_inproc_mach_port > "$OUT/server/exports.txt"
  "${CC[@]}" -r -nostdlib -Wl,-exported_symbols_list,"$OUT/server/exports.txt" "$OUT"/server/obj/*.o -o "$OUT/server/wineserver_inproc.o"
fi
# 4. launcher and test programs
"${CC[@]}" -g -O1 -I"$SRC/server" -o "$OUT/mp_launch" "$ROOT/tests/mp-proto/mp_launch.c" "$OUT/server/wineserver_inproc.o"
"$MINGW" -O1 -o "$OUT/pe/mp_parent.exe" "$ROOT/tests/mp-proto/pe/mp_parent.c" -luser32
"$MINGW" -O1 -o "$OUT/pe/mp_child.exe" "$ROOT/tests/mp-proto/pe/mp_child.c"
# 5. slots: mirrors of the host build dir, every unix library copied with a per-slot install
#    name no longer than the original (@rpath/L<lib>_<slot>.so; the libs have no header padding)
N=10
LIBS=($(cd "$HOST" && find dlls -maxdepth 2 -name '*.so' | sort))
name_of() { local i; for i in "${!LIBS[@]}"; do [[ $(basename "${LIBS[$i]}") == "$1" ]] && { echo "L${i}_$2.so"; return; }; done; }
for ((k = 0; k < N; k++)); do
  S="$OUT/slot$k"; rm -rf "$S"; mkdir -p "$S/dlls"
  for e in "$HOST"/*; do n=$(basename "$e"); [[ $n == dlls ]] || ln -s "$e" "$S/$n"; done
  for e in "$HOST"/dlls/*; do ln -s "$e" "$S/dlls/$(basename "$e")"; done
  for i in "${!LIBS[@]}"; do
    so=${LIBS[$i]}; d=$(dirname "$so"); rm "$S/$d"; mkdir -p "$S/$d"
    for e in "$HOST/$d"/*; do [[ $e == "$HOST/$so" ]] || ln -s "$e" "$S/$d/$(basename "$e")"; done
    if [[ $so == dlls/ntdll/ntdll.so ]]; then cp "$BLD/$so" "$S/$so"; else cp "$HOST/$so" "$S/$so"; fi
    ln -s "$so" "$S/L${i}_$k.so"
    args=(-id "@rpath/L${i}_$k.so" -rpath @loader_path/ @loader_path/../..)
    for dep in $(otool -L "$S/$so" | awk '/@rpath\// {print $1}' | tail -n +2); do
      args+=(-change "$dep" "@rpath/$(name_of "$(basename "$dep")" $k)")
    done
    install_name_tool "${args[@]}" "$S/$so" 2>/dev/null
    codesign -f -s - "$S/$so" 2>/dev/null
  done
done
SLOTS=(); for ((k = 0; k < N; k++)); do SLOTS+=("$OUT/slot$k"); done
fresh_prefix() {
  rm -rf "$OUT/prefix"; mkdir -p "$OUT/prefix"; cp -R "$ROOT/build/prefix-template/." "$OUT/prefix/"; mkdir -p "$OUT/prefix/drive_c/mp"
  cp "$OUT"/pe/*.exe "$ROOT/tests/pe-hello/build/hello-aarch64.exe" "$OUT/prefix/drive_c/mp/"
}
run() {  # name exe [env...]
  local name=$1 exe=$2; shift 2
  fresh_prefix
  printf '\n[Software\\\\Wine\\\\Drivers] 1797752453\n"Graphics"="null"\n' >> "$OUT/prefix/user.reg"
  (cd "$OUT" && env "$@" WINEDEBUG=err+all timeout 60 ./mp_launch "$OUT/prefix" "$HOST/nls" "$exe" "${SLOTS[@]}" \
     > "$name.out" 2> "$name.err"; echo "exit $?" >> "$name.err") || true
  echo "== $name"; cat "$OUT/$name.out"; grep '^\[mp\]\|^exit' "$OUT/$name.err" | grep -v 'SIGSEGV handler'
}
run parent 'C:\mp\mp_parent.exe' WINIOS_MP_NO_WINEBOOT=1
run fault-routing-off 'C:\mp\mp_parent.exe' WINIOS_MP_NO_WINEBOOT=1 MP_ARG=fault MP_NO_ROUTING=1
run fault-routing-on 'C:\mp\mp_parent.exe' WINIOS_MP_NO_WINEBOOT=1 MP_ARG=fault
run gui 'C:\mp\mp_parent.exe' WINIOS_MP_NO_WINEBOOT=1 MP_ARG=gui
run reuse 'C:\mp\mp_parent.exe' WINIOS_MP_NO_WINEBOOT=1 MP_ARG=twice
run boot 'C:\mp\hello-aarch64.exe'
echo "== mem"
for n in 0 1 3 6; do
  fresh_prefix
  (cd "$OUT" && MP_ARG=spawn$n WINIOS_MP_NO_WINEBOOT=1 WINEDEBUG=-all ./mp_launch "$OUT/prefix" "$HOST/nls" \
     'C:\mp\mp_parent.exe' "${SLOTS[@]}" > "mem-$n.out" 2> "mem-$n.err" &)
  sleep 12
  pid=$(pgrep -n mp_launch)
  echo "$((n + 1)) Windows process(es): $(footprint -p "$pid" 2>/dev/null | grep 'phys_footprint:' | head -1)"
  sleep 16
done
