# Performance on the device (2026-12-20, iPhone 18 Pro, iOS 27.0.1)

`tests/perf` (docs/perf/benchmarks.md), one run each. Native = `perf-aarch64-64k.exe` with no debugger;
dyn = `perf-x86_64.exe` with the Mac lldb attached (Box64 dynarec); interp = the same exe with no
debugger (Box64 interpreter). Box64 here is the plain `-O2` build. 0 checksum mismatches in every run.

```
test                unit         native   dyn  interp
crc32               MB/s          627.4   63%    5.0%
sha256              MB/s          384.0   99%    0.8%
int_divmod          it/s       876.81 M   65%    0.9%
sort_qsort          sorts/s      13.6 k  9.9%    3.7%
sort_inline         sorts/s      22.2 k   84%    4.2%
fib_recursive       calls/s   1418.65 M   55%    1.4%
vm_switch           ops/s     1879.03 M   28%    0.5%
vm_indirect         ops/s     1037.54 M   56%    1.0%
vcall               calls/s   1446.29 M   56%    1.0%
nbody               steps/s     43.81 M   62%    0.5%
mandelbrot          frames/s     56.9 k   35%    0.8%
libm                calls/s    278.81 M   24%    2.9%
simd_int            MB/s         14.5 k   82%    0.5%
simd_ps             MB/s         43.8 k   73%    0.5%
simd_pd             MB/s         45.1 k   88%    0.5%
memcpy_1M           MB/s         71.6 k  102%     98%
memset_1M           MB/s        141.4 k   92%     99%
strlen_1M           MB/s         4675.9  100%    100%
xorcopy_1M          MB/s         71.8 k  100%    0.9%
memcpy_small        calls/s    231.69 M   32%    2.5%
memset_small        calls/s    621.12 M   13%    1.0%
strlen_small        calls/s     99.88 M   55%    7.5%
malloc_free         pairs/s     56.75 M   37%    5.5%
heapalloc_free      pairs/s     59.40 M   41%    5.4%
virtualalloc_free   pairs/s     217.1 k  152%    136%
gettickcount        calls/s   1635.16 M  5.5%    0.7%
getcurrentthreadid  calls/s   1634.36 M  5.5%    0.7%
critsec             pairs/s    145.58 M   24%    3.9%
qpc                 calls/s     69.95 M   61%     13%
ntqpc               calls/s     70.58 M   12%    5.9%
setevent_wait       pairs/s     174.3 k  102%     99%
createevent_close   pairs/s     176.3 k  101%     85%
writefile_nul       calls/s      2.31 M   97%     74%
readfile_tmp        calls/s      1.79 M   94%     75%
snprintf_int        calls/s     10.20 M   85%     21%
snprintf_float      calls/s      6.03 M   87%     30%
mbtowc_utf8         calls/s      7.83 M   92%     47%
coldcode_first      fn/s        15.94 M  2.1%     55%
coldcode_warm       fn/s       161.96 M   45%    5.5%
geometric mean                     100%   46%      5%
```

Reading it:

- Dynarec: 46 % of native overall, 28 to 99 % on CPU-bound code, at native speed wherever the
  time is spent inside Wine (files, events, formatting).
- Interpreter: about 1 % of native on CPU-bound code, 75 to 100 % on Wine-bound work. Fine for
  programs that mostly wait for input and call Windows (Notepad++ opens a 585 KB XML file with
  syntax colouring in about 2 s), hopeless for anything that computes.
- `gettickcount` / `getcurrentthreadid` at 5.5 % under the dynarec: the cost of one call from
  x86-64 code into ARM64EC code and back (about 11 ns), the floor for every API call.
- `coldcode_first` under the dynarec (2.1 %): about 3 us to translate and run a small function
  for the first time.

## Box64 builds (interpreter and dynarec, geometric mean against the -O2 build)

| Build | Interpreter | Dynarec | Mismatches |
|---|---|---|---|
| `-O3` + patch 0009 (`build/box64-ios-perf`) | 110 % | 100 % | 0 |
| `-O3` + ThinLTO + 0009/0010 (`build/box64-ios-perf-lto`) | 119 % | 99 % | 0 |

| the same + `-mcpu=apple-a12` (`build/box64-ios-perf-lto-a12`), 2026-12-21 | 126 % (106 % of the row above) | 99 % | 0 |

The `-mcpu=apple-a12` row, against the ThinLTO build in the same session (two runs, within 1 point
of each other): crc32 119 %, vcall 117 %, int_divmod 116 %, vm_switch 115 %, fib_recursive 114 %,
sha256 113 %; tests that spend their time in Wine do not move. `-mcpu=apple-a13` gave less (101 %
overall, 103 to 109 % on the same tests). A12 is the oldest chip iOS 26 runs on, so nothing is lost.

The A12 build is what `stage-wine-runtime.sh` stages when it exists, then the plain ThinLTO one
(`BOX64_OUT=build/box64-ios-perf-lto-a12 BOX64_OPT="-O3 -g -DNDEBUG -mcpu=apple-a12" BOX64_LTO=1 scripts/build-box64-ios.sh arm64ec`).

### Box64 dynarec settings (2026-12-21, ThinLTO build, one run each, debugger attached)

| Setting | Geometric mean vs native | Tests that moved by more than 3 points |
|---|---|---|
| defaults (`CALLRET=2`, `BIGBLOCK=2`, `SAFEFLAGS=1`) | 45 % | |
| `BOX64_PROFILE=fast` | 39 % | fib_recursive 55 to 23 %, vm_indirect 56 to 16 %, vcall 54 to 33 %, vm_switch 28 to 15 %, sha256 97 to 80 % |
| `BOX64_DYNAREC_SAFEFLAGS=0` | 45 % | none |
| `BOX64_DYNAREC_BIGBLOCK=3` + `FORWARD=1024` | 45 % | none |
| `BOX64_DYNAREC_CALLRET=1` | 45 % | vcall 54 to 50 % |

The defaults stay. The "fast" profile is slower here; which of its settings costs the calls
(`STRONGMEM=1` or `DIRTY=1`; the other three are ruled out by their own rows) was not separated.
No checksum mismatches in any run. Logs: `build/perf/dyn-{base2,fast,safeflags0,big3,callret1}.log`.

What the settings cannot move is the cost of leaving the emulator: `sort_qsort` (10 %),
`memset_small` (13 %), `gettickcount` (6 %), `ntqpc` (13 %) are all calls from x64 code into
Wine's native DLLs, about 10 ns per call.

## Native ARM64 programs under JIT: the fault port (2026-12-21)

With a debugger attached every SIGSEGV is a round trip through it, about 9 ms over USB lldb.
MSVC-built ARM64 code faults for each TEB access through x18, each read of KUSER_SHARED_DATA and
each store to a 16 KB page shared by code and data. `patches/wine/apps/0010` gives each Wine
thread its own Mach exception port for EXC_BAD_ACCESS; one thread emulates these three kinds of
fault from the message and resumes the thread, and refuses everything else (which then becomes a
signal as before). Only installed when a debugger is attached; `WINIOS_NO_FAULT_PORT=1` turns it off.

Notepad++ 8.9.9.1 ARM64 with its plugins (bottle `npp-arm64`), Mac lldb attached, same build:

| | Fault port off | Fault port on |
|---|---|---|
| Driver starts after launch | 4.7 s | 0.8 s |
| First window after the driver starts | 13.2 s | 1.6 s |
| Launch to first window | 17.9 s | 2.4 s |
| Faults that went through the debugger in the first 3 s of Wine | all | 0 of 2048 (1418 TEB, 4 shared data, 626 stores) |
| Complete window (toolbar, status bar) | not yet at 40 s | at the 10 s picture |

Checked after the change, debugger attached: crash tests (null and SEH, x64 and ARM64) behave as
before, the CPU benchmark is unchanged (46 % of native, 0 mismatches, no faults at all), x64
Notepad++ starts in 1.19 s and takes typed text. With no debugger nothing changes (not installed).

## CPU use of an idle program (2026-12-21, no debugger, 1206 x 2334)

From the hook's `run: still running after N s, cpu X s` lines (whole app, all threads), window
open and untouched from 6 s to 41 s:

| Program | CPU time by 6 s | CPU while idle |
|---|---|---|
| Notepad++ x64 (Box64 interpreter) | 1.13 s | 3.1 % of one core (1.07 s in 35 s) |
| Wine Notepad (native) | 0.46 s | 1.8 % of one core (0.62 s in 35 s) |

Nothing spins: the display is only composed when a window changes.

## Notepad++ opening a 2 MB C file: three ways to run it (2026-12-21)

`-run-args=D:\big-test.c` (20,000 lines), 1206 x 2334, from the hook's status lines 6 s after the
start (file loaded and coloured in all three):

| Build and mode | CPU time by 6 s | Memory (iOS footprint) | Left before iOS would end the app |
|---|---|---|---|
| x64, no JIT (Box64 interpreter) | 4.87 s | 204 MB | 5940 MB |
| x64, JIT (Box64 dynarec) | 1.87 s | 308 MB (24 MB of it code cache) | 5836 MB |
| ARM64, JIT (native code, fault port) | 1.40 s | 199 MB | 5945 MB |

Memory is no concern on this phone (about 6.1 GB allowed). With JIT on, the ARM64 build of a
program is the one to pick when there is one.

## Wine built for A12 and newer (2026-12-21)

All of Wine (Windows DLLs and Unix libraries, 8799 objects, 289 s) rebuilt with
`-mcpu=apple-a12`; `scripts/build-wine-ios.sh` now does this by default (`WINE_CPU=` turns it
off). The old build was generic ARMv8.0, where every `Interlocked*` operation is a
load-exclusive/store-exclusive loop; A12 has single-instruction atomics.

`-winedebug=err+all`, against the 2026-12-20 table at the top (same phone, same test programs):

| Test | Native 12-20 | Native now | Dynarec 12-20 → now | Interpreter 12-20 → now |
|---|---|---|---|---|
| critsec (enter + leave) | 145.6 M/s | 404 M/s (278 %) | 24 → 27 % | n/a → 5.1 % |
| heapalloc_free | 59.4 M/s | 85 M/s (143 %) | 26 → 51 % | n/a → 7.5 % |
| malloc_free | 56.8 M/s | 77 M/s (135 %) | 26 → 41 % | n/a → 7.6 % |
| mbtowc_utf8 | 7.8 M/s | 13.7 M/s (175 %) | 90 → 150 % | n/a → 67 % |
| geometric mean, all 39 tests | 100 % | 101 % | 46 → 47 % | 5 → 7 % |

(The percentages in the two right columns are against the 12-20 native numbers. The interpreter
column also contains the Box64 build changes above.) Tests that are pure computation in the test
program do not move; what moves is everything that goes through Wine's locks and heap, which is
most of what a real program does between its own instructions. 0 checksum mismatches.

Checked on the rebuilt Wine: crash tests (null and SEH, x64 and ARM64), Notepad++ x64 without
JIT (type, Find, Save As, Alt+F4; first window 0.44 s), Notepad++ x64 and ARM64 with JIT,
Minesweeper, SumatraPDF, PuTTY.

**Benchmark runs need `-winedebug=err+all`.** Without it the `-wine-hello` path uses
`err+all,warn+all,+loaddll,+module,+process`, and `warn+heap` makes Wine's heap check every block
and stop using its fast small-block allocator: malloc/free pairs drop from 77 M/s to 25 M/s.
Bottle runs from the app use `+loaddll` only and are not affected. Tonight's Box64 comparisons
(settings sweep, `-mcpu` builds) were all run with the verbose default, so they compare like with
like, but their heap rows are low.

## JIT code cache: smaller grow steps (2026-12-21)

Every time the code cache grows, the debugger stops the whole app while it prepares the pages
(0.5 to 0.7 ms per page over USB). The launcher's defaults were 8 MB steps, started when less than
6 MB was free: with the 8 MB start that fired during start-up and prepared 24 MB for a program
that uses 10. Now 4 MB steps when less than 3 MB is free (`-wine-jit-chunk-mb`, `-wine-jit-low-mb`).

x64 Notepad++ with JIT, two runs each, same build:

| | 8 MB steps below 6 MB (before) | 8 MB steps below 3 MB | 4 MB steps below 3 MB (now) |
|---|---|---|---|
| First window after the display starts | 1.35, 1.44 s | 1.47, 1.55 s | 1.17, 1.29 s |
| App stopped for growing | 0.71, 0.84 s (2 stops) | 0.43, 0.45 s (1 stop) | 0.46, 0.50 s (2 stops) |
| Longest stop | 0.43, 0.47 s | 0.43, 0.45 s | 0.24, 0.25 s |
| Prepared for 10.1 MB of code | 24 MB | 16 MB | 16 MB |

Opening the 2 MB C file at start: first window 1.47 and 1.60 s before, 1.36 and 1.39 s now;
stopped 0.83 s before, 0.50 s now. After the change, as the default: x64 Notepad++ 1.20 s,
ARM64 Notepad++ and SumatraPDF start and exit normally, no allocation had to wait.

The size prepared before Wine starts stays at 8 MB. Smaller only moves the same work into
start-up (x64 Notepad++, launch to first window: 8 MB 2.48 s, 4 MB 2.59 s, 1 MB 2.69 s; prepared in
total 16 to 17 MB either way). A native ARM64 program never uses this cache (0.0 MB used), so
its 0.34 s are wasted; `-wine-jit-mb=1` does not save them because the cache then grows ahead at
once (0.07 + 0.23 s). Saving them needs the pool to wait for the first allocation before it grows
ahead (`docs/IDEAS.md`).

Also tried: `PRIME=pair-raw` (one packet for two pages, sent without lldb's memory layer) is no
faster than the default `pair` on this phone: 0.51 to 0.72 against 0.53 to 0.72 ms per page. The
time is in the phone's debug server, not in the number of USB round trips.

## JIT code cache (docs/perf/jit-pool.md)

| | Before | Now |
|---|---|---|
| Priming before a GUI program starts | 32 MB, 2.0 to 2.4 s | 8 MB, 0.36 s |
| Priming speed over USB lldb | 1.42 ms/page (`byte`) | 0.70 ms/page (`pair`: one 2-byte write across a page boundary primes both pages) |
| Ceiling | 32 MB, then allocation fails | grows in 8 MB chunks to 256 MB, primed ahead of need |

`-spike=jitapi`, `-spike=jitapi-grow` and `-spike=prime-modes` pass on the device (all pages run in
every prime mode). Notepad++ uses 10 MB of translated code by the time its window is up, so it
grows once or twice during startup (0.2 to 0.4 s each, all threads stopped while the debugger writes).

## Startup of Notepad++ (first window on screen, after the display driver starts)

| Mode | Time |
|---|---|
| No debugger (interpreter) | 0.43 to 0.51 s |
| lldb attached (dynarec) | 0.9 to 1.5 s, plus 0.36 s priming before Wine starts |

With a debugger attached every signal and every priming stop goes through lldb over USB; the
interpreter has none of that, which is why a light program starts faster without JIT.

## Windowed work (`perfgui`, GDI and USER)

```
test                   unit       native   dyn  interp
fillrect_mem           calls/s    3.04 M   96%     61%
textout_mem            calls/s    1.57 M   97%     81%
shapes_mem             calls/s    24.4 k  101%    101%
bitblt_mem_mem         calls/s   249.8 k  180%    153%
fillrect_win           calls/s    2.93 M   96%     62%
textout_win            calls/s    1.52 M   97%     82%
bitblt_mem_win         calls/s   206.9 k   99%     97%
paint_roundtrip        paints/s   38.4 k   99%     98%
postmessage_peek       msgs/s    185.7 k   99%     83%
sendmessage            msgs/s    15.59 M   60%     23%
getdc_release          pairs/s    1.78 M   95%     76%
brush_create_delete    pairs/s   23.49 M   64%     21%
window_create_destroy  pairs/s    5528.4  100%    100%
geometric mean                      100%   96%     71%
```

Drawing, text and window messages run in Wine's own ARM64 code, so they barely depend on how the
program's x86-64 code is executed: 96 % of native with the dynarec, 71 % interpreted. This is why
Notepad++ and PuTTY feel usable with no JIT at all, and why only a program's own computation
(parsing, compression, game logic) needs the dynarec.

## Screen size and Windows scaling (2026-12-21)

Bottle runs in the "fit" modes now use the screen's own pixels (1206 x 2334 upright, 2250 x 960 in
landscape on this phone) with Windows scaling at 200 % (`WINIOS_DPI=192`, `WineSession.displayPlan`).
Before, the choice was a 402-pixel-wide desktop (too narrow for desktop programs) or an 804-pixel
one at 96 DPI (text 6 pt high). Programs without DPI support are scaled 2x by Wine; taps still land
on the right pixel (checked with `wingui`).

| Check (Notepad++ x64, no debugger, 1206 x 2334 at 200 %) | Result |
|---|---|
| First window after the display driver starts | 0.40 to 0.44 s (same as at 804 x 1556) |
| Copying a changed frame into the front buffer | about 0.1 ms per present |
| 60 Page Down keys at 20 per second through a 2 MB C file with syntax colouring | 67 presents in the 3 s: every page is drawn, no backlog |

So the larger desktop costs nothing noticeable for this kind of program, even interpreted.
