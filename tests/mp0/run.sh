#!/usr/bin/env bash
# MP-0 harness (Mac only) for docs/m5/multiprocess.md §7: several Windows processes in ONE unix
# process, each in its own copy of the unix libraries ("slot"), with the in-process wineserver.
# Tests MP-0 (spawn, signal routing per slot, server connection passed as arguments) and MP-1
# (a program ends without ending the app, its slot is torn down and the next one starts in the
# same run; leak check over many start/exit cycles). Prints PASS/FAIL per test and a summary;
# exit status 0 only if every test passed.
#
#   tests/mp0/run.sh [test...]     # default: all tests; outputs in build/mp0-run/<test>.out|.err
#   NSLOTS=n (default 8), MP0_ZONE=0 (no per-slot malloc zone), MP_FD_DEBUG=1 / MP_IMAGES=1 /
#   MP_HOLD=s (launcher debugging: fd lists, slot image addresses, wait before exit for leaks(1))
#
# Tests:
#   parent           CreateProcess into a slot: named event, shared section, ReadProcessMemory,
#                    exit code; host signal handler still chained; no WINESERVER* env variables
#   fault            handled access violation in the parent after a child ran (signal routing)
#   fault-norouting  control: same without routing must fail (last sigaction wins)
#   kill             TerminateProcess of a child with 4 threads
#   dirs             6 processes list directories while 6 start: host-wide lock for the unix cwd
#   dirs-nolock      control: without the lock listings come from other processes' directories
#   burst            6 children started at once, twice (concurrent init/teardown, slot reuse)
#   reuse            3 children one after the other in the same slot
#   gui              window messages between 3 processes; GUI slots (win32u.so) unload
#   sequence         MP-1: 6 top-level programs one after the other in one run
#   threads          a process ending with 3 more threads running, 3 times
#   window           MP-1 with a GUI program, 5 runs (explorer.exe stays in its slot)
#   leak, leak-gui   footprint/VM regions/fds/pthread keys over 30 console / 20 GUI cycles
#   leak-noteardown  reference without teardown (informational)
#   boot             normal session start: hello -> wineboot -> services -> winedevice
#
# Inputs (not modified): build/wine-host (macOS host Wine: PE DLLs, nls), build/prefix-template,
# tests/pe-hello/build/hello-aarch64.exe, vendor/wine branch winios/apps + patches/wine/mp/*.patch.
# Own dirs: build/mp0-wine-src (worktree, branch mp0/host), build/mp0-wine-host (build),
# build/mp0-run (slots, prefix, logs).
set -o pipefail  # (no -u: bash 3.2 treats empty arrays as unset)
cd "$(dirname "$0")/../.."
ROOT="$(pwd)"
SRC="$ROOT/build/mp0-wine-src" BLD="$ROOT/build/mp0-wine-host" OUT="$ROOT/build/mp0-run" HOST="$ROOT/build/wine-host"
MINGW="$ROOT/vendor/llvm-mingw/bin/aarch64-w64-mingw32-clang"
export PATH="/opt/homebrew/opt/bison/bin:$ROOT/vendor/llvm-mingw/bin:$PATH"
NSLOTS=${NSLOTS:-14}
mkdir -p "$OUT/pe" "$OUT/server/obj"
die() { echo "SETUP FAILED: $*"; exit 2; }
[[ -x "$HOST/wine" ]] || die "needs the macOS host Wine in $HOST (scripts/build-prefix-template.sh)"
[[ -d "$ROOT/build/prefix-template" ]] || die "needs build/prefix-template"
[[ -f "$ROOT/tests/pe-hello/build/hello-aarch64.exe" ]] || die "needs tests/pe-hello/build/hello-aarch64.exe"

# ---- 1. Wine source: a checkout with patches/wine/mp applied on top of winios/apps
#    (MP_WINE_SRC, e.g. vendor/wine itself once the series is merged), or a worktree made here
if [[ -n "$MP_WINE_SRC" ]]; then
  SRC="$MP_WINE_SRC"
elif grep -q __wine_mp_teardown "$ROOT/vendor/wine/dlls/ntdll/unix/loader.c"; then
  SRC="$ROOT/vendor/wine"
elif [[ ! -d "$SRC" ]]; then
  git -C "$ROOT/vendor/wine" worktree add --detach "$SRC" winios/apps >/dev/null 2>&1 || die "worktree"
  git -C "$SRC" -c user.name=winios -c user.email=winios@localhost am -q "$ROOT"/patches/wine/mp/*.patch || die "git am"
fi
# ---- 2. unix libraries, linked with -headerpad_max_install_names (room for per-slot install names)
if [[ ! -f "$BLD/Makefile" ]]; then
  mkdir -p "$BLD"
  (cd "$BLD" && "$SRC/configure" --with-wine-tools="$ROOT/vendor/wine-build-tools" \
    --enable-archs=aarch64,arm64ec --with-mingw=llvm-mingw --disable-tests --without-x --without-freetype \
    --without-fontconfig --without-gnutls --without-gstreamer --without-cups --without-sane --without-gphoto \
    --without-krb5 --without-netapi --without-opencl --without-pcap --without-pcsclite --without-sdl --without-usb \
    --without-v4l2 --without-vulkan --without-wayland --without-capi --without-dbus --without-inotify --without-pulse \
    --without-alsa --without-oss --without-udev --without-opengl --without-ffmpeg --without-coreaudio \
    CFLAGS="-O2 -g -D__WINIOS__" aarch64_CFLAGS="-g -O2 -D__WINIOS__" arm64ec_CFLAGS="-g -O2 -D__WINIOS__" \
    LDFLAGS="-Wl,-headerpad_max_install_names" > configure.log 2>&1) || die "configure (see $BLD/configure.log)"
fi
LIBS=($(cd "$HOST" && find dlls -maxdepth 2 -name '*.so' | sort))
make -C "$BLD" -j"${JOBS:-4}" "${LIBS[@]}" > "$BLD/unixlibs-build.log" 2>&1 || die "unix libs build (see $BLD/unixlibs-build.log)"
# ---- 3. in-process wineserver object
CC=(xcrun --sdk macosx clang -arch arm64)
CFLAGS=(-std=gnu23 -I"$SRC/server" -I"$BLD/include" -I"$SRC/include" -D__WINESRC__ -DWINE_UNIX_LIB
        -DWINESERVER_LIBRARY -fvisibility=hidden -fno-strict-aliasing -fno-stack-protector -fno-common -g -O2 -w)
if [[ ! -f "$OUT/server/wineserver_inproc.o" || -n "$(find "$SRC/server/" -name '*.[ch]' -newer "$OUT/server/wineserver_inproc.o" | head -1)" ]]; then
  for src in $(awk '/^SOURCES/{f=1;next} f&&/^$/{f=0} f' "$SRC/server/Makefile.in" | tr -d '\\\t ' | grep '\.c$'); do
    extra=(); [[ $src == unicode.c ]] && extra=(-DBINDIR='"/usr/local/bin"' -DDATADIR='"/usr/local/share"')
    "${CC[@]}" "${CFLAGS[@]}" ${extra[@]+"${extra[@]}"} -c "$SRC/server/$src" -o "$OUT/server/obj/${src%.c}.o" || die "server $src"
  done
  printf '%s\n' _wineserver_thread_start _wineserver_thread_stop _wineserver_inproc_new_client \
    _wineserver_inproc_setenv _wineserver_inproc_mach_port _wineserver_inproc_kill_all > "$OUT/server/exports.txt"
  "${CC[@]}" -r -nostdlib -Wl,-exported_symbols_list,"$OUT/server/exports.txt" "$OUT"/server/obj/*.o \
    -o "$OUT/server/wineserver_inproc.o" || die "server link"
fi
# ---- 4. launcher and test programs
"${CC[@]}" -g -O1 -Wall -Wno-deprecated-declarations -DWI_JIT_HOST_TEST -I"$SRC/server" -I"$ROOT/App/Runtime" \
  -o "$OUT/mp0_launch" "$ROOT/tests/mp0/mp0_launch.c" "$ROOT/App/Runtime/wi_jit.c" "$OUT/server/wineserver_inproc.o" || die "launcher"
"${CC[@]}" -O2 -Wall -dynamiclib -Wl,-reexport-lSystem -install_name @rpath/mpzone.dylib \
  -o "$OUT/mpzone.dylib" "$ROOT/shared/slots/mp_slot_zone.c" || die "mpzone.dylib"
"$MINGW" -O1 -o "$OUT/pe/mp_parent.exe" "$ROOT/tests/mp0/pe/mp_parent.c" -luser32 || die "mp_parent.exe"
"$MINGW" -O1 -o "$OUT/pe/mp_child.exe" "$ROOT/tests/mp0/pe/mp_child.c" || die "mp_child.exe"
"$MINGW" -O1 -o "$OUT/pe/mp_env.exe" "$ROOT/tests/mp0/pe/mp_env.c" -lws2_32 -liphlpapi || die "mp_env.exe"
# ---- 5. slots: $OUT/slots/slot<k> mirrors build/wine-host (PE side, nls: symlinks); every unix
#    library is a real copy from $BLD with its own install name @rpath/slot<k>/dlls/<dir>/<lib>.so,
#    its dependencies renamed to the same slot's copies, and one rpath: the slots root.
#    MP0_ZONE=1 (default): libSystem is replaced by the slot's mpzone.dylib (re-exports
#    libSystem, own malloc zone per slot, destroyed when the slot is unloaded).
MP0_ZONE=${MP0_ZONE:-1}
SLOT_STAMP="$NSLOTS $MP0_ZONE $(cd "$BLD" && stat -f "%m%z" "${LIBS[@]}" "$ROOT/shared/slots/mp_slot_zone.c" | md5)"
if [[ "$(cat "$OUT/slots.stamp" 2>/dev/null)" != "$SLOT_STAMP" ]]; then   # (slow: about 200 signed files)
rm -rf "$OUT/slots" "$OUT/slots.stamp"
for ((k = 0; k < NSLOTS; k++)); do
  S="$OUT/slots/slot$k"; mkdir -p "$S/dlls"
  if ((MP0_ZONE)); then
    cp "$OUT/mpzone.dylib" "$S/mpzone.dylib"
    install_name_tool -id "@rpath/slot$k/mpzone.dylib" "$S/mpzone.dylib" && codesign -f -s - "$S/mpzone.dylib" 2>/dev/null || die "mpzone slot $k"
  fi
  for e in "$HOST"/*; do n=$(basename "$e"); [[ $n == dlls ]] || ln -s "$e" "$S/$n"; done
  for e in "$HOST"/dlls/*; do ln -s "$e" "$S/dlls/$(basename "$e")"; done
  for so in "${LIBS[@]}"; do
    d=$(dirname "$so"); rm "$S/$d"; mkdir -p "$S/$d"
    for e in "$HOST/$d"/*; do [[ $e == "$HOST/$so" ]] || ln -s "$e" "$S/$d/$(basename "$e")"; done
    cp "$BLD/$so" "$S/$so"
  done
  for so in "${LIBS[@]}"; do
    args=(-id "@rpath/slot$k/$so" -delete_rpath @loader_path/ -add_rpath @loader_path/../../..)
    for dep in $(otool -L "$S/$so" | awk '/@rpath\// {print $1}' | tail -n +2); do
      dso=$(printf '%s\n' "${LIBS[@]}" | grep "/$(basename "$dep")\$" | head -1)
      [[ -n $dso ]] && args+=(-change "$dep" "@rpath/slot$k/$dso")
    done
    ((MP0_ZONE)) && args+=(-change /usr/lib/libSystem.B.dylib "@rpath/slot$k/mpzone.dylib")
    install_name_tool "${args[@]}" "$S/$so" 2> "$OUT/install_name_tool.err" || die "install_name_tool $so: $(cat "$OUT/install_name_tool.err")"
    codesign -f -s - "$S/$so" 2>/dev/null || die "codesign $so"
  done
done
echo "$SLOT_STAMP" > "$OUT/slots.stamp"
fi
SLOTS=(); for ((k = 0; k < NSLOTS; k++)); do SLOTS+=("$OUT/slots/slot$k"); done

# ---- tests
fresh_prefix() {
  rm -rf "$OUT/prefix"; mkdir -p "$OUT/prefix"; cp -R "$ROOT/build/prefix-template/." "$OUT/prefix/" && [[ ! -L "$OUT/prefix" ]] || die "prefix copy"; mkdir -p "$OUT/prefix/drive_c/mp"
  cp "$OUT"/pe/*.exe "$ROOT/tests/pe-hello/build/hello-aarch64.exe" "$OUT/prefix/drive_c/mp/"
  printf '\n[Software\\\\Wine\\\\Drivers] 1797752453\n"Graphics"="null"\n' >> "$OUT/prefix/user.reg"
}
launch() {  # name timeout [launcher options...] -- uses NOBOOT
  local name=$1 t=$2; shift 2
  fresh_prefix
  (cd "$OUT" && env ${NOBOOT:+WINIOS_MP_NO_WINEBOOT=1} WINEDEBUG=${WINEDEBUG:-err+all} timeout "$t" ./mp0_launch "$@" \
     "$OUT/prefix" "$HOST/nls" "${SLOTS[@]}" > "$name.out" 2> "$name.err"; echo "exit $?" >> "$name.err")
}
O() { cat "$OUT/$CUR.out"; }
E() { cat "$OUT/$CUR.err"; }
cnt() { grep -c -- "$1" || true; }
PASSED=() FAILED=()
check() {  # description, command (true = pass)
  if eval "$2"; then echo "  ok    $1"; else echo "  FAIL  $1"; CUR_FAIL=1; fi
}
begin() { CUR=$1; CUR_FAIL=0; echo "== $1: $2"; }
end() {
  if ((CUR_FAIL)); then FAILED+=("$CUR"); echo "FAIL $CUR (see build/mp0-run/$CUR.out|.err)"
  else PASSED+=("$CUR"); echo "PASS $CUR"; fi
}
SELECTED=("$@")
sel() { [[ ${#SELECTED[@]} -eq 0 ]] && return 0; local t; for t in "${SELECTED[@]}"; do [[ $t == "$1" ]] && return 0; done; return 1; }
mem_series() {  # field: footprint|regions|fds|virtual -> values of "[mp] mem after teardown" lines
  grep '^\[mp *[0-9]*\] mem after teardown' "$OUT/$CUR.err" | sed -E "s/.*$1 ([0-9]+).*/\1/"
}

if sel parent; then
  begin parent "CreateProcess in a slot: named event, shared section, ReadProcessMemory, exit code"
  NOBOOT=1 launch parent 60 -p 'C:\mp\mp_parent.exe'
  check "child started in slot 1" '[[ $(E | cnt "slot 1 (use 1)") -ge 1 ]]'
  check "named event set by the child" 'O | grep -q "child set the named event: yes"'
  check "shared section written by the child" 'O | grep -q "shared section now says \"written by the child\""'
  check "ReadProcessMemory of the child" 'O | grep -q "ReadProcessMemory(child, .*) = \"a string"'
  check "child exit code 42 seen by the parent" 'O | grep -q "signalled: yes, exit code 42"'
  check "parent outlives the child, run exits 7" 'E | grep -q "^exit 7$"'
  check "host signal handler still called on host threads (router chains)" 'E | grep -q "host SIGUSR2 handler on a host thread after Wine.s: called"'
  check "no WINESERVER* variable in the environment" 'E | grep -q "WINESERVERSOCKET unset, WINESERVERMACHPORT unset, WINEINPROCSERVER unset"'
  end
fi
if sel fault; then
  begin fault "handled access violation in the parent after a child ran (per-slot signal routing)"
  NOBOOT=1 launch fault 60 -p 'C:\mp\mp_parent.exe fault'
  check "IsBadReadPtr = 1" 'O | grep -q "IsBadReadPtr(0x1234) = 1"'
  check "the parent's vectored handler saw the fault" 'O | grep -q "vectored handler saw 1 access"'
  check "run exits 7" 'E | grep -q "^exit 7$"'
  end
fi
if sel fault-norouting; then
  begin fault-norouting "control: the same without routing must go wrong (last sigaction wins)"
  NOBOOT=1 launch fault-norouting 20 -R -p 'C:\mp\mp_parent.exe fault'
  check "the parent does NOT see its fault (hang or wrong handler)" '! O | grep -q "vectored handler saw 1 access"'
  end
fi
if sel kill; then
  begin kill "TerminateProcess of a child with 4 threads (SIGQUIT per thread, routed to the child's copy)"
  NOBOOT=1 launch kill 60 -p 'C:\mp\mp_parent.exe kill'
  check "TerminateProcess succeeded" 'O | grep -q "TerminateProcess(child, 99) = 1"'
  check "child ended with exit code 99" 'O | grep -q "killed child ended, exit code 99"'
  check "child's threads gone, slots unloaded" '[[ $(E | cnt "all slot images unloaded") -eq 2 ]] && ! E | grep -q "STILL LOADED\|FAIL"'
  end
fi
if sel dirs; then
  begin dirs "6 processes list directories while 6 more start (one unix cwd for all: host-wide lock)"
  NOBOOT=1 launch dirs 120 -p 'C:\mp\mp_parent.exe dirs'
  check "every child's 300 listings identical" 'O | grep -q "listings consistent in all children: yes"'
  check "no slot left loaded" '! E | grep -q "STILL LOADED\|FAIL"'
  end
fi
if sel dirs-nolock; then
  begin dirs-nolock "control: the same without the lock must go wrong (it is a race: hit 60-90% of listings so far)"
  NOBOOT=1 launch dirs-nolock 120 -L -p 'C:\mp\mp_parent.exe dirs'
  O | grep "differed" | sed 's/^/  /'
  check "listings in some child were wrong (another process's directory)" 'O | grep -q "listings consistent in all children: NO"'
  end
fi
if sel burst; then
  begin burst "6 children started at once, twice (concurrent init, concurrent teardown, slot reuse)"
  NOBOOT=1 launch burst 90 -p 'C:\mp\mp_parent.exe burst'
  check "burst 1: 6 children ended with 43" 'O | grep -q "burst 1: 6 children ended, all exit codes 43: yes"'
  check "burst 2: 6 children ended with 43" 'O | grep -q "burst 2: 6 children ended, all exit codes 43: yes"'
  check "13 slots unloaded (12 children + parent)" '[[ $(E | cnt "all slot images unloaded") -eq 13 ]]'
  check "no slot left loaded or broken" '! E | grep -q "STILL LOADED\|FAIL"'
  check "run exits 0" 'E | grep -q "^exit 0$"'
  end
fi
if sel reuse; then
  begin reuse "three children one after the other in the same slot"
  NOBOOT=1 launch reuse 60 -p 'C:\mp\mp_parent.exe twice'
  check "3 children exited with 43" '[[ $(O | cnt "exited with 43") -eq 3 ]]'
  check "slot 1 used 3 times" 'E | grep -q "slot 1 (use 3)"'
  check "every slot unloaded" '! E | grep -q "STILL LOADED\|FAIL"'
  end
fi
if sel gui; then
  begin gui "window messages between processes; GUI slots (win32u.so loaded) unload too"
  NOBOOT=1 launch gui 60 -p 'C:\mp\mp_parent.exe gui'
  check "SendMessage across processes" 'O | grep -q "SendMessage returned 42"'
  check "WM_COPYDATA across processes" 'O | grep -q "WM_COPYDATA returned 1"'
  check "posted message arrives" 'O | grep -q "got posted WM_USER+2(7)"'
  check "child ended with 0" 'O | grep -q "child ended, exit code 0"'
  check "child and parent slots (with win32u.so) unloaded" '[[ $(E | cnt "all slot images unloaded") -ge 2 ]]'
  check "no slot left loaded" '! E | grep -q "STILL LOADED\|FAIL"'
  end
fi
if sel sequence; then
  begin sequence "MP-1: top-level programs one after the other in one run (3 x child, 3 x hello)"
  NOBOOT=1 launch sequence 90 -c 3 -p 'C:\mp\mp_child.exe quick' -p 'C:\mp\hello-aarch64.exe'
  check "child ran 3 times (exit 43)" '[[ $(E | cnt "unix exit code 43") -eq 3 ]]'
  check "hello ran 3 times" '[[ $(O | cnt "hello from aarch64") -eq 3 ]]'
  check "6 slots torn down and unloaded" '[[ $(E | cnt "all slot images unloaded") -eq 6 ]]'
  check "the app did not end in between, queue done" 'E | grep -q "program queue done (3 run"'
  end
fi
if sel threads; then
  begin threads "a process ending with 3 more threads running, 3 times"
  NOBOOT=1 launch threads 60 -c 3 -p 'C:\mp\mp_child.exe threads'
  check "3 runs exited with 45" '[[ $(E | cnt "unix exit code 45") -eq 3 ]]'
  check "all threads gone and slot unloaded 3 times" '[[ $(E | cnt "all slot images unloaded") -eq 3 ]]'
  check "no thread left / no slot left" '! E | grep -q "STILL LOADED\|FAIL"'
  end
fi
if sel window; then
  begin window "MP-1 with a GUI program: 5 runs of a window program (explorer.exe stays in its slot)"
  NOBOOT=1 launch window 120 -c 5 -p 'C:\mp\mp_child.exe window'
  check "5 runs exited with 44" '[[ $(E | cnt "unix exit code 44") -eq 5 ]]'
  check "5 real windows created" '[[ $(O | grep "window [0-9A-F]* created" | grep -vc "window 0* created") -eq 5 ]]'
  check "5 GUI slots unloaded" '[[ $(E | cnt "all slot images unloaded") -eq 5 ]]'
  check "no slot left loaded" '! E | grep -q "STILL LOADED\|FAIL"'
  end
fi
leak() {  # name N options...
  local name=$1 n=$2; shift 2
  NOBOOT=1 WINEDEBUG=-all launch "$name" 300 -c "$n" "$@"
  local f=($(mem_series footprint)) r=($(mem_series regions)) d=($(mem_series fds)) v=($(mem_series virtual))
  local a=($(mem_series malloc)) k=($(mem_series key))
  local m=${#f[@]}
  if ((m < n)); then echo "  only $m of $n cycles measured"; LEAK_KB=999999; LEAK_RG=999; LEAK_FD=999; LEAK_KEY=999; return; fi
  # footprint: slope over the second half of the cycles (the first cycles warm up caches shared
  # by all processes, and the footprint grows in steps of ~1 MB once or twice: malloc regions);
  # VM regions, fds, pthread keys: cycle 2 against the last
  local h=$((m / 2))
  LEAK_KB=$(( (f[m-1] - f[h]) / (m - 1 - h) )); LEAK_RG=$(( r[m-1] - r[1] )); LEAK_FD=$(( d[m-1] - d[1] ))
  LEAK_KEY=$(( k[m-1] - k[1] ))
  echo "  $m cycles: footprint ${f[0]} (1st) -> ${f[1]} (2nd) -> ${f[h]} -> ${f[m-1]} KB (last): ${LEAK_KB} KB/cycle over the second half;" \
       "VM regions ${r[1]} -> ${r[m-1]}; virtual ${v[1]} -> ${v[m-1]} MB; fds ${d[1]} -> ${d[m-1]};" \
       "pthread keys ${k[1]} -> ${k[m-1]}; malloc in use (default zone) ${a[1]} -> ${a[m-1]} KB"
}
if sel leak; then
  begin leak "footprint after 30 start/exit cycles of a console program, teardown on"
  leak leak 30 -p 'C:\mp\mp_child.exe quick'
  check "footprint growth < 32 KB per cycle" '((LEAK_KB < 32))'
  check "no fd leak" '((LEAK_FD <= 0))'
  check "no pthread key leak" '((LEAK_KEY <= 0))'
  check "no VM region leak (< 1 per cycle)" '((LEAK_RG < 28))'
  end
fi
if sel leak-gui; then
  begin leak-gui "footprint after 60 start/exit cycles of a window program, teardown on"
  # (60: the footprint grows in single steps of up to 1 MB, which 20 cycles cannot tell from a leak)
  leak leak-gui 60 -p 'C:\mp\mp_child.exe window'
  check "footprint growth < 64 KB per cycle" '((LEAK_KB < 64))'
  check "no fd leak" '((LEAK_FD <= 0))'
  check "60 real windows created" '[[ $(O | grep "window [0-9A-F]* created" | grep -vc "window 0* created") -eq 60 ]]'
  check "no pthread key leak (win32u's key deleted)" '((LEAK_KEY <= 0))'
  check "no VM region leak (< 1 per cycle)" '((LEAK_RG < 58))'
  end
fi
if sel leak-noteardown; then
  begin leak-noteardown "reference: the same 30 console cycles WITHOUT teardown (prototype behaviour; informational)"
  leak leak-noteardown 30 -T -p 'C:\mp\mp_child.exe quick'
  echo "  (informational, always PASS: shows what the teardown saves)"
  end
fi
if sel boot; then
  begin boot "normal session start: hello -> wineboot -> services -> winedevice, each in a slot"
  launch boot 90 -p 'C:\mp\hello-aarch64.exe'
  check "hello ran" 'O | grep -q "hello from aarch64"'
  check "wineboot, services, winedevice started in slots" 'E | grep -q "wineboot.exe" && E | grep -q "services.exe" && E | grep -q "winedevice.exe"'
  check "wineboot ended and its slot unloaded" '[[ $(E | cnt "all slot images unloaded") -ge 1 ]]'
  check "run ends when hello ends (system processes keep running until then)" 'E | grep -q "program queue done"'
  end
fi

echo
echo "MP-0 harness (Mac only): ${#PASSED[@]} passed, ${#FAILED[@]} failed${FAILED:+: ${FAILED[*]}}"
((${#FAILED[@]} == 0))
