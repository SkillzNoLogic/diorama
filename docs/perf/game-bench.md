# Real-game CPU benchmark: Crispy Doom timed demo, and a Box64 settings sweep

Status, 2026-12-22: **Mac only** (Apple M2 Pro, the macOS host Wine, host-built box64ec
`build/box64-host-perf-lto`: `-O3` + ThinLTO, patches as staged). Nothing here has run on the
phone. Mac numbers compare settings with each other; they are **not comparable** with the device
(other CPU, macOS, RWX emulation instead of the dual-mapped JIT pool, and SDL draws with its
software renderer here but with Direct3D on the phone, see 2).

## 1. The benchmark (`tests/games/host-doom-bench.sh`)

Crispy Doom 7.2 x64 (official win64 build) with Freedoom: Phase 2, as `scripts/prepare-doom.sh`
assembles it in `build/games/doom`:

```sh
tests/games/host-doom-bench.sh                         # demo1, 3 runs, dynarec, default Box64 settings
tests/games/host-doom-bench.sh --demo demo2 --runs 5
BOX64_DYNAREC=0 tests/games/host-doom-bench.sh         # interpreter
BOX64_DYNAREC_SAFEFLAGS=0 tests/games/host-doom-bench.sh --label "[sf0]"
tests/games/host-doom-bench.sh -- -noblit              # extra Crispy arguments after --
DOOM_BENCH_WORK=build/other tests/games/host-doom-bench.sh   # a second copy running at the same time
```

* Runs `crispy-doom.exe -iwad freedoom2.wad -timedemo demoN -nosound -nogui` in a fresh copy of
  `build/prefix-template` (APFS clone), `build/wine-host-display` read-only, own wineserver.
* Headless: SDL's `dummy` video and audio drivers, so no window and no display driver (the host
  `wineuikit.drv` is aarch64-only, which is why `tests/perf/host-run.sh` refuses windowed x86-64
  programs). **Wine drops `SDL_VIDEODRIVER` / `SDL_AUDIODRIVER` from the Unix environment**
  (`is_ignored_env_var` in `dlls/ntdll/unix/env.c`), so the script writes them to
  `HKCU\Environment`, which Wine adds to every new process.
* The result: Crispy ends a timed demo with `I_Error("timed %i gametics in %i realtics (%f fps)")`
  (exit status 255 by design; `-nogui` keeps the error box away). One line per run:
  `doom demo2 run 1 gametics 5444 realtics 316 fps 602.97 wall 10.4 exit 255 [label]`.
  A realtic is 1/35 s, so a 5 s demo is quantised to about 0.6 %.
* Freedoom 2 has three demos: demo1 (MAP03, 2664 tics), demo2 (MAP10, 5444 tics, the longest: used
  for the sweep), demo3 (2743 tics). Startup (Wine, prefix, WAD) is about 1.3 s of the wall time
  and not in the fps.
* **Correctness check, and its limit:** a run counts when the demo plays to the end and prints the
  line. The gametic count is the demo's length, so it is the same even if the playback desynced;
  this benchmark does **not** detect a desync (`-statdump` stays empty: the demos don't finish a
  level). The correctness check of the settings is `tests/perf` (checksums), below.
* No Windows ARM64 build of Crispy Doom exists (the 7.2 release has win64 x86-64 zips only), so
  there is no native baseline; a Mac-native build would not be comparable either.

## 2. Baseline

Default Box64 settings (`BOX64_*` unset), 3 runs each, Mac load average 23-37 from other work:

| demo | dynarec fps (median, min-max) | interpreter fps | dynarec / interpreter |
|---|---:|---:|---:|
| demo1 | 520.9 (515.1-520.9) | 7.14 (7.05-7.18) | 73x |
| demo2 | 601.1 (595.4-603.0) | | |
| demo3 | 551.8 (551.8-561.4) | 6.8 (1 run) | 81x |

Where the time goes (`-noblit`: the game runs and renders into its 8-bit buffer but skips
`I_FinishUpdate`, i.e. SDL's 8-to-32-bit blit, texture update and render copy):

| | full | `-noblit` | share of the frame in the SDL blit/present path |
|---|---:|---:|---:|
| dynarec, demo2 | 601 fps (1.66 ms/frame) | 1221 fps (0.82 ms) | 51 % |
| interpreter, demo3 (1 run each) | 6.8 fps | 22.1 fps | 69 % |

On the Mac, SDL draws with its **software renderer** (the dummy driver has no GPU), all of it in
SDL2.dll's x86-64 code. On the phone SDL uses Direct3D (wined3d, native ARM64EC code), so only the
8-to-32-bit palette blit and the texture upload stay in x86-64 code. That is why the Mac
interpreter (7 fps) is slower than the phone's (16.9 fps, docs/m4/device-results.md): read the
`-noblit` column as the closer analogue of the phone's CPU work, and expect settings that only
speed up the blit path to matter less there.

## 3. Box64 settings sweep

Box64 here is upstream main 2026-12-19 + WiniOS patches. Variables are read by box64ec from the
Windows environment (`GetEnvironmentVariableA`) only if `env.h` marks them for Wine: **`DIRTY`,
`NOHOTPAGE`, `TBB`, `BLEEDING_EDGE`, `RDTSC_1GHZ`, `SYNC_ROUNDING`, `NOHOSTEXT` are ignored by
box64ec**, so their rows below are repeats of the baseline (useful as a noise check).
Not supported on box64ec: `CALLRET=3` (uses 2) and `X87DOUBLE=2` (uses 1).

### Doom, demo2, 3 runs per setting (one pass, 23:22-23:52)

Relative to the median of 21 baseline runs (7 triplets spread through the sweep: 584.5 fps).
**Noise: the baseline triplets drifted from 603 to 534 fps (12 %) over the 30 minutes** as the
Mac's load changed; within a triplet usually 0.3-2 %. So single-pass differences under about
5 % are noise; the interesting ones were re-measured interleaved (next table).

| setting (default) | fps | vs base | note |
|---|---:|---:|---|
| baseline | 584.5 | 100 % | 21 runs, 534-603 |
| BIGBLOCK=0 (2) | 643.7 | 110 % | confirmed below: +4-8 % |
| BIGBLOCK=1 | 599.2 | 103 % | |
| BIGBLOCK=3 | 591.7 | 101 % | |
| CALLRET=0 (2) | 582.7 | 100 % | below: 0 to -5 % |
| CALLRET=1 | 599.2 | 103 % | |
| STRONGMEM=1 (0) | 98.2 | **17 %** | 63-106 fps run to run |
| STRONGMEM=2 | 108.0 | **18 %** | 68-145 |
| STRONGMEM=3 | 115.8 | **20 %** | |
| SAFEFLAGS=0 (1) | 678.1 | **116 %** | confirmed below: +10-14 % |
| SAFEFLAGS=2 | 580.9 | 99 % | |
| FASTNAN=0 (1) | 553.9 | 95 % | |
| FASTROUND=0 (1) | 591.7 | 101 % | |
| FASTROUND=2 | 595.4 | 102 % | |
| NATIVEFLAGS=0 (1) | 563.7 | 96 % | |
| X87DOUBLE=1 (0) | 580.9 | 99 % | |
| FORWARD=0 (128) | 562.1 | 96 % | |
| FORWARD=1024 | 601.1 | 103 % | |
| PAUSE=1 (0) | 601.1 | 103 % | |
| WAIT=1 (0 on Windows) | 603.0 | 103 % | |
| DF=0 (1) | 527.8 | 90 % | 15 % spread |
| ALIGNED_ATOMICS=1 (0) | 593.6 | 102 % | |
| NOARCH=1 (0) | 586.3 | 100 % | |
| DIV0=1 (0) | 580.9 | 99 % | |
| MAXCPU=1 / 2 (0 = all) | 568.8 / 570.5 | 97 / 98 % | |
| AVX=0 / 1 (2) | 584.5 / 589.9 | 100 / 101 % | |
| SSE42=0 (1) | 586.3 | 100 % | |
| ignored by box64ec: DIRTY=1, DIRTY=2, TBB=0, NOHOTPAGE=1, BLEEDING_EDGE=0, RDTSC_1GHZ=1 | 579-599 | 99-103 % | noise check |

All runs played to the end (same gametics).

### Doom, interleaved A/B (00:00-00:13): 4 rounds, each round runs every setting once per demo

| setting | demo1 | demo2 | demo3 |
|---|---:|---:|---:|
| baseline (fps, spread of 4) | 519.5 (2.2 %) | 592.7 (4.4 %) | 530.7 (7.7 %) |
| SAFEFLAGS=0 | **110.5 %** | **112.8 %** | **113.8 %** |
| BIGBLOCK=0 | 104.1 % | 106.5 % | 107.7 % |
| BIGBLOCK=0 + SAFEFLAGS=0 | 103.2 % | 105.9 % | 110.3 % |
| CALLRET=0 | 97.3 % | 95.4 % | 100.2 % |

With `-noblit` (demo2, 3 interleaved pairs) baseline and SAFEFLAGS=0 are the same: 1213-1221 fps
both. **The SAFEFLAGS=0 gain is entirely in SDL's blit/present path** (x86-64 SDL2.dll code with
many small calls), not in Doom's own game and renderer code. How much of it is left on the phone,
where most of that path is Direct3D, is unknown.

### tests/perf (`perf-x86_64.exe`), one run per setting

Geometric mean of 37 tests (all but `setevent_wait` and `createevent_close`, which are
wineserver round trips and move 2-4x between runs here), relative to the per-test median of 4
baseline runs. **Noise: the 4 baselines are 96, 98, 101, 102 %**; single tests move up to
±10 % (one baseline had `memset_1M` at 62 %). **Every run: exit 0, 0 checksum mismatches.**

| setting | geomean | biggest effects |
|---|---:|---|
| BIGBLOCK=0 | **87 %** | int_divmod 59 %, vcall 64 %, memcpy_small 66 % |
| BIGBLOCK=1 | **84 %** | memset_small 39 %, xorcopy_1M 41 %, memcpy_small 42 % |
| BIGBLOCK=3 | 103 % | |
| CALLRET=0 | 98 % | fib_recursive 57 %, coldcode_warm 74 % |
| CALLRET=1 | 103 % | |
| SAFEFLAGS=0 | 104 % | re-measured, 3 interleaved pairs: 99-101 % against baselines 99-101 %; vm_switch 90-93 % every time |
| SAFEFLAGS=2 | 101 % | |
| STRONGMEM=1 | 93 % | memset_1M 69 %, vm_indirect 82 % |
| FASTNAN=0 | **79 %** | simd_ps 15 %, simd_pd 15 %, nbody 19 % |
| FASTROUND=0 | **89 %** | simd_ps 5 %, xorcopy_1M 67 % |
| NATIVEFLAGS=0 | 98 % | sort_inline 80 %, int_divmod 81 % |
| X87DOUBLE=1 | 100 % | |
| FORWARD=0 | 99 % | int_divmod 61 % |
| FORWARD=1024 | 101 % | |
| DF=0 | 96 % | virtualalloc_free 60 %, vcall 79 % |
| BIGBLOCK=0 + SAFEFLAGS=0 | 98 % | int_divmod 62 %, vcall 69 % |
| PAUSE=1, WAIT=1, MAXCPU=1, AVX=0, NOARCH=1, ALIGNED_ATOMICS=1 | 100-102 % | noise |

### What STRONGMEM costs, and why

`STRONGMEM=1` makes the Doom demo 5-6 times slower and erratic (63-145 fps between runs), against
7 % on tests/perf. A profile of the run (`sample`) has most samples in one translated loop;
disassembled with lldb it is SDL's 32-bit pixel copy (`and w12, w12, #0xffffff`, one store per
pixel) with a `dmb ishld` before and a `dmb ishst` after every store. On the M2 a DMB waits for the
core's outstanding memory traffic, so its cost depends on what the loop and the machine are doing.
Any program that runs a store-heavy loop pays this, so STRONGMEM must stay 0 by default and be a
per-program last resort for programs that break without it (docs/IDEAS.md section 10).

## 4. Recommended settings

**Defaults for every program: Box64's own** (`PerformanceProfiles.defaults` is empty). Nothing
was better on both benchmarks by more than the noise:

* Keep `STRONGMEM=0`, `FASTNAN=1`, `FASTROUND=1`, `NATIVEFLAGS=1`, `DF=1`, `CALLRET=2`,
  `BIGBLOCK=2`: each alternative costs 5-80 % somewhere.
* Within noise, not worth a change without phone data: `BIGBLOCK=3`, `CALLRET=1`, `FORWARD=1024`,
  `WAIT=1`, `PAUSE=1` (+1-3 % on one benchmark at most).
* `SAFEFLAGS=0`: +10-14 % on the Doom demo, no change on tests/perf (`vm_switch` -8 %), 0 mismatches, but it
  assumes no code keeps flags across a CALL/RET. Compiled C/C++ doesn't; hand-written assembly,
  packers and DRM can. Per program, not a default.

**Per program (built in, App/Models/PerformanceProfile.swift):** Crispy Doom, Crispy Doom
truecolor, Chocolate Doom: `BOX64_DYNAREC_SAFEFLAGS=0`. `BIGBLOCK=0` also helped Doom (+4-8 %) but
cost 13 % on tests/perf and was worse combined with SAFEFLAGS=0, so it is not in the profile.

## 5. Per-program settings in the app (compiled only)

`App/Models/PerformanceProfile.swift`: `PerformanceProfiles.programs`, a table keyed by the
program's file name like the touch-control profiles (`BuiltinProfiles.programs`), plus a
program's own settings, `WinProgram.box64Settings` (saved in `bottle.json`; text such as
`BIGBLOCK=3 STRONGMEM=1`, with or without the `BOX64_` / `BOX64_DYNAREC_` prefix, checked against
the names and ranges box64ec accepts). Order, lowest first: Box64's defaults, `defaults`, the
built-in profile, the program's own settings, `-wine-env=K=V` (already in the environment, never
replaced). `WineSession.launch` sets them with `setenv(…, 0)` before Wine starts and logs
`run: Box64 settings BOX64_DYNAREC_SAFEFLAGS=0` to the diagnostic log. Without JIT, wi_wine sets
`BOX64_DYNAREC=0` over all this and the dynarec settings don't matter.

* Launch argument: `-run-box64=<settings>` saves the program's own settings and uses them for
  this run (empty clears them). There is no UI yet (App/Views was not touched).
* Host test: `tests/games/profiles/run.sh` (lookup by name, parsing, order, and every accepted
  name checked against `vendor/box64/src/include/env.h`, including that box64ec reads it: it found
  `BOX64_SYNC_ROUNDING`, which box64ec ignores).
* Built for the device (`xcodegen generate`, `xcodebuild … -destination generic/platform=iOS
  CODE_SIGNING_ALLOWED=NO`): BUILD SUCCEEDED, no new warnings. **Not installed or run.**

The environment reaches every x86-64 process of the run, not only the program the profile is
for (a launcher and its game get the same settings). box64ec has a per-process mechanism too:
it reads `%USERPROFILE%\.box64rc` (here `C:\users\winios\.box64rc`) and applies the `[name.exe]`
section of each process it starts; checked on the Mac with `[crispy-doom.exe] BOX64_LOG=1`.
Note that rc entries are applied **after** the environment and win over it.

## 6. What needs the phone

1. The Doom profile: `-run-bottle=games … '-run-args=-iwad freedoom2.wad -timedemo demo2 -nosound'`
   with JIT, with and without `-wine-env=BOX64_DYNAREC_SAFEFLAGS=1`, also with `-noblit`. Played
   normally the game is held at 35 tics, so the gain, if any, shows as CPU time (the RunHook
   "still running … cpu" lines), heat and battery, not as fps.
2. tests/perf with `BOX64_DYNAREC_SAFEFLAGS=0` (mismatches) and `STRONGMEM=1` (is the DMB cost as
   high on the A-series?).
3. `BIGBLOCK=0` on Doom: smaller blocks mean more blocks to translate; on the Mac each new block
   costs two signals (RWX emulation), on the phone the dual-mapped pool costs less, so the result
   may differ.

## 7. Raw results

`tests/games/host-results/`: `dynarec-default.txt`, `interp-default.txt`, `sweep1.txt` (one pass,
demo2), `ab1.txt` (interleaved), `noblit.txt`, `perf-sweep/` (tests/perf, one file per setting,
read with `tests/perf/compare.py`), `perf-sf0-ab/` (tests/perf, baseline and SAFEFLAGS=0 interleaved).
Other agents ran their own builds and benchmarks on the same Mac during these runs (load average
20-40), which is part of the noise quoted above.
