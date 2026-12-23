# Speed, stability, memory and usability: what Diorama can take from the FEX-based ports

Speed-scout, 2026-12-23. Reading only: nothing was built, run or tested; the phone was not touched; nothing in the repository was changed.

Paths: `W` = vendor/wine, `B` = vendor/box64 (patched copy: build/box64-ios-perf-lto-a12/src), `PP` = peers/src/playport, `PH` = peers/src/Porthole, `MA` = peers/src/madeira.
Marks: **[code]** read in source; **[their figure]** measured by them, not reproduced; **[claim]** documentation only; **[inference]** my conclusion.

## 0. Main result

Box64 already contains the ordering method that FEX uses (LRCPC2: LDAPUR/STLUR instead of separate barriers). It is switched off in our build because Box64 reads the CPU features from registry values that are never written on iOS. So every STRONGMEM trial so far used the slower and weaker barrier variant. Turning LRCPC2 on and testing STRONGMEM=1 is small work, and is the best next test for both the sword bug and the price of ordering. That it fixes the bug is not shown.

## 1. FEX or Box64

### 1.1 Memory ordering

FEX's defaults in PP: TSO on for integer loads/stores, half barriers on, vector and memcpy TSO off (PP docs/evidence/2026-09-28-fex-memory-ordering.md). With LRCPC2 each non-stack integer load is LDAPUR and each store STLUR (stack-performance-analysis, C13).

[their figure] LRCPC2 against the older form: 17.55 -> 16.77 M instructions per frame on the main thread (-4.7 %). Vector TSO: +4-5 % instructions, about 4 % fps in Witcher 3.
[their figure, one run] Hollow Knight (Unity, Mono) with TSO off hung on entering a new game (2026-09-26-hk-power-budget.md:49). Other TSO-off runs did reach its title scene, drawn black because of a different setting (2026-10-13-a12-profile-mono-smc.md). So this suggests ordering matters to Unity/Mono; it is one run.

Box64 [code]:

- `B/src/dynarec/arm64/dynarec_arm64_pass0.h:45`: LRCPC forms are used if `strongmem && lrcpc && lrcpc2 && uscat`; at :55-57 the separate barriers are then dropped for that instruction.
- `B/src/os/hostext_wine.c`: `lrcpc`/`lrcpc2` come only from `CP 4031` under `HKLM\HARDWARE\DESCRIPTION\System\CentralProcessor\0`. In Wine, wineboot writes it. We don't run wineboot, and our prefix template has no `CP 40xx` value.
- `uscat` is on already (patch 0031 plus wine apps/0042).
- docs/m5/misaligned-atomics.md section 10 also says LRCPC stays off.
- docs/IDEAS.md "Tried 2026-12-21": the registry values were tried, but with default STRONGMEM=0, where LRCPC is hardly used, and without knowing whether Box64 read them. That result says nothing about STRONGMEM=1.
- `box64ec_init.c:93-97` now prints the detected features with `BOX64_LOG=1`, so this can be checked.

Our known cost of STRONGMEM=1 (docs/perf/game-bench.md: Doom at 17 % of baseline speed, tests/perf at 93 %) was therefore without LRCPC2. The cost with it is unknown.

Fault risk: LDAPUR/STLUR crossing 16 bytes faults. `box64ec_exception.c` `handle_misaligned_lrcpc` patches the instruction once and our JITRW alias is used. With a debugger attached each such fault is slow (about 9 ms, misaligned-atomics.md) and a game can cause thousands at its start, so measure with the debugger detached.

Vector accesses are ordered only with LRCPC3; FEX leaves them unordered by default too.

**Hardware TSO:** no usable route found. PP docs/ARCHITECTURE.md:27 calls FEX's prctl route Linux-only, and fex-port/0030 does not advertise it. Our IDEAS.md says the same. Nobody documents a phone test.

### 1.2 Unity and volatile metadata

- Box64 parses PE volatile metadata, and for `unityplayer.dll` turns on fences at displacements 0x80, 0x84, 0xc0, 0xc4 (`B/wine/box64ec/box64ec_memory.c:289-345`, `B/src/tools/volatile_fences.c:22,160`).
- Inside ranges with metadata only the listed instructions are ordered, whatever STRONGMEM says.
- Mono JIT code and DLLs without metadata get no ordering at STRONGMEM=0 apart from the Unity offsets. [inference] This is the gap that fits the sword bug.
- On Linux Box64 itself applies STRONGMEM=1 to UnityPlayer.so and BIGBLOCK=0 STRONGMEM=1 to MonoBleedingEdge (`B/src/librarian/library.c:374-390`). Neither rule reaches box64ec.

### 1.3 Self-modifying code and 16 KB pages

- FEX turns page tracking off once it recognises Mono's backpatcher (fex-port/0048, fex/0040). Before the fix a run had 9,357 access violations, after it 2 (a12-profile-mono-smc.md) [their figure]. The shortcut had broken another game, Duck Paradox, and was later limited.
- They list as open: x64 code beside writable data in one 16 KB page can run stale (2026-10-13-smc-host-page.md: 914,382 of 928,900 calls).
- Ours covers this: box64/0004 keeps 4 KB protections, 0051 stops linking blocks that can't be protected (own test: 300 of 600 stale before, 0 after). No port needed. Their test case is worth writing again ourselves.

### 1.4 x18, calls and returns

- x18: they patch instructions with trampolines. We build without x18 and read the TEB through TPIDRRO_EL0. Ours is simpler; nothing to take.
- Calls into Wine: they measured about 520,000 x64-to-EC transitions a second in RDR2, 145,000 of them critical sections (wine-pe/0050). Critical-section stubs plus a batch of FEX transition changes gave +9-12 % fps per E-core GHz and -5 to -11 % power [their figure].
- Returns: fex/0057 returns from native code with a real RET so the CPU's return predictor stays paired; 22 -> 10 instructions. We have CALLRET=2 and patches 0011/0012. Check that the *EC return path* is paired too; not checked here.
- fex/0071 replaces the image lookup by a hash probe and drops one barrier per transition using an asymmetric barrier. Idea only.

### 1.5 FEX as a second translator: not now

They have no measurement of FEX against Box64 or native, so our "about half of native" can't be compared. Their visible advantages are default ordering, a disk cache and cheaper transitions, all possible in Box64.

Cost: L. xtajit64.dll from FEX needs our JIT memory, TEB access, 16 KB page and exception work again: fex-port has 64 patches, plus PP's own fex series. `vendor/fex` exists in our tree; I did not inspect it.

Look again only if LRCPC2 ordering turns out slow or a game fails in Box64 alone.

Licence: upstream FEX is MIT, Madeira's changes are GPL-3.0-or-later. Upstream FEX code can go into our MIT Box64 series with its notice; from Madeira's and Playport's patches only the idea, written anew.

## 2. Wrong physics or timing in Unity

Baseline: 16 of 46 starts bad (steam.md section 11) plus 2 of 2 on 12-23 (section 13); one setting changed 2 of 16; all strict 0 of 9.

| Suspect | What our code does | Judgement and check |
|---|---|---|
| Ordering | None in Mono JIT code at STRONGMEM=0 | Best fit for a random fault. Test 1 below |
| DAZ/FTZ | `emit_ldmxcsr` (dynarec_arm64_helper.c:589-622) changes only rounding unless SSE_FLUSHTO0=1; flush bits reach FPCR at the next native call | Real difference from x86, but mostly the same on every start. Log MXCSR per thread, run SSE_FLUSHTO0=1 |
| DAZ alone | `W/dlls/ntdll/unwind.h:81-103` maps DAZ to FPCR bit 19 (FZ16), never to FIZ (bit 0) | DAZ without FTZ has no effect on normal floats. Set FIZ where FEAT_AFP exists. In PP Hollow Knight draws black without AFP unless FIZ follows DAZ |
| QPC | mach_continuous_time in 100 ns units, 10 MHz (`W/dlls/ntdll/unix/sync.c`) | Consistent with the server. Not suspicious |
| RDTSC | raw cntvct_el0 with cntfrq_el0 (`B/src/os/freq_wine.c`) | Runs apart from QPC after device sleep only. Print both over 10 s once |
| Priorities | `apply_thread_priority` sets Mach QoS tiers and precedence (`W/server/thread.c:241-330`) | Can change start order. Trial with it disabled |
| Start order | Not examined at run time | BOX64_MAXCPU=1 only changes the *reported* count, so Unity makes fewer workers; useful as a race indicator, not proof |

Test 1, alternating arms so heat affects all equally, debugger detached, at least 30 starts each:

- A: normal
- B: STRONGMEM=1 without LRCPC2 (what was tested so far)
- C: STRONGMEM=1 with LRCPC2
- D: SSE_FLUSHTO0=1

At a true rate of 35 %, 0 bad in 10 starts still happens about 1 % of the time and 2 or fewer in 16 about 5 %. The base rate is itself an estimate from 46 starts, so "2 of 16" is a hint, not evidence of an improvement. In the log of one start look for the LRCPC2 feature, "Parsing volatile metadata" and "Detected UnityPlayer.dll".

## 3. Memory

- **Swap tier.** Large guest allocations come from a shared mapping of a temporary file and don't count toward the iOS limit (MA docs/madeira.cfg.example:8-22; PH patches 0073, 0079-0081). [their figure] Sons of the Forest: 4 GB in the file at a 2.4 GB footprint. Loading became slower: 970-1160 s with a 1 MB threshold against 630-780 s with 8 MB. Opt-in, only for large blocks, never for JIT memory.
- **Memory from an extension.** PP maps purgeable memory made by a helper extension; the helper is charged, not the app. Physical memory is then the limit: with 5,376 MiB granted the phone had 110 MiB free and its memory level fell from 47 to 17 (2026-10-14-donor-memory-scale.md). Risky for other apps; not for us now.
- **Told size.** PP decision 0105 tells the game a RAM/VRAM size by phone class (12 GB: 8,192/2,304 MiB; 8 GB: 6,144/2,048; 6 GB: 3,072/1,024). Cheap; base ours on os_proc_available_memory at start.
- **Our position.** Deepest Sword with Steam: 1.26 GB against a limit of about 6.1 GB. Address space is the tighter resource (Steam's web helper still failed to get 32 GB, steam.md section 13). So none of this is urgent.
- **Code cache on disk.** FEX's is on by default: 99.99 % of blocks reused on a warm start, first frame 1.5-2 s earlier in Witcher 3, about 83 MB per first minute, no fewer hitches [their figure]. Box64 has DynaCache, but box64ec builds only `dynacache_reloc.c` (`B/wine/box64ec/CMakeLists.txt:112`) and env.c excludes WIN32. Effort M-L. The key must include every codegen setting, CPU features and the build.

## 4. Threads and synchronisation

- Ours: Windows priorities become Mach QoS tiers; threads start without a QoS class (`W/dlls/ntdll/unix/thread.c:1354-1363`).
- PP runs everything at user-interactive and ignores Windows priorities. A trial with Unity workers at utility: CPU 1.9-2.0 -> 1.55 W, throttling about 40 s later, 116-119 against 110 fps after 3-4 minutes, but one periodic stall grew from 25 to 33-42 ms [their figure, 2026-09-25-hk-thread-qos.md]. Not adopted. For us: a per-game trial at most.
- Audio thread with a time constraint (PP decision 0172): not measured on a phone by them.
- PAUSE as WFE: +8.7 % fps but five times as many frames above 150 ms; reverted. Leave ours.
- msync/fsync-like: our `inproc_sync` needs linux/ntsync.h (`W/dlls/ntdll/unix/sync.c:65`, `W/server/inproc_sync.c:36-40`), so waits go to the in-process server. PP's ppsync: about 425 -> 9 requests per frame, process CPU 153 -> 136 %, CPU power 265 -> 222 mW, no fps gain in Witcher 3; in Hollow Knight the server was under 1 % of the main thread. Effort L. Count our requests per frame before considering it. `build/ppsync/ppsync.c` is GPL: idea only for our LGPL Wine series.

## 5. Ten Wine fixes

"Ours" was checked in vendor/wine by reading; none was applied or compiled. PP offers patches/wine-pe and patches/wine-unix under LGPL-2.1-or-later (PP docs/LICENSING.md:129). patches/wine-valve are commits of Valve's Wine (line 101). Keep authorship and commit ids.

| # | Fix | Source | Ours |
|---|---|---|---|
| 1 | Ending a job walks a freed list entry; the assert ends the whole app | PP wine-unix/0038 | same pattern, `server/process.c:334` |
| 2 | First heap region 1 MB as on Windows; a short over-read crashed RDR2 in about 1 of 3 starts | PP wine-pe/0051 | 0,0 passed, `ntdll/loader.c:4500` |
| 3 | Free critical sections taken inside x64 code | PP wine-pe/0050 | missing |
| 4 | Cached directory listing for wrong-case or missing files; Borderlands 2 spent about 100 s there | PP wine-unix/0208, 0209 | full scan, `ntdll/unix/file.c:2682` |
| 5 | Correct P/E core and cache table | PP wine-unix/0043 | equal clusters assumed, `ntdll/unix/system.c:1375` |
| 6 | SetThreadIdealProcessorEx succeeds | PH 0038, GPL: write our own | stub returns FALSE, `kernelbase/thread.c:573` |
| 7 | Minimum audio period rounded up | PP wine-valve/0100 | MulDiv rounds to nearest, `mmdevapi/client.c` |
| 8 | PCM device format for native XAudio2 (Far Cry 4) | PP wine-valve/0032 | mix format stored, `mmdevapi/devenum.c:660` |
| 9 | x64 frame for a hooked exception dispatcher (World of Warcraft) | PP wine-pe/0060 | upstream form, `signal_arm64ec.c:1356`; the JIT-copy half may not apply to us |
| 10 | Calling an x64 target that can't be read faults at the target | PP wine-pe/0061 | not compared line by line; also needs a translator-side change |

Not needed: the xinput empty-slot limit (wine-pe/0028), because our iOS path answers before that scan (`xinput1_3/main.c`, winios_pads); the setjmp fix (wine-port/0041) and most madeira-unix patches, which repair their own JIT-pool copies of DLLs.

## 6. Usability

| Feature | Theirs | Ours | Cost |
|---|---|---|---|
| Per-game settings | Engine page (PH ENGINE_OPTIONS.md) | Table and validation exist, `App/Models/PerformanceProfile.swift`; no screen | S |
| Shipped per-game defaults with a reason | PP decision 0074; person's choice > game default > global | same order exists in code, only Doom entries | S |
| Problem report | One zip per game (PP README); PH removes names, addresses and IPs | sharing single logs, LastRunView | S; cleaning is essential |
| Compatibility list | PH recommends settings after 2 agreeing reports; needs a server | none | static file S, service L |
| Japanese locale | MA JAPANESE.md: ja_JP.UTF-8, code page 932, Noto Sans JP, font replacements | LANG fixed to en_US.UTF-8 unless set, `wi_wine.c:1141` | S-M |
| Controller mapping, touch editor, rumble | bind sets per game; PP adds gyro | mapping, editor, JSON profiles and rumble exist | named sets S, gyro M |
| Touch outside controls | MA suppresses mouse events while a pad layout is shown; mouse events make some games drop the pad | profile option touchMouse | S: make it the default for pad layouts |
| Video cutscenes | MA: own winegstreamer unix side on FFmpeg + VideoToolbox; PP: GStreamer | Media Foundation DLLs only as imports; no decoder | L |

For video, MA's split (LGPL-only FFmpeg for containers, Apple decoders for H.264/HEVC/AAC) is smaller than all of GStreamer. MA's 64-bit processes get only WMA by default (MEDIA.md), so x64 video there is not proven.

## 7. Not verified

- That LRCPC2 fixes the sword bug, or what it costs.
- Whether Deepest Sword's UnityPlayer.dll has volatile metadata, and whether the detection works on the phone.
- Whether the registry is readable when box64ec starts on the phone.
- All "their figure" numbers: mostly single runs, on FEX, other games and their own builds.
- Whether the ten Wine fixes apply cleanly or help any game we have.
- Licence of each single patch beyond their series-level statement.
- willfaust/FEX was not cloned; I read PP's exported patches. iDeck was hardly read.
