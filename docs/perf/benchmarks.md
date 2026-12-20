# Performance tests and the Box64 performance study

Status, 2026-12-20: everything here was built and run **on the Mac only** (Apple M2 Pro, the
macOS host Wine). Nothing in this document has run on the phone yet. Mac numbers are a sanity
check of the programs and a way to compare Box64 builds and options against each other; they
are **not comparable** with the device (other CPU, macOS, a separate wineserver process, no
dual-mapped JIT pool, no signed-code mapping). Sections say "Mac" or "unverified until the
device run" where it matters.

## 1. The test programs (`tests/perf/`)

| file | what |
|---|---|
| `perf.c`, `perf_harness.h` | console program, 39 tests |
| `perfgui.c` | windowed program, 13 GDI/USER tests, closes itself |
| `build.sh` | builds everything into `tests/perf/build/` with `vendor/llvm-mingw` |
| `host-run.sh` | runs a program under the Mac host Wine (section 3) |
| `compare.py` | side-by-side table from any logs that contain `[perf]` lines |
| `fill-expect.py` | rewrites the reference checksums in `perf.c` after a test is changed |
| `host-results/` | Mac reference runs (section 3) |

Programs: `perf-x86_64.exe` (through box64ec), `perf-aarch64.exe` (native; needs a debugger
on the device because its sections are 4 KB aligned), `perf-aarch64-64k.exe` (native, 64 KB
sections: the only native one that runs with no debugger), `perf-arm64ec.exe` (native ARM64EC,
shows the cost of the EC ABI alone), and `perfgui-{x86_64,aarch64,aarch64-64k}.exe`.

Output, one line per test, on stdout:

```
[perf] arch x86_64 ptr 64 qpf 10000000
[perf] crc32 305.4 MB/s
...
[perf] total 11.42 s
[perf] done
```

Higher is better for every test. Lines that start `[perf] #` are comments. Each test is
calibrated to about 300 ms and the whole run is bounded by the wall clock (QueryPerformanceCounter):
about 11.5 s in every mode measured on the Mac, including the interpreter. 28 tests check a
reference checksum of their result; a mismatch prints `[perf] # CHECKSUM MISMATCH ...` and the
exit code is 3, so a run is also a correctness test of the emulator.

Environment variables (on the device: `-wine-env=NAME=value`): `PERF_MS` (milliseconds per
test, default 300), `PERF_FILTER` (only tests whose name contains this text), `PERF_VERBOSE`
(checksums and batch counts), `PERF_DELAY_MS` (sleep before the first test, to attach a profiler).

### What each test measures

| test | measures |
|---|---|
| `crc32`, `sha256` | integer loops: table lookups, shifts, rotates, 32-bit adds |
| `int_divmod` | 64-bit division and modulo |
| `sort_qsort` | CRT `qsort`: native CRT calling back into x64 code for every comparison |
| `sort_inline` | the same sort written in the program: branches and memory, no callbacks |
| `fib_recursive` | call/return (the dynarec's CALLRET path) |
| `vm_switch`, `vm_indirect` | bytecode interpreter: a `switch` jump table, and indirect calls through a function table |
| `vcall` | C++-style virtual calls through vtables |
| `nbody`, `mandelbrot` | scalar double arithmetic (SSE2 scalar) |
| `libm` | `sin`/`exp`/`sqrt` etc. through the CRT (native calls with float arguments) |
| `simd_int`, `simd_ps`, `simd_pd` | packed SSE2 integer, float and double |
| `memcpy_1M`, `memset_1M`, `strlen_1M` | CRT routines on 1 MB: runs in the native CRT, expected close to native in every mode |
| `xorcopy_1M` | a 1 MB byte loop compiled into the program (the compiler vectorises it) |
| `memcpy_small`, `memset_small`, `strlen_small` | the same CRT routines on a few bytes: cost of one x64 to native call |
| `malloc_free`, `heapalloc_free`, `virtualalloc_free` | CRT heap, `HeapAlloc`, and a syscall pair that reaches Wine's Unix side |
| `gettickcount`, `getcurrentthreadid` | the cheapest possible Win32 calls: pure call overhead |
| `critsec` | uncontended `EnterCriticalSection`/`LeaveCriticalSection` |
| `qpc`, `ntqpc` | `QueryPerformanceCounter` (user mode) and `NtQueryPerformanceCounter` (x64 syscall thunk) |
| `setevent_wait`, `createevent_close` | wineserver round trips (in-process server on the device) |
| `writefile_nul`, `readfile_tmp` | file I/O syscalls |
| `snprintf_int`, `snprintf_float`, `mbtowc_utf8` | CRT formatting and `MultiByteToWideChar` |
| `coldcode_first` | one pass over 4096 distinct small functions that have never run: translation cost |
| `coldcode_warm` | the same functions again: steady state over a large code footprint |

`perfgui`: `fillrect_mem`, `textout_mem`, `shapes_mem`, `bitblt_mem_mem` (GDI into a memory DC),
`fillrect_win`, `textout_win`, `bitblt_mem_win` (into the window), `paint_roundtrip`
(`InvalidateRect` + `UpdateWindow`), `postmessage_peek`, `sendmessage`, `getdc_release`,
`brush_create_delete`, `window_create_destroy`. Its header line is `[perf] gui arch ...`.

## 2. Build

```sh
tests/perf/build.sh          # all 7 programs into tests/perf/build/
```

`scripts/stage-wine-runtime.sh` already copies `tests/perf/build/*.exe` into the app's tests
folder (in its `--gui` set, which `scripts/stage-all.sh` always stages), so **no staging change
is needed**. The copies staged at 22:28 are from before `PERF_DELAY_MS` was added; they are
otherwise equivalent. Any restage must end with `scripts/stage-signed-dll-code.sh` (stage-all
does that), or the programs will not load without a debugger.

## 3. Mac runs (sanity check, not comparable with the device)

x86-64 programs run on the Mac: the host Wine is an ARM64EC build with the WINIOS TEB slot, and
a box64ec built with the host's KUSER_SHARED_DATA address works there in both modes (the
dynarec falls back to RWX memory because the host ntdll has no `__wine_winios_jit_alloc`).

```sh
# a box64ec for the host Wine (never stage this one: wrong KUSER address for the device)
WINIOS_USD_ADDRESS=0x7fffe0000 BOX64_OUT=build/box64-host-perf BOX64_OPT="-O3 -g -DNDEBUG" \
  scripts/build-box64-ios.sh arm64ec
D=build/box64-host-perf/arm64ec/box64ec.dll

tests/perf/host-run.sh perf-aarch64.exe                                  # native
tests/perf/host-run.sh --box64ec $D perf-x86_64.exe                      # dynarec
BOX64_DYNAREC=0 tests/perf/host-run.sh --box64ec $D perf-x86_64.exe      # interpreter
BOX64_DYNAREC_BIGBLOCK=3 tests/perf/host-run.sh --box64ec $D perf-x86_64.exe > a.txt
tests/perf/compare.py base.txt a.txt        # first file = 100 %, last row = geometric mean
```

`host-run.sh` uses `build/wine-host-display` read-only and its own `build/perf-host/`.
Verified on the Mac: all 7 programs build without warnings; `perf-aarch64`, `-64k`, `arm64ec`,
and `perf-x86_64` in dynarec and interpreter mode finish with 0 checksum mismatches;
`perfgui-aarch64.exe` finishes in 4 s with exit code 0. **Not verified:** `perfgui-x86_64.exe`
cannot run on the host (the host `wineuikit.drv` is aarch64-only), so the x86-64 GUI program is
untested until the device run.

Native column in absolute units, the others as a percentage of native. `dynarec` and `interp`
use `build/box64-host-base` (patches 0001-0008, `-O2`: the configuration staged for the device
today), `interp-O3` adds patch 0009 and `-O3`, `interp-O3-LTO` adds ThinLTO. One run each,
run-to-run noise about 3 %. Raw files: `tests/perf/host-results/`.

| test | unit | native | dynarec | interp | interp-O3 | interp-O3-LTO |
|---|---|---:|---:|---:|---:|---:|
| crc32 | MB/s | 397.3 | 80% | 3.6% | 4.1% | 4.8% |
| sha256 | MB/s | 230.9 | 91% | 0.7% | 0.7% | 0.9% |
| int_divmod | it/s | 566.32 M | 78% | 0.7% | 0.7% | 0.9% |
| sort_qsort | sorts/s | 9120.2 | 10% | 3.1% | 3.2% | 3.8% |
| sort_inline | sorts/s | 15.6 k | 80% | 3.0% | 3.2% | 3.7% |
| fib_recursive | calls/s | 886.85 M | 54% | 1.1% | 1.3% | 1.5% |
| vm_switch | ops/s | 695.95 M | 39% | 0.7% | 0.7% | 0.8% |
| vm_indirect | ops/s | 403.63 M | 74% | 1.3% | 1.4% | 1.7% |
| vcall | calls/s | 555.81 M | 76% | 1.3% | 1.4% | 1.7% |
| nbody | steps/s | 26.60 M | 59% | 0.4% | 0.5% | 0.5% |
| mandelbrot | frames/s | 29.3 k | 42% | 0.9% | 1.0% | 1.1% |
| libm | calls/s | 141.04 M | 26% | 3.1% | 3.3% | 3.7% |
| simd_int | MB/s | 9327.1 | 85% | 0.5% | 0.5% | 0.6% |
| simd_ps | MB/s | 27.4 k | 76% | 0.4% | 0.4% | 0.5% |
| simd_pd | MB/s | 31.1 k | 88% | 0.4% | 0.5% | 0.5% |
| memcpy_1M | MB/s | 68.8 k | 99% | 97% | 93% | 88% |
| memset_1M | MB/s | 64.3 k | 97% | 113% | 112% | 104% |
| strlen_1M | MB/s | 3225.3 | 101% | 99% | 99% | 100% |
| xorcopy_1M | MB/s | 71.4 k | 88% | 0.4% | 0.5% | 0.5% |
| memcpy_small | calls/s | 151.21 M | 32% | 2.1% | 2.3% | 2.7% |
| memset_small | calls/s | 439.11 M | 12% | 0.8% | 0.8% | 1.0% |
| strlen_small | calls/s | 67.02 M | 48% | 6.0% | 6.4% | 7.6% |
| malloc_free | pairs/s | 38.09 M | 40% | 4.6% | 4.9% | 5.7% |
| heapalloc_free | pairs/s | 42.86 M | 41% | 4.1% | 4.4% | 5.1% |
| virtualalloc_free | pairs/s | 262.7 k | 86% | 74% | 76% | 77% |
| gettickcount | calls/s | 1113.08 M | 5.4% | 0.6% | 0.6% | 0.7% |
| getcurrentthreadid | calls/s | 1116.37 M | 5.4% | 0.6% | 0.6% | 0.7% |
| critsec | pairs/s | 111.48 M | 25% | 2.8% | 3.0% | 3.4% |
| qpc | calls/s | 48.88 M | 46% | 9.9% | 11% | 12% |
| ntqpc | calls/s | 49.35 M | 9.0% | 4.3% | 4.6% | 5.1% |
| setevent_wait | pairs/s | 55.4 k | 104% | 104% | 99% | 96% |
| createevent_close | pairs/s | 53.2 k | 99% | 113% | 117% | 100% |
| writefile_nul | calls/s | 1.08 M | 97% | 75% | 77% | 80% |
| readfile_tmp | calls/s | 1.32 M | 90% | 67% | 69% | 71% |
| snprintf_int | calls/s | 5.74 M | 87% | 19% | 21% | 24% |
| snprintf_float | calls/s | 3.35 M | 87% | 28% | 29% | 33% |
| mbtowc_utf8 | calls/s | 4.89 M | 92% | 41% | 43% | 47% |
| coldcode_first | fn/s | 22.46 M | 0.3% | 21% | 21% | 25% |
| coldcode_warm | fn/s | 123.98 M | 46% | 3.5% | 4.1% | 4.7% |
| geometric mean |  | 100% | 44% | 5% | 5% | 5% |

Reading the table:

* Dynarec, steady state: 40-90 % of native on CPU-bound code; 5-50 % where the test is
  dominated by x64 to native calls (`gettickcount` is about 17 ns a call against 0.9 ns native).
* `sort_qsort` at 10 %: every comparison is a native to x64 callback. Programs that pass
  callbacks to the CRT or to Win32 (window procedures, `qsort`, `EnumWindows`) pay this.
* Interpreter: 0.4-5 % of native on CPU-bound code (20 to 250 times slower). x86-64 programs
  with no debugger will be slow whenever they compute; they are fine when they mostly call
  into Wine (file I/O, events and the 1 MB CRT routines are 65-100 % of native).
* `coldcode_first` under the dynarec (0.3 %, about 16 us per function, 80 times slower than
  the interpreter) is **a host artifact**: macOS refuses write+execute pages, the host Wine
  emulates them by switching the page between RW and RX in its fault handler
  (`virtual_handle_fault`, `is_write_exec_fault`), so every new block costs two signals. A
  profile shows the time in `_sigtramp`, not in the translator (832 samples against 44 in
  box64ec), and `WINEDEBUG=+seh` shows no exception reaching the PE side. The device has the
  dual-mapped pool instead, so its number will be different and is the one that matters:
  it is unknown until the device run.

## 4. Device commands

Not run yet. `U`, `B`, `J`, `N` as in `docs/m3/device-test-plan.md`:

```sh
cd /Users/aarav/winios
U=00008160-001529522180000A; B=dev.winios.app.46656N78RW
J() { scripts/device-jit-test.sh $U $B "$@"; }                                  # lldb attaches: dynarec
N() { WAIT=${WAIT:-90} scripts/device-jit-test.sh $U $B --no-debugger "$@"; }   # nothing attaches: interpreter
P=(-wine-hello -wine-fresh -wine-jit-mb=32 -wine-timeout=90 -winedebug=err+all)   # zsh: an array, and use $P unquoted
# -winedebug=err+all matters: the default of this path has warn+heap, which slows the heap 3x (results.md)
keep() { mkdir -p build/perf && cp build/wine.log build/perf/$1.log; }          # the next run overwrites build/wine.log

# x86-64, dynarec (debugger attached)
J $P -wine-exe=perf-x86_64.exe;                                         keep dyn
# x86-64, interpreter (no debugger; the app sets BOX64_DYNAREC=0 itself)
N $P -wine-exe=perf-x86_64.exe;                                         keep interp
# native baselines: with a debugger, and the 64 KB build with none
J $P -wine-exe=perf-aarch64.exe;                                        keep native
N $P -wine-exe=perf-aarch64-64k.exe;                                    keep native-nodbg
J $P -wine-exe=perf-arm64ec.exe;                                        keep arm64ec       # optional
# one Box64 option per run (repeat -wine-env= for more than one)
J $P -wine-exe=perf-x86_64.exe -wine-env=BOX64_DYNAREC_BIGBLOCK=3;      keep dyn-big3
# the interpreter with a debugger attached (separates "interpreter" from "signed code only")
J $P -wine-exe=perf-x86_64.exe -wine-env=BOX64_DYNAREC=0;               keep interp-dbg
# shorter or partial runs
J $P -wine-exe=perf-x86_64.exe -wine-env=PERF_MS=100 -wine-env=PERF_FILTER=coldcode
# windowed tests
J $P -wine-gui -wine-exe=perfgui-x86_64.exe -wine-timeout=40;           keep gui-dyn
J $P -wine-gui -wine-exe=perfgui-aarch64.exe -wine-timeout=40;          keep gui-native

tests/perf/compare.py native=build/perf/native.log dyn=build/perf/dyn.log interp=build/perf/interp.log
tests/perf/compare.py --md ...        # the same as a Markdown table for this document
```

A run is good when the log has `[perf] done`, no `CHECKSUM MISMATCH` line, and the mode line
that `device-jit-test.sh` prints matches the intent. `-wine-jit-mb=` is the initial pool size
(the pool grows on demand, `docs/perf/jit-pool.md`). The suite takes about 12 s plus Wine's
start in every mode, by construction; `-wine-timeout=90` leaves room.

## 5. Recommended sweep (8 runs, most useful first)

The Mac sweep (section 6) found **no dynarec option that beats the defaults**, so the device
sweep is mostly about establishing the three baselines and the new Box64 build.

| # | run | why / Mac expectation |
|---|---|---|
| 1 | `J` perf-x86_64 | dynarec baseline; first real `coldcode_first` with the dual-mapped pool |
| 2 | `J` perf-aarch64 | native baseline, gives the ratios |
| 3 | `N` perf-x86_64 | interpreter baseline with the box64ec staged today |
| 4 | restage with the new box64ec (section 7), `N` perf-x86_64 | Mac: +7 % (`-O3` build) or +19 % (ThinLTO build) geometric mean |
| 5 | same build, `J` perf-x86_64 | must equal run 1 (Mac: 99-100 %) |
| 6 | `J` perf-x86_64 `-wine-env=BOX64_DYNAREC_BIGBLOCK=3` | Mac: 97 %, no gain; one run to confirm on the device |
| 7 | `J` perf-x86_64 `-wine-env=BOX64_DYNAREC_CALLRET=0` | Mac: `fib_recursive` 58 %, `vcall` 80 %, `sort_qsort` 112 %; confirms the default (2) |
| 8 | `J` perfgui-x86_64 and `J` perfgui-aarch64 (`-wine-gui`) | GDI throughput; the x86-64 one has never run anywhere |

Results template (fill with `tests/perf/compare.py --md`, add the device and build to the caption):

| test | unit | native | dyn | interp | interp new box64ec | dyn new box64ec | dyn BIGBLOCK=3 | dyn CALLRET=0 |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| crc32 | MB/s | | | | | | | |
| ... | | | | | | | | |
| coldcode_first | fn/s | | | | | | | |
| geometric mean | | 100% | | | | | | |

## 6. Box64 study (`vendor/box64`, branch `winios/jit-split`)

### How box64ec is built

CMake `RelWithDebInfo`: `-O2 -g -DNDEBUG`, no LTO, no `-mcpu` for C (the dynarec's assembly
files use `-mcpu=cortex-a76`), SVE off, `-nostdlib`, 16 KB section alignment. Logging is
compiled in, but each check is one compare of a global against the level (default `LOG_NONE`).

`scripts/build-box64-ios.sh` now takes three optional variables; without them the build is
unchanged: `BOX64_OUT=<dir>` (output directory instead of `vendor/box64-build-ios`),
`BOX64_OPT="<flags>"` (replaces `-O2 -g -DNDEBUG`), `BOX64_LTO=1` (ThinLTO).

Measured on the Mac, interpreter, full suite, relative to the build staged today:

| build | geometric mean | CPU-bound tests |
|---|---:|---|
| patch 0009 + `-O3` (`build/box64-host-perf`) | 107 % | +5 to +15 % |
| the same + ThinLTO (`build/box64-host-perf-lto`) | 119 % | +17 to +32 % |

The dynarec is unaffected by either (99-100 %): its time is spent in generated code.
`-mcpu=apple-a14` gave nothing measurable and was dropped. ThinLTO needs two workarounds
(patch 0010, and `-Wl,-u,#sincos`, both in the script) and adds 2 MB of code.

### Settings: how they are passed, defaults, what the Mac sweep showed

Box64 reads its settings with `GetEnvironmentVariableA`, so `-wine-env=BOX64_X=v` works, and
from `%USERPROFILE%\.box64rc` with `[program.exe]` or `[*]` sections (there is no built-in
rc file under Wine). Options declared with `wine=0` in `src/include/env.h` are forced off and
cannot be set: `BOX64_DYNAREC_DIRTY`, `_TBB`, `_NOHOTPAGE`, `_BLEEDING_EDGE`. Do not use
`BOX64_PROFILE=fast`/`fastest`: they turn on `dynarec_dirty`, which is untested under Wine.

Defaults in this build: BIGBLOCK=2, FORWARD=128, CALLRET=2 (3 is lowered to 2), SAFEFLAGS=1,
NATIVEFLAGS=1, FASTNAN=1, FASTROUND=1, STRONGMEM=0, X87DOUBLE=0, WAIT=1, DF=1, ALIGNED_ATOMICS=0,
AVX=2.

Mac sweep, dynarec, `PERF_MS=200`, one run each, geometric mean against the defaults (noise
about 3 %; the suite is SSE2 only, so AVX settings do not show):

| setting | mean | notable |
|---|---:|---|
| `BOX64_DYNAREC_BIGBLOCK=3` | 97 % | nothing above noise |
| `BOX64_DYNAREC_FORWARD=1024` | 100 % | |
| `BOX64_DYNAREC_SAFEFLAGS=0` | 99 % | |
| `BOX64_DYNAREC_CALLRET=1` | 95 % | noisy run, nothing gained |
| `BOX64_DYNAREC_CALLRET=0` | 97 % | fib_recursive 58 %, vcall 80 %, coldcode_warm 66 %, sort_qsort 112 % |
| cost of safer settings: | | |
| `BOX64_DYNAREC_STRONGMEM=1` | 98 % | vm_switch 89 % |
| `BOX64_DYNAREC_SAFEFLAGS=2` | 98 % | vm_switch 82 % |
| `BOX64_DYNAREC_NATIVEFLAGS=0` | 98 % | sort_inline 82 %, int_divmod 88 % |
| `BOX64_DYNAREC_BIGBLOCK=0` | 96 % | int_divmod 61 %, vcall 68 % |
| `BOX64_DYNAREC_FORWARD=0` | 98 % | int_divmod 61 % |
| `BOX64_DYNAREC_FASTNAN=0` + `FASTROUND=0` | 80 % | simd_ps 3 %, simd_pd 15 %, nbody 19 %, mandelbrot 29 % |
| `BOX64_PROFILE=safest` | 69 % | the above together; xorcopy_1M 1 % |

Conclusion: the defaults are already the fast end for this suite. The expensive safety options
are the exact-NaN/rounding pair; an application that needs them loses most of its float speed.

A code reading that did not turn into a gain: `IsAddrElfOrFileMapped()` in `src/os/os_wine.c`
always returns 0, so BIGBLOCK=2 never extends a block across a jump for PE images; BIGBLOCK=3
does. The Mac run shows no benefit from 3, so no code change is proposed.

### Port-specific costs

| item | finding |
|---|---|
| RW alias writes (`JITRW`) | an add of a global delta, no `mprotect` toggling: negligible |
| pool allocation | chunks of 128 KB, then 2 MB: rare |
| icache flush | two `ClearCache` calls per block (jump stub, block), each `dc cvau`/`ic ivau` at a fixed 64-byte stride plus `dsb`/`isb`. Could be merged into one; matters only for cold code, where the device cost is unmeasured |
| TEB through TSD slot 6 | generated code uses `emu->win64_teb`; only the native-call assembly pays `mrs tpidrro_el0` + `and` + two loads per call |
| KUSER redirect | a branch-free adjustment per memory operand in the interpreter: small. Not measured separately |
| CTR_EL0 workaround | `ClearCache` uses a fixed 64-byte line size instead of reading the register: no cost |
| suspend doorbell | the interpreter called `Box64EC_PollSuspend()` (TEB, CPU area, pointer, load) before every instruction. **Fixed** in patch 0009: it tests `emu->suspend_doorbell`, the same word, first. +7 % interpreter on the Mac probe |

### Interpreter

Profile on the Mac (mixed test): `Run` 52 %, `Run660F` 8 %, `GetEx`/`GetEd`/`GetGx`/
`GetECommonEA` 12 % (out of line, they take `&addr`), `fesetround`/`fegetround` 8 % (called
around every SSE scalar operation), `context_to_emu`/`emu_to_context` 4 %. ThinLTO inlines
the operand decoders and the rounding helpers, which is where its gain comes from.
Every x64 to native call from the interpreter converts the whole context both ways (about
150 ns a call on the Mac against 17 ns for the dynarec).

### Examined and rejected (measured, do not repeat)

* **FP status sync on native calls.** A sampling profile puts 66 % of a `gettickcount` round
  trip on `mrs fpsr` in `arm64_ec_fast_resume`. That is an artifact: the instruction waits for
  everything before it to retire and collects the samples. Skipping the FPSR read changed
  nothing; an experiment that skipped all three FPCR/FPSR reads on the call path gained 3-4 %
  on trivial calls. Not worth a change to floating-point state handling.
* **Skipping repeated MXCSR writes in the interpreter's call path**: +2 %, inside the noise.
  Reverted.
* `-mcpu=apple-a14`: nothing measurable.

### Proposals, not implemented

1. Adopt the `-O3` build (section 7). The ThinLTO build is the larger gain for the interpreter
   and the larger risk (whole-program inlining across the assembly boundary); decide after
   runs 4 and 5 pass with 0 checksum mismatches on the device.
2. Per-call overhead of the dynarec (17 ns on the Mac, `gettickcount` 5 % of native) is spread
   over the register save/restore in `arm64_ec_fast_forward`/`fast_resume`; reducing it needs a
   redesign of what is saved, not a tweak.
3. Merge the two icache flushes per block, if device run 1 shows `coldcode_first` matters.
4. Link `wineuikit.drv` as ARM64X in `tests/pe-gui/host/run-wine.sh` so that x86-64 windowed
   programs can run on the Mac.
5. Give the host Wine a `mach_vm_remap`-based `__wine_winios_jit_alloc`: the Mac would then
   exercise the dual-mapped pool, and `coldcode_first` on the Mac would mean something.

## 7. Adopting the new box64ec

Changes in `vendor/box64` (`winios/jit-split`), also as `patches/box64/0009` and `0010`:

* `90dd947` Poll the suspend doorbell without a call in the interpreter (`src/emu/x64run.c`)
* `c914a08` Define `Box64EC_FinishBeginSimulation` under its plain name too
  (`wine/box64ec/module.S`; needed only for ThinLTO)

`patches/box64/0001`-`0008` were regenerated by `git format-patch` and differ only in their
`[PATCH n/10]` subject lines. The next default `scripts/build-box64-ios.sh arm64ec` therefore
re-prepares its source and includes 0009 and 0010.

Device builds, made from the pinned base plus patches 0001-0010 into separate directories
(the staged `vendor/box64-build-ios/arm64ec/box64ec.dll` was not touched):

| file | flags | checks |
|---|---|---|
| `build/box64-ios-perf/arm64ec/box64ec.dll` | `-O3` | no x18 operands, section alignment 0x4000, imports ntdll.dll only |
| `build/box64-ios-perf-lto/arm64ec/box64ec.dll` | `-O3` + ThinLTO | the same |

Neither has run anywhere: a device-address build cannot run on the Mac. The same source and
flags with the host KUSER address (`build/box64-host-perf`, `-perf-lto`) pass the whole suite
in both modes on the Mac with 0 checksum mismatches.

```sh
# stage it (main session only; this is stage-all, which wipes build/wine-runtime)
BOX64EC=$PWD/build/box64-ios-perf/arm64ec/box64ec.dll scripts/stage-all.sh --x64
# rebuild either one
BOX64_OUT=build/box64-ios-perf     BOX64_OPT="-O3 -g -DNDEBUG"             scripts/build-box64-ios.sh arm64ec
BOX64_OUT=build/box64-ios-perf-lto BOX64_OPT="-O3 -g -DNDEBUG" BOX64_LTO=1 scripts/build-box64-ios.sh arm64ec
```

`stage-wine-runtime.sh` copies `$BOX64EC` to `wine/lib/wine/aarch64-windows/xtajit64.dll`.
To go back, stage without `BOX64EC=`.
