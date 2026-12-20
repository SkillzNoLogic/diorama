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

The ThinLTO build is now what `stage-wine-runtime.sh` stages when it exists
(`BOX64_OUT=build/box64-ios-perf-lto BOX64_OPT="-O3 -g -DNDEBUG" BOX64_LTO=1 scripts/build-box64-ios.sh arm64ec`).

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
