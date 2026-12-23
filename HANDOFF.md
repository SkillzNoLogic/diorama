# WiniOS: handoff (2026-12-22, for the next session)

**Name (2026-12-22):** the app and the GitHub repo are now called **Diorama**; before, WiniOS. Only what the user sees
changed. Kept on purpose: the bundle ID `dev.winios.app` (a new one is a new app for iOS, without the bottles),
settings keys, the Xcode project and target, `WINIOS_*`/`wi_*`, the patches and the local folder.

## START HERE

WiniOS is a sideloadable iOS 27+ app that runs Windows programs CrossOver-style, with no VM:
Wine 12.0-rc3 ported to iOS (ARM64EC) plus Box64's `box64ec.dll` for x64 code, bottles and
program import. Private repo `SkillzNoLogic/winios`, branch `main`.

**What works on the phone** (iPhone 18 Pro, iOS 27.0.1):
- Notepad++ x64, PuTTY, SumatraPDF, Wine's accessories.
- .NET (Wine Mono), Direct3D 9/11 and Vulkan on the GPU, sound, the input system with scripted
  touches.
- Crispy Doom (x64) + Freedoom: GPU, sound and keys; 30 fps with JIT, 16.9 fps without.
- Doom's ready-made touch controls are picked automatically (Fire took ammo 50 to 47 with
  scripted touches).

**Update 2026-12-22 midday: this has now run on the phone, see "Phone test queue".** Before that: the whole night of 2026-12-21/22 (next section).
The staged build already contains it: Wine `ab1322f` on `vendor/wine` `winios/apps`, and Box64
with 22 patches in `build/box64-ios-perf-lto-a12`. **The phone still has the build from
`5654c50`.** So the first job with the phone is the test queue below, regression first.

**Update 2026-12-22 afternoon:** MP-3 (several Windows processes at once) and steamcmd run on the phone;
memory for a steamcmd download is halved (`docs/m5/steamcmd.md` section 9). Now: the Steam client, up to
its login window (`docs/m5/steam.md`). Build with `WINE_SLOTS=6 scripts/stage-all.sh --x64 --apps --dotnet`.
**Evening:** Steam's login window works on the phone (`docs/m5/steam.md` section 9). The owner signed in, and
**Steam started its first game: Deepest Sword (Unity, D3D11) runs** (section 10). Not yet rerun on the phone with that
build: `multiproc`, stress, Doom. Next: Play button again (it does start games, section 10);
the suspend hang behind `--disable-stack-profiler`; ending unneeded Steam processes during a game.
The list below is from the morning; its items 1 and 3 and the two Steam blockers in item 2 are done.

**Order of work for the next session:**
1. **If the phone is plugged in:** run the "Phone test queue" below, in order.
   - Compare against `build/box64-ios-baseline-0010/box64ec.dll` when something looks slower or
     breaks.
2. **Without the phone:** pick from "Open tasks found tonight". The owner's last direction was
   "optimise performance for x64 games and get Steam running".
   - Steam's biggest blocker is several processes in one app: multi-process **MP-2**, in
     `docs/m5/multiprocess.md`.
   - Steam's next blocker is the web helper's memory corruption: `lock` ops crossing 16 bytes,
     in `docs/m5/exception-loop.md` section 11.
   - For speed: finish Native-SDL2, then the interpreter `suspend_context` crash.
3. **Disk:** old build output was deleted on 2026-12-23 at the owner's request: the merged M4 and agents' Wine builds,
   `steam-scout`'s and `suspend-hang`'s builds and prefixes, `DD-*`, merged worktrees. Kept: what scripts and tests name, `ma-steam`,
   `el-steam`, `sw-prefix0`, and source copies with edits or commits that are nowhere else (`lo-*-src`, `sw-*-src`, `mp2-wine-src`,
   `el-*-src`, `ma-*-src`, `mp-wine-src`). One Wine build dir is about 3.4 GB. Ask the owner before deleting more.

**Rules from the owner (keep them):**
- Up to 5 sub-agents in parallel, each named after its job; report by that name.
- Only the main session uses the phone.
- Test on the phone automatically when a piece of work finishes.
- Commit and push to `main` after each milestone. `vendor/` and `build/` stay git-ignored;
  Wine and Box64 changes go into `patches/`.
- Explain the plan briefly before a big new phase. Keep reports short, with tables.
- Never say something works until it has run on the phone; say "compiled only" or "Mac only"
  when true.
- Real functionality, no UI placeholders. If something is impossible on iOS, say exactly why and
  give the alternatives.
- Workaround and performance ideas go in `docs/IDEAS.md`.
- Ask the owner when you reach these, which only they can do:
  - StikDebug inside the app
  - real fingers on the UI
  - a real Bluetooth keyboard, mouse or controller
  - Sideloadly signing
  - Steam account actions

**Hard limits:**
- No Steam emulator or ownership bypass, ever.
  - `~/Downloads/Celeste-SteamRIP.com` has the Goldberg emulator as `steam_api.dll`; never run it.
  - Celeste needs the real Steam client first. Crispy Doom + Freedoom (`scripts/prepare-doom.sh`)
    is the test game.
- Never commit game files or third-party binaries.
- Never log in to a Steam account and never enter credentials. Anonymous steamcmd is fine.
- `build/el-steam/shots/login-final.png` has a live sign-in QR code: never commit it.
- Keep the owner's personal details out of anything sent to outside services.
- Commits end with `Co-Authored-By: <model> <noreply@anthropic.com>`.

**Device loop, short version** (full version under "Device loop" further down):
```sh
U=00008160-001529522180000A; B=dev.winios.app.46656N78RW
scripts/stage-all.sh --x64 --apps --dotnet && scripts/device-build.sh $U 46656N78RW
SHOTS="20 30" SHOT_NAME=doom scripts/device-jit-test.sh $U $B -run-bottle=games \
  '-run-exe=Programs\doom\crispy-doom.exe' '-run-args=-iwad freedoom2.wad -warp 1 -skill 2' \
  -run-screen=fit-landscape          # add --no-debugger after $B for the no-JIT mode
```
- Retry when the log lacks `mode: jit attached`.
- `-input-script` times are counted from desktop start (about +12 s of app time). Screenshot
  times run about 5 s behind app time.
- On the Mac, `tests/perf/host-run.sh` prints "FAILED ... exit status 0" even when it works:
  read the exit status in that line.

## Night of 2026-12-21/22: x64 game speed and Steam, no phone (23:15 to 03:00)

The owner was away from the phone. Everything below ran on the Mac (M2 Pro) only, or is
**compiled only** for iOS. Nothing of it has run on the phone. Agents were named by job.

| Agent | Result (Mac only unless said) | Where |
|---|---|---|
| Frame-pacing | Doom's 2-image swapchain leaves the layer 2 drawables: half the refresh rate (Mac repro 61 vs 120 fps). Switches for a phone A/B, default unchanged; pacing log line | `docs/m4/frame-pacing.md`, Wine `0027`, `wi_vulkan.m` |
| Steam-scout | Steam (64-bit) reaches login with 2 processes (steam.exe + single-process web helper), a game needs a 3rd. On box64ec the web helper hit a misaligned critical section, then an exception loop | `docs/m5/steam.md` |
| Multi-process-design | Several Windows processes in one Unix process work on the Mac: one copy of Wine's unix libraries per process ("slots"). Plan MP-0..MP-7 | `docs/m5/multiprocess.md`, `tests/mp-proto`, `tests/mp-dyld` |
| Box64-call-cost | x64 to Wine calls 20-45 % cheaper, direct ntdll syscalls 218 to 9 ns, perf geomean 43 to 49.5 % of native | Box64 `0011-0014`, `docs/perf/call-cost.md` |
| Game-bench-tuning | Headless Doom benchmark on the Mac; `SAFEFLAGS=0` +10-14 % on Doom; per-program Box64 profiles in the app (compiled only) | `docs/perf/game-bench.md`, `App/Models/PerformanceProfile.swift`, `tests/games` |
| Interpreter-speed | Interpreter (no JIT) 1.59x faster on Doom (CPU cycles -37 %, same result) | Box64 `0021-0023`, `docs/perf/interpreter.md` |
| Misaligned-atomics | Misaligned locks from x64 code fixed in ntdll and Box64; tests/pe-atomics 66 to 85 of 91 | Wine `0028`, Box64 `0031-0032`, `docs/m5/misaligned-atomics.md` |
| Steamcmd-scout | 64-bit steamcmd runs on box64ec with no faults; anonymous download byte-identical. Gaps: root certs (fixed below), self-update relaunch, no console input | `docs/m5/steamcmd.md` |
| Root-certs | Bottles get Mozilla's root store from a bundle in the app; also fixed a Wine bug that trusted partial chains | Wine `0031-0032`, `scripts/root-certs`, `docs/m5/root-certificates.md` |
| TLS-backend | GnuTLS for iOS; WinHTTP/WinINet/schannel HTTPS pass on the Mac incl. TLS 1.3 | `scripts/build-gnutls-ios.sh`, Wine `0041`, `docs/m5/tls.md` |
| MP-0-harness | MP-0 done, MP-1 on the Mac: a program ends, its slot is torn down, the next starts in the same run; `tests/mp0/run.sh` 16/16; 3 real bugs fixed (shared cwd, main-thread claim, win32u pthread key) | `tests/mp0`, `patches/wine/mp/0001-0006` (experimental), `docs/m5/multiprocess.md` |
| Interpreter-dispatch | One check per instruction + threaded dispatch: Doom interpreter cycles -22.6 % more (about half of the phone's current build overall); SSE code -7..11 % vs 0024 alone (`-DBOX64EC_THREADED_DISPATCH=OFF`) | Box64 `0024-0025`, `docs/perf/interpreter.md` |
| Native-SDL2 | stopped at the deadline, no report: ARM64EC SDL2.dll built, not measured (see open tasks) | `build/sdl2-arm64ec` |
| Exception-loop | **Steam's real login window draws on the Mac through box64ec.** "Crash 2" was Chromium recursing for a font (host Wine has no fonts; the phone has). Box64 `0033`: suspended threads never report the native SP | Box64 `0033`, `tests/pe-exceptions`, `docs/m5/exception-loop.md` |

**State of the tree at 02:00:** `vendor/wine` `winios/apps` now has Wine `0027`, `0028`, `0031`,
`0032`, `0041` (at `ab1322f`); `build/wine-ios` rebuilt incrementally (without GnuTLS). Box64 for
the phone (`build/box64-ios-perf-lto-a12`) rebuilt with all 22 patches (`0001-0014`, `0021-0025`,
`0031-0033`); **the previous phone build is kept as `build/box64-ios-baseline-0010/box64ec.dll`**
for before/after runs. `scripts/stage-all.sh --x64 --apps --dotnet` staged (CA bundle included) and
the app compiles for iOS. Nothing installed. Combined Box64 on the Mac: tests/perf 0 mismatches
(dynarec and interpreter), pe-atomics 85/83 of 91 as expected, pe-exceptions ok with 0 bad Rsp.

**2026-12-22, midday: the queue below has run on the phone** (items 1 to 6; item 7 is the owner's).
Results: `docs/m4/device-results.md`, last section. The phone now has this build plus 3 drawables and
GnuTLS by default. Three bugs it found are **fixed on the phone the same day**: the
`suspend_context` crash and the `brk #0xcafe` stop under a debugger (Box64 0040/0041), and misaligned
`lock` operations (Wine 0042/0043, Box64 0034). `build/box64-ios-perf-lto-a12` has all 27 patches and
is what the phone runs.

**Same day, afternoon, both on the phone:**
- **MP-2: one program after another in one app run** (3 slots by default, `-run-then=`): six Dooms with sound in a
  row. `docs/m5/multiprocess.md`, MP-2 status.
- **Changed code ran from old translations** (Box64 0050/0051, Wine 0070; `tests/pe-smc`): this was Steam's web
  helper restarting on the Mac. It now stays up (10 min, Mac only). `docs/m5/exception-loop.md` section 12.
- MP-3 done 2026-12-22, run on the phone: several Windows processes at once on one desktop, with input, Vulkan and sound
  (docs/m5/multiprocess.md, "MP-3 on the phone"). End Session ends only the Windows program; WiniOS and the debugger stay.
  Known: about 155 MB stay per Doom ended that way (its Vulkan objects); quitting in the game frees them.
- Next: steamcmd, then Steam in the app (`WINE_SLOTS=6`).

### State at the end of 2026-12-23 (stopped at the owner's request)
Stage 1 (Wine patches 0049-0063) is on the phone, normal mode. Phone results: winefix 10/10 without JIT, 8 of 10 with it (`suspend` ran
out of time with lldb attached, `roots` not run); multiproc 37/37; viewformats 0 failures; 15 of 15 Steam starts, no 0x80000003; Deepest
Sword's sword above the ground in 10 of 12 starts (1 of 5 before; cause unknown).
Doom without JIT is **not** slower: release 0.1.0 against today, in turns, both fall from 35 to 31 fps as the phone warms up. Compare only
runs taken in turns; one run says nothing.

Next:
1. **Mac suite again:** `mp-app` had 8 failures of 59 on the last run (51 passed), six in tests that play sound, while a call held the Mac's
   audio at 24 kHz. Probably that, not confirmed. The run before the network fix failed only the TOS check, which 0063 fixes. Use main's
   `tests/mp-app/run.sh`; `build/mp3-repo` has an older copy without the pool tests.
2. **Built-in JIT helper on the phone:** Xcode has no Apple account signed in, so the second App ID couldn't be registered. The owner agreed to
   the ID and has to sign in (Xcode, Settings, Accounts). Then `WINIOS_JIT_HELPER=1 scripts/device-build.sh ...`, pair, test.
3. The list below, then stage 3 (keep Steam open between games).

### For later: JIT without a debugger (owner, 2026-12-23: optional, off by default, test later)
| What | State | To test |
|---|---|---|
| **Let the debugger go** (JIT screen; `-wine-jit=pool`) | works on the phone with lldb: 99 % speed, Steam starts a game in 19 s instead of 54 | with StikDebug, long sessions, a pool that runs out, the switch itself. It takes 110 MB, with Steam 500 MB, only while switched on |
| **Built-in JIT helper**, pairing on the phone | compiled and Mac-tested only; left out of normal builds | `scripts/bootstrap-idevice.sh`, then `WINIOS_JIT_HELPER=1 scripts/device-build.sh ...`. It registers a second App ID on the owner's account (they agreed, 2026-12-23). They need LocalDevVPN and pair once by hand |
| Sword comparison without a debugger | stopped, to be done with the rest of this list | normal against `BOX64_LRCPC=1 BOX64_DYNAREC_STRONGMEM=1`; judge the pictures by eye, the poses differ in this mode |

### Phone test queue, 2026-12-23 (only once the owner says that the phone is free)
**Status:** release **v0.1.0** (IPA on GitHub) is this build in Release configuration; the phone has it too, signed by Xcode.
Items 1 to 3 have run (`docs/m5/steam.md` section 13): stress 2 of 2, multiproc 37 of 37, orphan 2 of 2 and one skip, Doom timed
demo 58 fps with JIT and 45 without, `suspend_hang` passes without JIT. Still open: `suspend_hang` with JIT (under lldb it needs
`-wine-env=EXC_ROUNDS=500 -wine-env=HANG_ROUNDS=1500`, or it runs out of time), items 4 to 6.
1. Install the build with Wine patches 0046-0048 and the two new DLLs (`docs/m5/steam.md` section 12).
2. Regression, not rerun since 0040: `multiproc`, orphan, stress, Doom; `exceptions-x86_64.exe suspend_hang`.
3. Steam: is `GetAdaptersAddresses failed` gone from `cef_log.txt`? Any "no route table" line in Wine's log? Login window as before
   with `directmanipulation.dll`?
4. Play button: click it with the input script; look for a launch without `ExecCommandLine` in `console_log.txt`.
5. Sword in the ground: normal, `STRONGMEM=1` and all strict in turns, 10 or more each, set for the game only
   (`WINIOS_APP_ENV`). The game's line "deepest sword.exe: BOX64_...=" in Wine's log shows that the setting arrived.
6. Start time: call stacks at several points before the game starts (Steam mostly waits).

### Phone test queue for the next session (in this order)
1. Install the staged build. Regression: Notepad++ x64 (no JIT and JIT), dnhello, wasapi, input
   script, pe-crash, `perf-x86_64.exe` both modes (0 mismatches; compare with
   `BOX64EC=build/box64-ios-baseline-0010/box64ec.dll`). If anything regresses, bisect the Box64
   series first (0011-0014 call path, 0021-0025 interpreter, 0031-0033).
2. Doom timedemo without JIT (was 16.9 fps; Mac says about 2x) and with JIT; threaded vs
   `build/box64-ios-dispatch/nothreaded/box64ec.dll`.
3. Frame pacing A/B: `docs/m4/frame-pacing.md` section 4 (baseline, `WINIOS_VK_DRAWABLES=3`, ...).
4. Doom with and without `BOX64_DYNAREC_SAFEFLAGS=1` (profile sets 0): CPU time.
5. New test programs on the phone: `calltest`, `atomics-x86_64.exe`, `exceptions-x86_64.exe`
   (`suspend_context`, `system_fonts`), `tls-*.exe`.
6. HTTPS: needs `WINE_GNUTLS=1 scripts/build-wine-ios.sh` (full reconfigure, about 3.4 GB of disk:
   free space first) then `https-*.exe --sspi example.com 443` (`docs/m5/tls.md`).
7. Owner only: Doom's touch controls with fingers; the Input Builder by hand (move Fire, save,
   reopen).

### Open tasks found tonight
- (Fixed 2026-12-22, Box64 0040.) **Interpreter crash in `exceptions-x86_64.exe suspend_context`** (GetThreadContext of a
  suspended thread, interpreter mode): also with the old 0001-0010 build, so not from tonight's
  patches; matters for .NET's GC and crash reporters. Not yet looked at.
- (MP-2 done 2026-12-22.) Multi-process MP-3 (two processes on the
  phone). Spike the iOS extension-process fallback (D0) early. `docs/m5/multiprocess.md`.
- (Fixed on the Mac 2026-12-22, Box64 0051.) Steam: web helper restarts every 30-80 s on box64ec: memory corruption in both modes (not
  STRONGMEM, not CALLRET); first suspect: `lock` ops crossing 16 bytes (next item). Next steps in
  `docs/m5/exception-loop.md` section 11. `.box64rc` cannot set `BOX64_DYNAREC` per process.
  Wine's ARM64EC `RtlIsEcCode` needs a range check (195 handled faults per run).
  `nsiproxy` needs a driver host process (multi-process); per-program Chromium flags rule.
- steamcmd in the app: download the 64-bit zip from Valve's manifest, native login/Steam Guard
  screens, `+runscript`, relaunch after self-update (`docs/m5/steamcmd.md`).
- Box64: `lock` ops on values crossing 16 bytes still fault or lose updates; 16-bit misaligned
  `lock` in the interpreter (`docs/m5/misaligned-atomics.md`).
- Native ARM64EC builds of game DLLs (SDL2 first). Agent Native-SDL2 was **stopped at the 03:00
  deadline without a report**: it fetched SDL2 2.32.10, SDL2_mixer 2.8.2 and SDL2_net 2.4.0
  (`vendor/games/src-dl`, `SHA256SUMS.txt`) and built an ARM64EC `SDL2.dll`
  (`build/sdl2-arm64ec/sdl2/`, CMake toolchain `toolchain-arm64ec.cmake`, export lists
  `orig-`/`new-SDL2.exports` not yet compared). Not measured. Next: compare exports, check the
  machine type, put it in a copy of `build/games/doom` and run `tests/games/host-doom-bench.sh`.


## M4 status (2026-12-21 19:15)

| Workstream | State |
|---|---|
| .NET (Wine Mono) | **passes on the phone**, merged (`docs/m4/device-results.md`) |
| Graphics (Vulkan, MoltenVK, Direct3D 9/11 through wined3d) | **passes on the phone**, merged |
| Input (hub, touch controls, Input Builder, keyboards, mouse, XInput) | **passes on the phone** with scripted input, merged; real devices and fingers not tested yet |
| Sound (iOS port of winecoreaudio.drv) | **passes on the phone** (WASAPI, waveOut, DirectSound, XAudio2; interruption), merged |
| 32-bit (WoW64) | **32-bit console hello passes on the phone** (no JIT); experimental branch `winios/wow64` (`patches/wine/wow64`, `patches/box64-wow64`), not merged, app still refuses 32-bit; GUI programs need `wow64win` work (weeks) |

**First real game runs: Crispy Doom (x64) with Freedoom, drawn by the GPU, sound, keys**
(`scripts/prepare-doom.sh`, `docs/m4/device-results.md`). Two fixes found by it: memory barriers
for ARM64EC (`0026`) and committing the Metal layer's settings from Wine threads (`wi_vulkan.m`):
before that fix no GPU frame had reached the screen in any test.

`winios/apps` in `vendor/wine` now contains the four merged workstreams (patches `0011` to
`0026`); `scripts/stage-all.sh --x64 --apps --dotnet` stages everything. The app must be built
with MoltenVK present (`scripts/bootstrap-moltenvk.sh`) to show Direct3D/Vulkan output.

## START HERE (history): M4 was started and paused (2026-12-21 18:20)

The owner asked for a full gaming environment: input system, controllers, Direct3D on the GPU,
sound, 32-bit programs, .NET, a settings area. Plan and working rules: **`docs/m4/plan.md`**.
Five agents worked on it for about 20 minutes (17:58 to 18:20) and were then **stopped on
purpose** by the owner (usage limit, change of session). **Restarted at 18:25 by the next
session (Opus 5.5), same five names, continuing from their notes.** If you find no agent
running, they were stopped again: the notes files say where. Each wrote a
notes file with its findings, design and next steps; most of the time went into reading and
design, so almost nothing is built and **nothing of M4 has been compiled into the app or run
on the phone**.

| Workstream | Notes | Wine worktree (branch) | Where it stopped |
|---|---|---|---|
| Graphics-Vulkan | `docs/m4/graphics.md` | `vendor/wine-graphics` (`winios/graphics`, 1 WIP commit) | MoltenVK 1.4.2 fetched (`scripts/bootstrap-moltenvk.sh`, `vendor/MoltenVK`); configure finds it. Driver `vulkan.c`, Metal layer host, test programs, wined3d: designed, not written |
| Audio-Driver | `docs/m4/audio.md` | `vendor/wine-audio` (`winios/audio`, no commits) | Driver port designed from the sources; nothing written. `build/wine-ios-audio` is a clone of `build/wine-ios` |
| Input-System | `docs/m4/input.md` | `vendor/wine-input` (`winios/input`, 1 WIP commit: `include/wine/winios_input.h`) | Interface header written; hub, touch controls, builder, device sources, XInput backend, tests: designed, not started. Its base build in `build/wine-ios-input` was cut off mid-make |
| WoW64-32bit | `docs/m4/wow64.md` | `vendor/wine-wow64` (`winios/wow64`), `vendor/wine-wow64-host` (`winios/wow64-host`), no commits of its own | XNU loader research on the 4 GB page zero done. Build with `WINE_ARCHS=i386,aarch64,arm64ec` in `build/wine-ios-wow64` was cut off mid-make (configure had passed). `wowbox64.dll` not started |
| DotNet-Mono | `docs/m4/dotnet.md` | none needed so far | Wine Mono 11.3.0 fetched (`scripts/bootstrap-wine-mono.sh`, `vendor/wine-mono-11.3.0`); test sources in `tests/pe-dotnet/` (not compiled); staging and prefix top-up designed, not started |

Committed with this hand-over (reviewed only lightly, nothing verified): the five notes files,
the two bootstrap scripts, `tests/pe-dotnet/` sources, and a small change to
`scripts/build-wine-ios.sh` (`WINE_ARCHS`, Vulkan only when the tree's configure knows
MoltenVK; the defaults build the plain tree as before, but that was not re-run).

First steps for whoever continues:
1. Check that the plain build still works after the script change: `scripts/build-wine-ios.sh -j8`
   (should be a no-op build of `vendor/wine` into `build/wine-ios`).
2. Restart the workstreams, one agent each, named as in the table. Give each agent: `HANDOFF.md`,
   `docs/m4/plan.md` (section 4 are the rules), its notes file and its worktree and build dir to
   continue from, not a fresh start. The notes files contain the design and the next steps; the
   full requirements of the owner are summarised in the plan, section 3 (input: hub, touch
   controls with 8-direction joysticks and W+D style diagonals, Input Builder with profiles and
   import/export, full on-screen keyboard, Bluetooth keyboard and mouse, controllers as XInput,
   settings area). The partial builds in `build/wine-ios-input` and `build/wine-ios-wow64` can be
   resumed with the same build command.
3. Test on the phone one workstream at a time, in this order: Audio, Input, Graphics, .NET,
   32-bit. Stage that workstream's build (`WINE_BUILD=build/wine-ios-<name> scripts/stage-all.sh
   --x64 --apps`), `scripts/device-build.sh`, run its test programs, write results into its notes.
   Before each: check that `scripts/build-wine-ios.sh` and the stage scripts still build the
   plain `winios/apps` tree (the agents were told not to break the default build).
4. When a workstream passes: rebase its branch onto `winios/apps` in `vendor/wine`, rebuild
   `build/wine-ios`, export patches (command below under "Device loop"), run the regression set
   (Notepad++ x64 with and without JIT, crash tests, `tests/pe-runtimes`, `tests/app-flow/run.sh`,
   `tests/jit-pool/run.sh`), commit, push.
5. Known and told to the owner: 32-bit is research because nothing can be mapped below 4 GB on
   iOS (guest addresses must be offset in the translator and in Wine's wow64 layer); controllers
   need their own XInput backend because Wine's driver stack does not run in a one-process app;
   pointer lock is an iPad feature. 64-bit games have no fundamental blocker but nothing of M4
   has run on the phone yet.
6. Test game: the owner owns Celeste on Steam. Its Windows build is 32-bit .NET/XNA with 32-bit
   FMOD. Files: `~/Downloads/Celeste-SteamRIP.com/Celeste`;
   the owner owns it on Steam and said (2026-12-21) to use the copy in that Downloads folder for
   game tests (read only, never copied into the repository). The WoW64 notes should say whether a 64-bit way
   to run it exists.

State of the phone and the main tree at hand-over: the phone has the build of commit `470e8b4`
(plain `winios/apps`, Visual C++ runtimes in every bottle), bottles `npp`, `tools`, `npp-arm64`,
`npp-arm64b`, `Demo`; `build/WiniOS.ipa` (78 MB) matches it. `main` is pushed up to the commit
that adds this section. Disk: 32 GB were free before the agents started; each Wine build dir is
about 3.4 GB. An iPad Pro (M2) is paired with the Mac but has never been used for this project;
ask the owner before using it as a second test device.

Not yet done with the owner present (unchanged): StikDebug inside the app, real fingers on the UI,
Sideloadly signing, any real Bluetooth keyboard, mouse or controller.

---

(The sections below are the state before M4 started.)


CrossOver-style iOS 27 app that runs Windows programs: **Wine 12.0-rc3 (iOS port) +
Box64's ARM64EC emulator (box64ec.dll)**, sideloaded (Sideloadly for users; Xcode free
team for dev). Repo: https://github.com/SkillzNoLogic/diorama (private, branch `main`).

## Status
- **M0–M2 done.** On an iPhone 18 Pro (iOS 27.0.1), inside the app: ARM64, ARM64EC and
  **x86-64** (Box64 interpreter + dynarec) console `hello.exe` print, booting from a
  prebuilt prefix template. All runs had the Mac lldb attached (= JIT). Evidence:
  `docs/spikes/M2-device-integration.md` (last section).
- **M3 runs on device (2026-12-20):** Part 1 of `docs/m3/device-test-plan.md` passed, see
  `docs/m3/device-results.md`. An x86-64 MessageBox and a GDI test window are on the iPhone
  screen with taps and keys reaching them; fonts work (bundled + iOS system fonts); ARM64 and
  x86-64 (interpreter) programs, console and windowed, run with **no debugger at all** from
  signed DLL code. Wine branch `winios/m3`. Not run yet: Part 2 (StikDebug in-app, real finger).
- **Real programs run (night of 2026-12-20):** Notepad++ 8.9.9.1 x64 and PuTTY x64 run on the
  phone, with JIT (lldb) and with no debugger (Box64 interpreter): `docs/apps/`. The app flow is
  real: a bottle owns a prefix made from the template, a program (exe, folder or zip) is
  imported into `C:\Programs\<name>`, Run starts it in the desktop view, the next app start
  shows what happened (`App/RunHook.swift` drives the same path from the Mac). Wine branch
  `winios/apps` (= `winios/m3` + `patches/wine/apps`). Device numbers: `docs/perf/results.md`
  (dynarec 46 % of native, interpreter 5 %; JIT cache starts at 8 MB and grows).
  IPA for Sideloadly: 76 MB.
- **Usable by hand (2026-12-21):** bottle runs use the screen's own pixels with Windows scaling at
  200 % (`WineSession.displayPlan`, `WINIOS_DPI`); an on-screen keyboard with an
  Esc/Tab/Ctrl/Alt/Shift/arrows bar (`App/Views/DesktopKeyboard.swift`, text arrives as WM_CHAR);
  with the keyboard up the desktop slides instead of shrinking; `D:` is the app's Documents
  folder (the WiniOS folder in the Files app). All verified from the Mac with the debug hooks
  (`-wine-type=`, `-wine-chord=`, `-wine-keyboard=`), none yet by a person's fingers.
  Native ARM64 programs built with MSVC now start under JIT (x18 and KUSER emulation), but
  Notepad++ ARM64 rejects its plugins and is slow under lldb: `docs/apps/notepadpp.md`.
  When the Windows program closes or crashes the app now stays up with an end screen
  (`wi_wine_set_ended_callback`, host hook table version 4 for the crash path) and ends when the
  user taps Close. Wine's accessories (Notepad, WordPad, Minesweeper, File Manager, regedit,
  winecfg, Task Manager) ship as signed native code and run with no JIT: `docs/apps/accessories.md`.
  SumatraPDF x64 works; 32-bit programs are refused with a clear message.
  ARM64 Notepad++ now loads its plugins under JIT (allocator fix for pages iOS won't map again,
  `patches/wine/apps/0009`); Save As selects the suggested name (`0008`).
  Box64 dynarec settings were swept: the defaults are the best (`docs/perf/results.md`).
  Box64 is now built `-O3` + ThinLTO + `-mcpu=apple-a12` (`build/box64-ios-perf-lto-a12`, staged
  by default when present): interpreter +6 % overall, +13 to 19 % on CPU-bound code.
  All of Wine is now built with `-mcpu=apple-a12` (default in `scripts/build-wine-ios.sh`):
  critical sections 2.8x, heap +35 to 43 %, UTF-8 conversion +75 % in native code.
  The bottle's Windows version is applied (written to `user.reg` before each run; checked with
  RtlGetVersion for win7, win10, win11, XP x64) and can be changed on the bottle page.
  The JIT code cache grows in 4 MB steps when less than 3 MB is free (was 8 and 6): x64 Notepad++
  first window 0.15 s sooner, a third less time with the app stopped (`docs/perf/results.md`).
  Every bottle carries the Visual C++ 2010 to 2022 runtimes (`scripts/dll-sets/runtimes.txt`,
  `docs/apps/runtimes.md`, which also lists what games need next).
  Fault port (`0010`): with a debugger attached, TEB/x18, KUSER and code-page-store faults of
  native ARM64 code are emulated in-process on a thread exception port instead of going through
  the debugger: ARM64 Notepad++ reaches its first window in 2.4 s instead of 17.9 s.

## Read in this order
1. `docs/ROADMAP.md`: milestones and status
2. `docs/ARCHITECTURE.md`: the stack and the iOS constraints
3. `docs/spikes/M0-jit-results.md`, `M1-results.md`, `M2-x18-results.md`,
   `M2-signed-code-results.md`, `M2-device-integration.md`: **measured device facts**
4. `docs/m2/*.md`: one per component (wine-ios-build, inproc-server, ntdll-integration,
   ntdll-host-hooks, box64ec-port, x64-bringup, prefix-template, jit-protocol, first-device-run)
5. `docs/IDEAS.md`: workarounds and performance ideas (ranked)

## Hard facts (all measured on device; don't re-derive)
- **JIT:** the app can't make its own pages executable, even under a debugger. Working
  recipe: fresh pages → mprotect r-x → **debugger writes once per 16 KB page ("prime")** →
  app writes code via a `vm_remap` RW alias. Pages touched while RW can never become
  executable. `App/Runtime/wi_jit.{h,c}` implements this with StikDebug's protocol
  (`brk #0xf00d`, x16 = command). Executable memory must be < 64 GB (StikDebug's 36-bit
  addresses); below 64 GB only ~3 GB is free (iOS shared cache owns 0x1_8000_0000–0xF_C000_0000).
- **After the debugger detaches, no new native code can be loaded**, so keep it attached for now.
- **Signed code from the app bundle can be `vm_remap`ed anywhere and runs with no debugger**
  (top idea: ship Wine's PE DLL code as signed pages → no priming; `IDEAS.md` #1).
- **x18 is zeroed by iOS** → TEB via `TPIDRRO_EL0` + TSD **slot 6** (`shared/winios_teb.h`);
  Wine and box64ec are patched. Native ARM64 Windows apps (pre-built) are unsupported.
- No memory below 4 GB → **no 32-bit x86** for now. 16 KB pages. No fork/exec/posix_spawn.
- **Sending your own task port in a Mach message kills the app** (immovable task port).
  The in-process wineserver uses `mach_task_self()` directly.
- `CTR_EL0` reads trap on iOS (fixed in box64 patch 0007).
- KUSER_SHARED_DATA lives at **0x70_7FFE_0000** (guest delta 0x70_0000_0000; box64ec redirects).
- ~6 GB usable RAM; `MADV_FREE_REUSABLE` drops idle primed memory from the footprint.

## Code map
| Path | What |
|---|---|
| `App/` | SwiftUI app (bottles, .exe import), `App/Runtime/` C runtime: `wi_jit` (JIT), `wi_wine` (launch Wine in-process), spikes/diagnostics |
| `App/WiniOSApp.swift` | `DiagnosticReport`: launch-arg driven device tests (`-wine-hello`, `-wine-exe=`, `-winedebug=`, `-wine-env=K=V`, `-wine-jit-mb=`, `-wine-fresh`, `-spike=…`, `-env`, `-x18`, …) |
| `patches/wine/{ios-build,inproc-server,m2-integrate,m3-fonts,m3-display,m3-signed}/` + `prefix-host/` | Wine port as patch series (applied in that order for iOS = branch `winios/m3`; prefix-host = macOS host build for the template) |
| `patches/box64/0001–0008` | box64ec port (W^X dual map, 16 KB pages, TEB, KUSER redirect, CTR_EL0) |
| `shared/winios_teb.h` | TEB access contract (slot 6) |
| `scripts/` | bootstrap-*/build-* (toolchain, Wine iOS, Wine tools, Box64, prefix template), `stage-wine-runtime.sh --x64`, `device-build.sh`, `device-jit-test.sh`, `lldb_wait_attach.py` (Mac-side JIT server, `--pass-signals`) |
| `tests/` | pe-hello (test .exes), inproc-server harness, box64 host tests, ntdll-winios host test |
| `vendor/` (git-ignored) | llvm-mingw, wine (branches `winios/*`), wine-server-wt, wine-host-wt, box64 (`winios/jit-split`), fex |
| `build/` (git-ignored) | wine-ios, wine-host, prefix-template, wine-runtime (staged), DeviceData |

Rebuild from a clean clone: `scripts/bootstrap-toolchain.sh`, `bootstrap-wine.sh`,
`bootstrap-box64.sh`, `build-wine-tools.sh`, `build-wine-ios.sh`, `build-box64-ios.sh`,
`build-prefix-template.sh`, then `stage-all.sh --x64` (runtime + fonts + signed code). Homebrew bison must be
first in PATH (scripts handle it). The current `vendor/` checkouts already have everything built.

## Device loop
- Phone: iPhone 18 Pro, UDID `00008160-001529522180000A`, iOS 27.0.1, Developer Mode on,
  profile trusted. Free Personal Team `46656N78RW` → bundle id `dev.winios.app.46656N78RW`
  (entitlements `App/Resources/WiniOS-FreeTeam.entitlements`; extended-VA isn't allowed on free teams).
- Build + install: `scripts/device-build.sh 00008160-001529522180000A 46656N78RW`
- Stage everything first: `scripts/stage-all.sh --x64 --apps` (Wine runtime with the desktop-app DLL
  set, fonts, signed code), then build + install.
- Run x64 hello: `scripts/device-jit-test.sh 00008160-001529522180000A dev.winios.app.46656N78RW -wine-hello -wine-fresh -wine-exe=hello-x86_64.exe`
  → output in `build/wine.log`. Add `--no-debugger` right after the bundle id for the no-JIT mode.
- Run a program in a bottle as the UI would (`docs/apps/notepadpp.md`):
  `... -run-bottle=npp -import-from-documents=npp -run-exe='Programs\npp\notepad++.exe' -run-screen=fit-landscape -wine-shot=10`
- In zsh keep argument lists in arrays (`P=(-wine-hello -wine-fresh)`): a plain `$P` string is passed
  as one argument and the app silently ignores it.
- Gotchas:
  - lldb misses the attach in ~1 of 10 runs: check the log says `jit attached`, else retry.
  - The phone must be unlocked (Auto-Lock: Never while testing).
  - Mac lldb sometimes segfaults; the script retries.
  - Only one agent may use the phone at a time.
- Sideloadly IPA: `scripts/package-ipa.sh` → `build/WiniOS.ipa`.
- StikDebug 3.4.0 is installed and attaches to WiniOS. **The owner reports (2026-12-22) that JIT through StikDebug alone works on the phone.** Confirmed by a log the same day: `suspend_context` passes under StikDebug alone, 8 MB of code cache prepared in 0.017 s (lldb over USB: 0.22 to 0.38 s). Doom under StikDebug alone (2026-12-22, 72 s, played by the owner with the touch controls): steady 35 fps, 8 MB of code cache prepared in 0.014 s, 4.1 MB used; stick, Fire and Strafe are in the input log, Use was not pressed. The session menu ("...") has a **crosshair** per program with a height setting (`App/Views/Crosshair.swift`; `-crosshair` turns it on for a test run).

## Working conventions (the user's preferences)
- **Name every sub-agent after its job** (e.g. Display-Driver, Font-Builder) and report by that name.
- **Test on device automatically** when work finishes; don't wait to be asked.
- **Commit + push to `main`** after each milestone, ending commit messages with the
  Co-Authored-By line. `vendor/` and `build/` stay ignored; ported changes live in `patches/`.
- Keep a parallel-agent setup where possible (≤ 5), each in its own branch/worktree/dirs;
  one device owner at a time.
- Agents must not edit `docs/ROADMAP.md` / `docs/ARCHITECTURE.md`; the coordinator updates them.
- Explain plans briefly before big new phases; keep reports short with tables.

## Next
1. **With the user at the phone** (not done yet): `docs/m3/device-test-plan.md` Part 2 (StikDebug
   from inside the app, its priming speed, a real finger on a window), the bottle UI by hand
   (create, import from Files, Run, come back), the on-screen keyboard.
2. **Input design** (the user wants to discuss it): touch-to-mouse modes, on-screen keyboard and
   key bar, pointer speed, zoom and pan of the desktop.
3. **Interpreter speed**: the no-debugger mode is the default experience without StikDebug and
   runs CPU-bound x86-64 code at about 1 % of native (`docs/perf/results.md`); ideas in
   `docs/IDEAS.md`.
4. **More programs**: stage the DLL set per need (`scripts/dll-closure.py`, `scripts/dll-sets/apps.txt`),
   then M4 (Direct3D through DXVK/DXMT + MoltenVK, audio, controllers) and M5 (child processes,
   installers).

## Open issues to remember
- One Windows process per app; a program's `exit()` ends the app; child processes unsupported.
- wineboot can't run on device (the template replaces it); explorer/rpcss launches are pending (M3/M5).
- box64ec fault paths (self-modifying code, KUSER fallback, alignment) are untested on device.
- JIT cache: 8 MB primed before start (0.36 s over USB lldb, `pair` mode), grows in 8 MB chunks to
  256 MB; every grow stops all threads for 0.2 to 0.4 s. Box64 has no eviction when the cache is full.
- `-wine-chord=` takes `pgdn@8` or `ctrl+s@8`; a made-up modifier such as `none+` makes the whole
  item be ignored without a message.
- One Windows process per app run: after the program ends the app shows an end screen and has to
  be closed and reopened for the next run. Test-hook runs (`-run-bottle`, `-wine-hello`) still end
  the app at once unless `-run-stay` is given.
- `scripts/stage-all.sh` refuses to finish when `App/Runtime/winios_host.h` or `winios_display.h`
  differ from the committed header in `vendor/wine`: commit the Wine change first, then copy.
- Typed characters that a US keyboard has are sent as key presses, others as WM_CHAR; programs
  that translate keys themselves (PuTTY) only see the former.
- An existing bottle keeps what its prefix had when it was created; only `box64ec.dll` is refreshed
  from the bundle at every launch. A changed prefix template does not reach old bottles.
- An ARM64 process can load an ARM64EC-only DLL (`vcruntime140_1.dll` has no ARM64 view): Wine
  runs its x64 entry stub as ARM64 code, illegal instruction, then access violations until the
  stack is used up. On Windows the load fails. Only seen with `tests/pe-runtimes` forcing it.
- Windows wider than the portrait desktop are cut off (Notepad++ Preferences: 1746 px on a 1206 px
  desktop, centred by the program at x = -270). The landscape screen setting shows it whole.
  Policy for this (pan, zoom, lower scale, turn) is part of the input/display discussion.
- A typed letter does not pick an entry in an open menu (Enter and arrows do).
- Benchmarks through `-wine-hello` need `-winedebug=err+all`: that path's default has `warn+heap`,
  which makes the heap 3x slower (`docs/perf/results.md`).
- The fault port is only active with a debugger attached; `-wine-env=WINIOS_NO_FAULT_PORT=1`
  turns it off if a native ARM64 program misbehaves under JIT (not seen so far; never run with
  StikDebug as the debugger).
- Wine's file dialogs show a "/" entry (the iOS sandbox root as seen by the unixfs shell folder).
- Mixed code+data 16 KB pages use store emulation in ntdll (`unix/winios_store.c`), which is slow under a debugger.
