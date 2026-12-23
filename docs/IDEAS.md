# WiniOS — Workaround & Performance Ideas (brainstorm, 2026-12-20)

A parking lot for later. Nothing here is decided. Each idea has a rough **effort**
(S = days, M = weeks, L = months) and a **status**: `idea`, `test` (a quick device
experiment would answer it), or `known` (backed by a measurement or a project that does it).
Facts referenced: `docs/spikes/*`, `docs/m2/*`.

---

## 0. Top picks (highest value for the effort)

| # | Idea | Why | Effort | Status |
|---|---|---|---|---|
| 1 | **Signed Wine DLL code**: carry the `.text` of Wine's ARM64 PE DLLs inside a signed Mach-O dylib and map it into the PE image | Wine's own DLLs would need no debugger priming at all; only the translator's JIT would | M | **known ✅** signed pages `vm_remap`ed to 0x150000000 run without a debugger (spikes/M2-signed-code-results.md) |
| 2 | **No-JIT mode**: signed Wine DLLs (#1) + Box64 *interpreter* | App works **without StikDebug** at all, just slowly. Good for utilities, installers, first launch. | M | idea |
| 3 | **Mac companion for installs**: run installers in Wine/CrossOver on the Mac, sync the bottle to the phone | Sidesteps "no child processes" for installers, the hardest single-process case | S–M | idea |
| 4 | **Persistent translation cache** | Translation cost paid once per app, not per launch | M | idea |
| 5 | **Pre-prime one big pool, then detach the debugger** | Avoids signals routing through the debugger (perf), keeps JIT working after detach | S | known (detach tested) |
| 6 | **DXMT (D3D11→Metal) instead of DXVK→MoltenVK** | One translation layer instead of two | M | idea |

---

## 1. JIT needs a debugger (StikDebug) every launch

**Constraints measured:** only debugger-written ("primed") pages can execute; priming is
per 16 KB page; pages touched while RW can never become executable; after detach nothing new
can be primed; ~1.1 ms/page over USB lldb (64 MB ≈ 4.5 s); primed pages are dirty, i.e. resident.

Workarounds:
- **Signed code for everything we compile** (top pick #1). Wine's ARM64/ARM64EC PE DLLs
  and box64ec.dll are ours. Build them, then wrap each DLL's code section into a signed
  dylib (page-aligned, 16 KB) shipped in the app. When Wine maps the image, `vm_remap` the
  signed pages to the image's code address instead of priming.
  *Test:* does `vm_remap` of a signed dylib's `__TEXT` page to another address stay executable?
  If not, can we relocate the DLL so its code runs from the dylib's own address (rebase the
  PE to wherever dyld put the dylib; PE relocations make that possible)?
- **No-JIT mode** (top pick #2): Box64 has an interpreter. With #1, the only code needing
  JIT is translated x64. Interpreter is perhaps 5–20× slower than dynarec, fine for
  light apps. Offer it in Settings: "JIT: StikDebug / Off (slow)".
- **AOT translation on the Mac** (L, ambitious): like Rosetta's AOT. A Mac-side tool
  translates a specific app's x64 code with Box64's dynarec into a signed dylib that gets
  bundled into the IPA. Hot paths run signed and native-speed with no debugger; JIT or
  interpreter covers the rest (dynamic code, missed blocks). Hard parts: indirect branches,
  self-modifying code, code from DLLs loaded later. Box64 has no AOT mode today.
- **Pre-prime and detach** (top pick #5): prime a fixed JIT pool plus an image pool at launch
  (sizes in Settings: 64/128/256 MB), then send StikDebug's detach. Everything later must fit
  in those pools, so they need a solid allocator with reuse (`wi_jit` already does free and reuse).
- **Cut priming cost**
  - *Test:* after priming, does `madvise(MADV_FREE / MADV_DONTNEED)` or `vm_purgable` on a page
    keep it executable? If yes, pools could be primed and then released, so they're no longer resident.
  - Prime in a background thread while the UI shows "Preparing…"; lazy chunked priming
    (tested: ~0.14 s per 1 MB chunk over USB).
  - Measure StikDebug's on-device priming; it pipelines writes and should be much faster than lldb over USB.
- **Pages touched while writable can't become executable:** always map fresh pages for code,
  prime, then fill through the alias. Wine's image loader must follow this order (already
  noted). Never `mmap` a file directly as code.

### 1b. Executable memory must be < 64 GB with StikDebug (found 2026-12-20)
StikDebug's `universal.js` encodes addresses in 36 bits; below 64 GB the free space on iOS 27 is
only ~0x1_0000_0000–0x1_8000_0000 (2 GB, shared with heap/stacks) + 0xF_C000_0000–0x10_0000_0000
(the shared cache owns 0x1_8000_0000–0xF_C000_0000). Ideas:
- Ship our own handler through StikDebug's `x16=2` "send JavaScript" command: register a 64-bit-clean
  prepare command at startup. No StikDebug change needed if the script API allows it. *(test)*
- Upstream a 64-bit address encoding to StikDebug (small PR).
- Pack all native code tightly into the <64 GB windows: one pre-reserved "native image arena"
  at startup, before the heap grows; signed-code remap (top pick #1) removes Wine's DLLs from it entirely.

## 2. x18 is zeroed by iOS

**Decided:** TEB via `TPIDRRO_EL0` + TSD slot for code we compile (`shared/winios_teb.h`).
Remaining ideas:
- **Native ARM64 Windows apps** (unsupported today): at load time, binary-rewrite x18 uses
  in the app's code. ARM64 has fixed 4-byte instructions, so finding `mov xN, x18` and
  `ldr/str [x18, #imm]` is easy. Replace each with a branch to a stub that loads the TEB and
  does the access. Cost: a code scan per module, and a few cycles per TEB access. Effort M.
  Low priority, since few ARM64 Windows apps exist and all x64 apps work anyway.
- **Done 2026-12-21, the simple way:** the fault handler emulates loads and stores through x18
  (`patches/wine/apps/0006`, `winios_emulate_teb_access`). Measured: a value written to x18 by a
  signal handler does not survive the return, so "put it back and retry" cannot work. Notepad++
  ARM64 needs under 1024 of these to reach its first window. If a program turns out to do
  millions (thread-local variables in a hot loop), the rewrite above is the fix.
- Keep a debug build that fills x18 with a poison value (e.g. `0xdead…`) whenever we enter
  Windows code, so any leftover x18 use crashes loudly instead of silently reading address 0.

## 3. KUSER_SHARED_DATA must live at 0x7ffe0000 (below 4 GB, unmappable)

- Wine's own reads (6 places): patch them to a relocated copy above 4 GB. Decided direction.
- **x64 apps that read it directly** (timing code, some games, anti-cheat):
  - Box64 dynarec: catch memory operands whose address is a constant in `0x7ffe0000–0x7ffe0fff`
    when translating (common pattern `mov eax, [0x7ffe0014]`) and rewrite them to the relocated
    page. Cheap, catches most cases. Effort S–M.
  - Fallback: fault handler. An access to `0x7ffe0xxx` faults (pagezero), so decode the faulting
    instruction, emulate it against the relocated page, and skip it. Slow, but rare after the
    rewrite above. Needs the debugger detached (signals).
- Keep the relocated page updated (time fields) from a host thread, the way Wine already does.
- **Native ARM64 apps read it directly too** (MSVC's C runtime, `ldrb w16, [x16, #0x296]` with
  x16 = 0x7ffe0000). Done 2026-12-21 with the fault-handler fallback
  (`winios_emulate_shared_data_load`).

## 4. No memory below 4 GB → 32-bit x86 apps

- **Offset ("guest base") addressing**: run 32-bit guest code with all guest pointers being
  `base + 32-bit offset` (as QEMU user-mode does). Box64's 32-bit mode (box32) and Wine's WoW64
  thunks assume identity mapping, so this means adding the base in the emulator's memory
  accesses and in every WoW64 thunk (32↔64 structure conversion). Effort L, but it's the only
  real path.
- Cheaper partial path: many "32-bit" games have 64-bit or Linux/Mac ports; steer users to 64-bit builds.
- Note: iOS `__PAGEZERO` is fixed at 4 GB for arm64 apps; no linker flag to shrink it.

## 5. Single process (no fork/exec/posix_spawn)

- **Pre-built prefix** (decided for M2): create the bottle template on the Mac (wineboot) and
  ship it in the app; new bottles copy it.
- **Mac companion** (top pick #3): installers run on the Mac in Wine/CrossOver; WiniOS
  imports the bottle (zip over AirDrop/Files, or a small sync tool). Fine for enthusiasts.
- **Offline installer unpacking** in-app: many installers are archives. Inno Setup
  (innoextract), NSIS and MSI (msiextract / Wine's own msi.dll `msiexec /a` administrative
  install) and 7z SFX can often be unpacked without running the installer. Effort S–M per format.
- **"Exec-style" CreateProcess**: when a launcher starts the real app and exits (very common),
  emulate it as "tear down this Windows process, start the new one in the same Unix process."
  Needs clean process teardown in Wine. Effort M.
- **True multi-process in one address space** (L, research): several Windows processes sharing
  one Unix process, each with its own PEB/TEB set, handle table and module list. The server
  already tracks processes by socket, so the hard part is ntdll's process-global state. Address
  ranges would have to be partitioned between processes. The last resort, for apps that need it.
- Research: iOS **app extensions** run as separate processes, but they're launched by the
  system and can't be spawned freely. Probably a dead end, but worth a look.

## 6. 16 KB host pages vs 4 KB Windows pages

- Wine already merges four 4 KB protections per 16 KB host page.
- Box64: use the real page size (agent in progress), so self-modifying code detection falls
  back to hash checks when a 16 KB page mixes code and data.
- Idea: when the PE loader maps images, pad or align sections to 16 KB in our own builds
  (Wine's DLLs already use 64 KB section alignment), so mixed pages only come from third-party x64 code.
- Watch for apps that use guard pages (`PAGE_GUARD`) at 4 KB granularity (stack probing, some
  JITs). The fault lands on a 16 KB page, so we need precise emulation. Wine has partial
  handling; test with .NET and a JS engine.

## 7. Memory (~6 GB usable with increased-memory-limit, free team)

- Primed pages are dirty, so count them in the budget. Size pools by device RAM.
- Box64 code cache: cap it and evict LRU blocks. Persistent cache (#4 in top picks) cuts re-translation.
- Use `os_proc_available_memory()` to drive pressure handling: purge translation cache, drop
  shader caches, warn the user.
- Prefer `MAP_NORESERVE`-style reservations for big Windows `VirtualAlloc(MEM_RESERVE)`
  calls (tested: 64 GB reservations work).
- A paid developer account makes extended-virtual-addressing possible, though 64 GB already works.

## 8. Signals and the debugger

- While a debugger is attached, every hardware fault or signal goes through it first, which
  hurts Wine (exceptions) and Box64 (SMC detection faults). So: prime, detach (#5), then run guest code.
- If staying attached is unavoidable, StikDebug's script should pass signals straight
  through. Check `universal.js` behaviour, and contribute a pass-through if needed.
- Our Mac lldb server (`jit_serve`) stops on any signal. Add `process handle -p true -s false`
  for SIGSEGV/SIGBUS/SIGILL/SIGTRAP when running real Wine under it.

## 9. iOS app lifecycle

- iOS suspends backgrounded apps after a short time. Ideas: pause the Windows "machine"
  cleanly (freeze threads); keep audio-only apps alive with the audio background mode
  (sideloaded, so no review, but battery-sensitive); warn about unsaved work.
- Picture-in-Picture or an external display for the virtual desktop (iPad Stage Manager).

---

- **Keep expected faults away from the debugger** (idea, 2026-12-21): a thread-level Mach
  exception port is asked before the task-level one the debugger holds. Handling
  EXC_BAD_ACCESS on our own port, in-process, would take the debugger round trip (about 1 ms
  over USB) out of every guard-page hit, store emulation, x18 and KUSER access while JIT is on.
  Other iOS emulators do this for their memory tricks. Effort M; biggest win for native ARM64
  programs and for 4 KB-aligned images under JIT.

## 10. Performance

Measured on the device 2026-12-20/21 (`docs/perf/results.md`): dynarec 46 % of native, interpreter
about 1 % on CPU-bound code but 71 % on windowed work, because drawing and messages run in Wine's
native code. What follows from that:
- **The interpreter is the default experience** (no StikDebug, no Mac). `-O3` + ThinLTO gave +19 %.
  Next steps in order of cost: profile-guided optimisation of the interpreter loop (needs a
  profile run on the device or the Mac host build); caching decoded instructions per block
  (a "threaded" interpreter: decode once, then run a list of handler pointers and operands,
  which needs no executable memory); making sure hot helpers a program statically links
  (memcpy, strlen, its own zlib) are recognised and replaced by native ones.
- **Callbacks are expensive under the dynarec** (`sort_qsort` 10 % of native against 84 % for the
  inlined sort): each call from native code back into x86-64 code enters the emulator.
  A cheaper re-entry path for short callbacks would help qsort, EnumWindows, window procedures.
- **API call floor**: 11 ns per call from x86-64 into ARM64EC code and back (`gettickcount`).
- A JIT cache grow stops every thread for 0.2 to 0.4 s over USB lldb; unknown with StikDebug.

### CPU translation (Box64 dynarec)
- **Memory ordering**: x86 is TSO, ARM is weakly ordered. Rosetta flips Apple CPUs into a
  hardware TSO mode, which isn't available to iOS apps. So Box64 must use its "strongmem"
  heuristics. Expose per-app settings (STRONGMEM 0–3); default low, raise for apps that misbehave.
- Tune Box64 dynarec flags per app (BIGBLOCK, CALLRET, SAFEFLAGS, FASTNAN/FASTROUND,
  NATIVEFLAGS) and ship per-app profiles, like CrossOver's per-game tweaks.
- Persistent translation cache (key by module hash + RVA); load into the primed pool at launch.
- Warm-up: pre-translate the entry points of hot DLLs at load, in a background thread.
- Avoid an icache flush per block: batch flushes per allocation chunk.
- ARM64EC advantage: Wine's DLLs run natively, so only app code is translated. Make sure
  heavy APIs (memcpy, string functions, math) resolve to the native ARM64EC implementations,
  not translated x64 versions.

### Graphics
- Baseline plan: D3D9–11 → DXVK → Vulkan → MoltenVK → Metal (two translation layers).
- **DXMT** (open-source D3D11→Metal for Wine on macOS): one layer, built for Apple GPUs.
  Check iOS compatibility (Metal feature set, needs a Metal unix-side lib). Could be the
  default for D3D11, with DXVK as fallback.
- D3D9: DXVK's d3d9 or wined3d-on-Vulkan; evaluate both.
- Shader compile stutter: persist DXVK/MoltenVK pipeline caches per bottle; Metal binary
  archives; optional "compile shaders now" step.
- Render scale + upscaling (MetalFX is available on iOS), frame caps (30/60/120 Hz), and
  thermal-aware quality presets.
- Present directly into a `CAMetalLayer` with no extra copy in the display driver.

### Startup & I/O
- Pre-built prefix + registry snapshot: skip `wineboot` entirely.
- Lazy DLL loading; with signed DLL code (#1), mapping is nearly free.
- Keep the bottle on the app's own container storage (fast); avoid security-scoped
  File Provider paths for hot data.
- Font cache prebuilt in the prefix.

### Power / thermals
- Frame limiter by default; pause rendering when the scene is occluded or the app is backgrounded.
- Detect thermal state (`ProcessInfo.thermalState`), lower the render scale or frame cap.
- Avoid busy-wait loops in the server thread; use kqueue.

---

## 11. Quick device tests queued
1. ~~`vm_remap` signed `__TEXT` page elsewhere~~ **✅ works without debugger**, incl. fixed address + adjacent data.
2. ~~`madvise` on primed pages~~ **partly ✅**: `MADV_FREE_REUSABLE` drops a 64 MB primed pool from the
   footprint (81→17 MB) and it stays executable on reuse; real kernel reclamation not observed yet.
3. StikDebug on-device priming speed vs Mac lldb (needs StikDebug installed).
4. Interpreter-only Box64 speed on device (once box64ec runs) for sizing No-JIT mode.
5. Debugger-attached vs detached cost of 10k SIGSEGV round-trips (→ #8).


## Fault port: done for three kinds of fault, the general case is open (2026-12-21)

Done (`patches/wine/apps/0010`): a per-thread Mach exception port whose server emulates TEB
accesses through x18, KUSER_SHARED_DATA loads and stores to primed pages, from the thread state
in the message. Everything else is refused and becomes a signal, which with a debugger attached
still costs a round trip (about 9 ms over USB lldb).

Open: run Wine's whole SIGSEGV handler without the debugger. That handler must run on the
faulting thread, so the server would have to redirect the thread: build a ucontext on the
thread's signal stack, set pc to a trampoline that calls the handler, and have the trampoline
end with a deliberate trap that the server answers by setting the full thread state from the
(possibly changed) ucontext. Two Mach round trips per fault instead of one debugger round trip.
Who gains: Box64's write protection of translated x64 code (self-modifying code checks), guard
pages, write watches. Count the faults of an x64 program under JIT first (the fault port's log
line gives "passed on as signals") to see whether it is worth it: the CPU benchmark has none.


## Profile-guided build of the Box64 interpreter: looked at, blocked for now (2026-12-21)

The interpreter is what a user without JIT gets, and compiler settings alone gave +19 % (ThinLTO)
and +6 % (`-mcpu=apple-a12`). A profile-guided build is the next lever (interpreters usually gain
10 to 25 %). What stands in the way, checked tonight:

- llvm-mingw 23.1.8 ships the profile runtime for ARM64 only
  (`libclang_rt.profile-aarch64.a` has no ARM64EC objects; the builtins archive has both).
- `box64ec.dll` links with `-nostdlib -nodefaultlibs` against ntdll only: no C runtime, no
  kernel32, no static constructors, so the stock runtime (fopen, atexit, getenv) cannot be used
  even if it were built for ARM64EC.
- So it needs a small writer of its own: on `ProcessTerm`, dump the `__llvm_prf_cnts`,
  `__llvm_prf_data`, `__llvm_prf_names` sections in raw-profile layout with `NtWriteFile` to
  `D:\`, then `llvm-profdata merge` on the Mac (the toolchain has `llvm-profdata`), then build
  with `-fprofile-use`. The layout is in compiler-rt `InstrProfData.inc` /
  `InstrProfilingWriter.c` (no source tarball for 23.1.8 at the usual GitHub release URL: take it
  from the llvm-project tag).
- Training runs: `perf-x86_64.exe` and a scripted Notepad++ session (`docs/apps/notepadpp.md`).

## Tried 2026-12-21, no gain: CPU ID registry values for Box64

Box64's Windows build reads `CP 4030/4031/4039/403A` (the ARM ID registers) from
`HKLM\HARDWARE\Description\System\CentralProcessor\0` to learn about FlagM, FRINTTS, AFP,
LRCPC and friends. Wine does not write them on iOS. The launcher was changed to build them from
`sysctl hw.optional.arm.*` and put them into the prefix's `system.reg` before start (values on the
iPhone 18 Pro: ISAR0 0x20000000212120, ISAR1 0x100211000, MMFR1 0x100000000000, MMFR2 0x100000000).
Dynarec benchmark, two runs each way: 99 % vs 100 % geometric mean, no test moved by more than run
to run noise, 0 mismatches. Not known whether Box64 picked the values up (its ARM64EC build never
prints the detected extensions). Change removed again. If someone returns to it: first make
`box64ec_init.c` call `PrintHostCpuFeatures()`, then check the key is readable that early.

## Next for speed with JIT: the cost of calling into Wine

With the dynarec, a call from x64 code into a Wine DLL costs about 11 ns (`gettickcount` 91 M/s
against 1635 M/s native), and a callback from Wine into x64 code is worse (`sort_qsort` at 10 % of
native). Real programs make these calls constantly, so this is where the remaining JIT time goes,
not in the translated code itself (46 % of native overall, 70 to 100 % on plain computation).
Look at the ARM64EC entry/exit thunk path in `box64ec.dll` (`BTCpu64` dispatch, context save and
restore) before any further tuning of the translator's settings.

## JIT cache for native ARM64 programs: prepare nothing until Box64 asks

Measured 2026-12-21: ARM64 Notepad++ uses 0.0 MB of the Box64 code cache, but the launcher prepares
8 MB before Wine starts (0.34 s with the whole app stopped). Starting with 1 MB does not help: the
primer thread sees less than 3 MB free and prepares 4 MB at once. Change `wi_jit` so that it does
not grow ahead before the first allocation, and let `RunCoordinator` pass a 1 MB start for ARM64
(not ARM64EC, not x64) programs. Expected: about 0.3 s off a 3 s launch. x64 programs keep 8 MB.

## Frame pacing of Vulkan/Direct3D output (2026-12-21)

Once Metal frames were really displayed, Crispy Doom presents at 30 fps and the Vulkan triangle at
60 fps on an iPhone with a 120 Hz screen (`CADisableMinimumFrameDurationOnPhone` is now set in
Info.plist, not yet re-measured). Look at: the layer's `maximumDrawableCount` (MoltenVK uses 3 for
a 3-image swapchain, wined3d may ask for 2), `displaySyncEnabled`, the swapchain present mode
wined3d picks (FIFO vs MAILBOX), and whether CSMT adds a frame of latency that makes every second
vsync miss. A game that ticks at 35 Hz should present 35 or 60, not 30.


## Ideas from the no-phone night of 2026-12-21/22 (details in the linked docs)

Speed:
- Native ARM64EC builds of the DLLs games ship (SDL2, SDL2_mixer, zlib, libpng): SDL2's x64 code
  was 51-69 % of a Doom frame on the Mac (`docs/perf/game-bench.md`, `docs/perf/native-dlls.md`).
- Interpreter: a decoded-instruction cache run as threaded code (no executable memory; 2-4 days,
  design in `docs/perf/interpreter.md`); fewer values held across the threaded dispatch so SSE code
  stops losing; fused CMP/TEST + Jcc; PGO with a Mac-collected profile (same ARM64EC target).
- Call path: per-thread pointers stored once instead of TEB lookups; skip the return check when the
  return record matches; keep callback registers in registers; decide the FPSR trade (+16 % critsec,
  branch `callcost-with-fpsr`); win32u `NtUser*`/`NtGdi*` stubs still take the exception path
  (`docs/perf/call-cost.md`).
- `BOX64_DYNAREC_SAFEFLAGS=0` as a global default once more programs are checked; STRONGMEM only as
  a per-program last resort (costs 80 %+ on SDL pixel loops).
- Frame pacing: 3 drawables by default if the phone confirms; timed presents for 35 Hz games at
  120 Hz; an in-app HUD from the pacing statistics (`docs/m4/frame-pacing.md`).

Correctness:
- One crossing-16-bytes compare-and-swap exported by ntdll and used by box64ec for x86 `lock` ops,
  so Wine and x86 code share one lock; first suspect for Steam's web helper corruption.
- `RtlIsEcCode` range check (garbage addresses during stack walks cost a full exception each).
- Vectored continue handlers are never called by Wine (any architecture).
- `.box64rc` cannot switch `BOX64_DYNAREC` per process: per-program interpreter needs another way.

Multi-process and Steam (`docs/m5/`):
- Slots (one copy of Wine's unix libraries per Windows process) work on the Mac; MP-1 alone lets the
  app go back to the bottle list instead of the end screen. Keep a permanent system slot 0 for
  explorer/services/winedevice; JIT cache eviction because every x64 process shares the 2 GB pool.
- Spike iOS extension processes (LiveContainer's approach) as the fallback for Chromium's address
  space (about 78 GB reserved per web helper).
- Per-program Chromium/CEF/Electron flags (`--single-process --in-process-gpu --disable-gpu
  --no-sandbox`), like CrossOver and Proton.
- steamcmd as the in-app downloader for owned games: native login and Steam Guard screens,
  `+runscript`, relaunch after self-update, progress from `Update state` lines, warn when the game
  ships `steam_api64.dll`. Check whether passwords reach steamcmd's logs.
- Root certificates: bundle freshness check at staging; user-added roots per bottle.
- HTTPS: make `WINE_GNUTLS=1` the default after the phone test; TLS 1.3 by default later; GMP
  assembly if handshakes are slow; send the crypt32 partial-chain fix (0032) and the TLS 1.3
  reporting lines upstream.

## Steam: only what the game needs while a game runs (owner's idea, 2026-12-22)

When a game has started, end every Steam process that the game doesn't need; bring them back when it ends.

| Process | While a game runs |
|---|---|
| `steam.exe` | **stays**: the game's `steam_api64.dll` talks to it (`SteamAPI_Init`, ownership, cloud saves, achievements) |
| `steamwebhelper.exe` | can go: it draws Steam's windows. The largest one: 870 MB with `--single-process` (Mac, `docs/m5/steam.md`) |
| `steamservice.exe`, driver queries, error reporter | never started in the first place |

- **Problem:** `steam.exe` starts the web helper again within 1 s when it dies (`steam.md`). So ending it is not enough:
  Wine has to hold back that start while the game runs (`CreateProcess` of `steamwebhelper.exe` waits or fails), and let it
  through after the game. To be measured: does `steam.exe` stay calm for hours without it, or log out or exit?
- If it doesn't: suspend the web helper instead of ending it. That frees no memory at once, but iOS can compress its pages,
  and it uses no CPU.
- Lost while the game runs: Steam's windows, friends, and dialogs that need them (cloud conflict, purchase). A way to bring
  them back from the session menu is needed.
- When: only after the game has its first window and `SteamAPI_Init` is through, because launch dialogs (first-time setup,
  cloud sync) need the web helper.
- Also frees a slot and about 80 GB of address space for the game.

## Similar apps: what we can take from them (2026-12-23)

Madeira, Madeira Dock, Playport, Porthole and iDeck (Wine + FEX, GPL-3.0). `thebcd69/bcd-games` is gone (404). Read only: nothing
of this has been built or run here, and their speed figures are their own. Reports with file references:
`docs/research/similar-apps-2026-12-23/` (`graphics`, `jit`, `steam`, `wow64`, `speed`).

| Order | Idea | Effort | Remarks |
|---|---|---|---|
| 1 | LRCPC2 on (registry `CP 4031`), then `STRONGMEM=1` again | S | checked: Box64 reads it (`hostext_wine.c:34`), uses it only with strongmem (`dynarec_arm64_pass0.h:45`) |
| 1 | Format list for wined3d's mutable textures, so Metal keeps compression | S | checked: `texture_vk.c:808` sets MUTABLE for typeless formats. Measure with a Metal capture first |
| 1 | Reserve Chromium's blocks at app start | S | against the web helper's 0x80000003 |
| 1 | Playport's Wine fixes: job termination, missing-file lookups, CPU topology | S-M | LGPL. Check first that we have each bug |
| 1 | Setup check: JIT, memory limit | S | the IPA now asks for increased-memory-limit |
| 2 | Prepare a JIT pool, then detach the debugger | M | Steam plus a game used 384 MB; imported ARM64 programs must stay attached |
| 2 | Built-in JIT helper (StikJIT), pairing on the phone | M | free accounts need LocalDevVPN |
| 2 | Keep `steam.exe` between games | S-M | needs the owner's account |
| 3 | 32-bit programs: 4 GB window per process, wowbox64 with a base register | L, 5-8 weeks | Playport's Wine patches are LGPL |
| 3 | DXVK on KosmicKrisp, later vkd3d-proton | M + M | not on MoltenVK: `nullDescriptor`, `robustBufferAccess2` missing |
| later | DXMT | L | conflicts with one unix library per process |

**Not used:** Playport's Steam API emulator (never), Madeira Dock for now (two fixed client builds, private interfaces, account risk),
Apple's Metal Shader Converter (proprietary), FEX as a second translator. GPL code stays out of `patches/wine` and `patches/box64`.
