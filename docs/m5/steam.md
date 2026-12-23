# M5: what it would take to run the Steam client in WiniOS (scouting, 2026-12-21/22)

Everything here was run **on the Mac only** (Apple M2 Pro, macOS), never on the phone. Two Wines:
CrossOver 26.3's bundled Wine (x86_64 under Rosetta, Wine 11.0-based, run directly with a private
`WINEPREFIX`, no CrossOver bottle) to see how Steam behaves, and the project's own host Wine
(`build/wine-host`, ARM64EC + `box64ec.dll`, the phone's CPU path) to see what breaks on our stack.
No account was logged in; no emulator or DRM bypass was used. Work files, logs and scripts:
`build/steam-scout/` (prefixes, `logs/`, `scripts/`, `probe/`).

## Verdict

**The real Steam client is not feasible in WiniOS today, and it is an L-sized project (months).**
It cannot run as one Windows process: at the very least `steam.exe` and one `steamwebhelper.exe`
must run at the same time and talk through named shared memory, named events and loopback
WebSockets, and a game is a third process that attaches to `steam.exe` the same way. So it needs
real multi-process support first (approach A of `docs/m5/multiprocess.md`). On top of that, the
web helper (Chromium 126) does not yet start on our CPU path: on the Mac it hits two box64ec/ARM64EC
bugs before drawing anything. What does work well: the web helper runs fine as **one process**
(`--single-process`), Steam needs **no service and no 32-bit code** to reach the login screen, and
`steam.exe` itself runs under box64ec. The realistic near-term option is **steamcmd** (one 64-bit
process) for downloading owned games. Games that need a running client will not start without
the client.

## 1. Facts measured (Mac only, CrossOver Wine)

| Item | Value |
|---|---|
| `SteamSetup.exe` | 2.3 MB, **32-bit** NSIS installer (sha256 `7d3654…0bcb`), silent with `/S`, 6 s. It runs `steamservice.exe /Install` (32-bit) and creates shortcuts |
| First start | The installed `Steam.exe` is a **32-bit** bootstrapper (2024 build). It downloads the win32 client (336 MB), restarts itself, then moves to the 64-bit client (257 MB) and restarts again. **About 593 MB downloaded, 1.4 GB on disk** (1.8 GB after use; 620 MB of it are leftover 32-bit CEF folders `cef.win7*`) |
| After the update | `steam.exe`, `steamwebhelper.exe`, `steamclient64.dll` are **x64**. Still 32-bit: `steamservice.exe`, `gldriverquery.exe`, `vulkandriverquery.exe`, `gameoverlayui.exe`, `steamerrorreporter.exe`, `x86launcher.exe`, `drivers.exe`, `fossilize-replay.exe` and 36 DLLs (for 32-bit games). None of them is needed for the login screen (§3) |
| Every start | The bootstrapper checks for updates and verifies file sizes. **A changed file is put back from the update package** unless `-noverifyfiles` is given (seen when replacing `steamwebhelper.exe`). Self-update = write the new files, start itself again, exit |
| Time to the login window | 18.8 s first time, **8 to 10 s** later (`STARTUP login window painted` in `logs/console_log.txt`) |
| Memory at the login window (RSS, Rosetta) | default: about 1.4 GB in total (`steam.exe` 270 MB, browser process 480 MB, renderer 570 MB, network 64 MB, storage 37 MB, service 29 MB). Single-process web helper: **`steam.exe` 330 MB + web helper 870 MB ≈ 1.2 GB** |
| Address space | web helper: **119 GB virtual** against 41 to 42 GB for any other Wine process: Chromium reserves about **78 GB** extra (V8 cage, PartitionAlloc pools). The phone's limit is 512 GB, single reservations of 64 GB work and 256 GB fail (`docs/m2/wine-port-map.md`) |
| Graphics in the web helper | Steam starts it with `--use-angle=swiftshader-webgl --use-gl=angle`; it loads ANGLE (`libegl.dll`, `libglesv2.dll`), `vk_swiftshader.dll`, its own `vulkan-1.dll`, `D3DCompiler_47.dll`; the renderer probes `d3d9`, `dxva2`, Media Foundation. **CrossOver's Wine appends `--no-sandbox --in-process-gpu --disable-gpu`** to every web helper command line (not in Steam's own log of the command: a Wine-side compatibility hack, Proton has one too); with that, no GPU process and **no Direct3D is needed** (software compositing, drawn with GDI). Without the hack (our Wine) the web helper starts a `--type=gpu-process` |
| `steam.exe` itself | SDL3, ffmpeg DLLs, `libusb`, `dinput8`, `xinput1_4`, `dsound`, `dxgi`, `opengl32`, `winhttp`, `wininet`; opens HID devices; connects to Valve's servers with **its own TLS** (TLS 1.3, X25519MLKEM768) over WebSockets, so Wine's schannel is not involved |

## 2. Processes (Mac only, CrossOver Wine)

| Process | Bits | Started by | Lifetime | Needed for the login window? |
|---|---|---|---|---|
| `steam.exe` | 64 | user | whole session | **yes** |
| `steamwebhelper.exe` (browser process) | 64 | `steam.exe` | whole session; **`steam.exe` starts it again within 1 s if it dies** | **yes** |
| `steamwebhelper --type=utility` network service | 64 | web helper | session | no (folded in with `--single-process`) |
| `steamwebhelper --type=utility` storage service | 64 | web helper | session | no (same) |
| `steamwebhelper --type=renderer` | 64 | web helper | session; one more with `-cef-disable-site-isolation` | no (same) |
| `steamwebhelper --type=utility` ProcessorMetrics, DataDecoder | 64 | web helper | seconds | no |
| `steamwebhelper --type=gpu-process` | 64 | web helper | session, only when the GPU is not disabled | no |
| `steamservice.exe /RunAsService` | **32** | service manager, on `steam.exe`'s request | session | **no** (disabled: login works, `service_log.txt` only logs failures) |
| `steamsysinfo.exe -query 1` | 64 | `steam.exe` | seconds (GPU topology) | no |
| `gldriverquery64.exe`, `vulkandriverquery64.exe` | 64 | `steam.exe` | seconds | no (missing: "Failed to launch executable", nothing else) |
| `gldriverquery.exe`, `vulkandriverquery.exe` | **32** | `steam.exe` | seconds | no |
| `conhost.exe` | 64 | Wine, for the console helpers | seconds | no |
| Wine's own: `services.exe`, `rpcss.exe`, `winedevice.exe` ×2, `plugplay.exe`, `svchost.exe`, `explorer.exe` | 64 | Wine | session | not by Steam (WiniOS already replaces the desktop) |

**Minimum number of Windows processes**

| Case | Default | Minimum | How measured |
|---|---|---|---|
| (a) Steam up to the login window | 6 resident (steam, service, 4 web helpers) + 9 short-lived | **2: `steam.exe` + `steamwebhelper.exe --single-process --in-process-gpu --disable-gpu`** | measured (Mac only): service disabled, the four driver-query programs removed, flags added by a wrapper (`probe/webwrap.c`); the login form draws completely (`build/steam-scout/logs/login-single-process.png`) |
| (b) Logged in, idle | estimate: 6 to 9 (more renderers for store and community pages, GPU process if enabled, service for installs) | **2** (estimate: single-process mode keeps every page in one process) | not run: no login allowed |
| (c) A game talking to Steam | (b) + game + `gameoverlayui64.exe` when the overlay is on | **3: steam.exe, web helper, game** (overlay off) | IPC handshake measured with `probe/steamprobe.c` against the 2-process Steam |

## 3. Command-line flags tried (Mac only)

Steam's binaries know `-cef-disable-gpu`, `-cef-disable-gpu-compositing`, `-cef-disable-sandbox`,
`-no-cef-sandbox`, `-cef-disable-site-isolation`, `-cef-use-vulkan`, `-cef-force-gpu`,
`-noverifyfiles`, `-nobootstrapperupdate`, `-skipinitialbootstrap`, `-textclient` and others (strings
of `steam.exe`, `steamclient64.dll`, `bin/chromehtml.dll`). `libcef.dll` itself supports
`--single-process` and `--in-process-gpu`.

| Flags | Result | Web helper processes at login |
|---|---|---|
| none | works (CrossOver already adds `--in-process-gpu --disable-gpu --no-sandbox`) | 4 |
| `-cef-single-process` | **ignored**: no longer in the client | 4 |
| `-cef-in-process-gpu`, `-cef-disable-d3d11`, `-no-browser` | not in this client's binaries; not run | – |
| `-cef-disable-gpu -cef-disable-gpu-compositing -cef-disable-sandbox -no-cef-sandbox -cef-disable-site-isolation -cef-disable-renderer-restart -noverifyfiles -nobootstrapperupdate -skipinitialbootstrap -nocrashmonitor -skipstreamingdrivers` | works; site isolation off adds a second renderer | 5 |
| `-textclient` | bootstrapper verifies and exits; no text client on Windows | 0 (nothing runs) |
| web helper wrapper adding `--single-process --in-process-gpu --disable-gpu` (+ `-noverifyfiles` so Steam does not restore the original exe) | **works**, login window complete in 8 to 9 s, 69 threads, 870 MB | **1** |
| same + service disabled + driver-query programs removed | **works** | **1** (Steam total: 2) |
| kill the web helper at the login window | `steam.exe` starts a new one at once ("headless" `steam.exe` is not possible) | – |

So on WiniOS the flags would have to be added by Wine when `steamwebhelper.exe` is started (a
process-name rule like CrossOver's and Proton's), not on Steam's command line.

## 4. How the processes talk (server trace, Mac only)

From `WINEDEBUG=+server` filtered for object names (`logs/run2.trace`):

| Between | Channel | Names |
|---|---|---|
| any client → `steam.exe` | registry | `HKCU\Software\Valve\Steam\ActiveProcess`: `pid`, `SteamClientDll64` (full path of `steamclient64.dll`) |
| game / web helper → `steam.exe` | named events + section ("Steam pipe"), set up by `steamclient64.dll` loaded **into the client process** from Steam's folder | `Steam3Master_SharedMemLock`, `Steam3Master_SharedMemConnect` (events), `Steam3Master_SharedMemFile`, `Steam3Master_ChangeCounters-IPCWrapper` (sections); `steam.exe` then lists processes (`list_processes`) to check the caller's pid, so **the game must be visible in steam.exe's process list** |
| `steam.exe` ↔ web helper | shared-memory ring buffers, each a section + mutex + `_written`/`_avail` events | `SteamChrome_MasterStream_spid<pid>_*`, `SteamChrome_MasterStream_<pid>_<n>_*`, `SteamChrome_ClientStream_<pid>_<n>_{server,client}_*`, `SteamWebHelper_GPUProcPIDStream_*` |
| web UI ↔ `steam.exe` | **WebSocket on 127.0.0.1** ("WebUITransport", `steamloopback.host`) | – |
| inside CEF (multi-process only) | Mojo named pipes `\\.\pipe\mojo.*` | gone with `--single-process` |
| `steam.exe` ↔ service | `Global\SteamClientService_SharedMem{File,Lock,Connect}`, `svcctl` pipe | only if the service runs |
| controllers / overlay | `SteamController_Master_*`, `SteamXInput_*`, `SteamAllowSetForeground*` sections, mutexes, events | – |
| stdio of helpers | anonymous pipes (`Win32.Pipes.*`) | – |

Probe (`probe/steamprobe.c`, a 64-bit program doing what `steam_api64.dll` does first, against the
real client, no login): reads `ActiveProcess`, `LoadLibraryEx(steamclient64.dll,
LOAD_WITH_ALTERED_SEARCH_PATH)`, `CreateInterface("SteamClient020")`, `CreateSteamPipe` → pipe 1 in
120 ms, `ConnectToGlobalUser` → 1. It works the same against the 2-process Steam. `steamcmd` does
**not** offer this pipe (no `Steam3Master_*` objects, no `ActiveProcess`), so it cannot stand in for
the client.

## 5. On our CPU path: ARM64EC Wine + box64ec (Mac only, `build/wine-host`)

Steam copied into a prefix made from `build/prefix-template`, `box64ec.dll` from
`build/box64-host-perf`, dynarec:

| Step | Result |
|---|---|
| `steam.exe` (x64) | **runs**: draws its own splash window, update check, connectivity test, starts the web helper (and restarts it every 10 s as it keeps dying) |
| web helper, crash 1 | `EXCEPTION_DATATYPE_MISALIGNMENT` in ntdll `RtlEnterCriticalSection`: x64 code uses a critical section at a 2-byte-aligned address (`LockCount` at `…a9e`, crossing a 16-byte line). x86 `lock cmpxchg` allows that; ARM64 exclusive and atomic instructions do not (LSE2 does not help across 16 bytes). Same in multi-process and single-process mode. **A test patch** (alignment check + spinlock fallback for the critical-section atomics, in a cloned tree `build/steam-scout/wine-src`, not in `vendor/`) **removes it** |
| web helper, crash 2 | `EXCEPTION_STACK_OVERFLOW` in `KiUserExceptionDispatcher` on the main thread: the exception path recurses until the stack is used up (1 MB; with an 8 MB minimum stack it fails the same way 7 MB deeper), so it is a loop, not a deep stack. Not traced further; candidates are box64ec's exception hooks (listed as untested in `HANDOFF.md`) |
| login window | **not reached** |

Also seen: the host build has no schannel (`no schannel support`); Steam and Chromium bring their own
TLS, but Wine's `winhttp`/`wininet` HTTPS would fail.

## 6. What else would break on WiniOS

| Area | Problem | Note |
|---|---|---|
| Processes | ≥2 at once (3 with a game); `steam.exe` creates the web helper and games with `CreateProcess`, restarts itself after updates, starts the service through the service manager | needs approach A of `multiprocess.md` (steam.exe + web helper + game as slots); exec-style alone is not enough |
| 32-bit | installer and first-run bootstrapper are 32-bit; service and two driver probes are 32-bit | install on the Mac (or by steamcmd-like download); service and probes are optional |
| Self-update | about 600 MB on first run, more every few weeks; file verification restores modified files | must be allowed to write its own folder; any patching of Steam's files is undone unless `-noverifyfiles` |
| JIT | Chromium's V8 generates x64 code at run time (Box64 must translate self-written code); under the interpreter (no StikDebug) the UI would be unusably slow | maybe `--js-flags=--jitless` through the same flag rule; untested |
| Memory | about 1.2 GB RSS on the Mac (Rosetta) for Steam alone in single-process mode, plus emulator overhead, plus the game | ~6 GB budget |
| Address space | the web helper reserves about 78 GB more than a plain Wine process | in one shared address space (approach A) this has to fit next to steam.exe and the game |
| Graphics | none needed with `--disable-gpu` (software rendering through GDI); GPU mode would need ANGLE → D3D11 (wined3d) or `-cef-use-vulkan` (MoltenVK) | keep software mode |
| Services, drivers | Steam asks the service manager for its service and enumerates HID/USB devices (`CM_Register_Notification` fails harmlessly) | all optional for the login window |
| Network | loopback TCP between processes, TLS WebSockets to Valve, plain HTTP connectivity test | loopback must work between slots |
| CPU features | Chromium 126 needs SSE3 or newer; Rosetta ran everything; box64ec ran `steam.exe` | AVX use in CEF not checked |

## 7. Options, ranked

| # | Option | What it gives | What it needs | Effort |
|---|---|---|---|---|
| 1 | **steamcmd in WiniOS** (download owned games on the phone) | real downloads with the user's own account and Steam Guard code; steamcmd is now **one 64-bit console process** (`steamcmd.exe +quit`: 1.8 s, no children once updated; first run downloads about 76 MB in two steps, 175 MB on disk) | console input in the desktop view; exec-style restart for its self-update (it started itself 6 times on the first run); network and file writes | S to M |
| 2 | **Mac companion** (IDEAS #3): install and update games with Steam on the Mac (CrossOver), copy the game folder to the phone | no Steam code on the phone | existing idea | S to M |
| 3 | Steam Link app / Remote Play (outside WiniOS) | Steam games on the phone today, streamed from a PC or Mac | nothing in WiniOS | 0 |
| 4 | **Full client, single-process CEF**: steam.exe + web helper (+ game) as slots of approach A | the real client, login, library, games that need SteamAPI | multi-process A; a Wine rule adding `--single-process --in-process-gpu --disable-gpu --no-sandbox` for `steamwebhelper.exe`; fix misaligned atomics in ARM64EC code; find and fix the exception-dispatch loop; JIT (StikDebug); ~1.5 to 2 GB memory; ~80 GB address space for the web helper | L (after A: weeks of debugging Chromium on box64ec) |
| 5 | Full client, normal multi-process CEF | same as 4 | 6+ concurrent processes, Mojo pipes, more memory | L+, no benefit over 4 |
| 6 | `steam.exe` without a web helper ("headless") or a stand-in web helper | – | `steam.exe` restarts the web helper at once; a stand-in would have to speak Valve's private UI protocol | rejected |
| 7 | Steam on the Mac, game on the phone | – | Steam's game IPC is local shared memory | impossible |

Games that call `SteamAPI_Init` need option 4 (or 3). Option 1/2 only help games that start without
a running client.

Note for game tests: the Celeste copy in `~/Downloads/Celeste` has a replaced `steam_api.dll`
(its strings say "Goldberg SteamEmu"; Valve's original is beside it as `steam_api.dll.bak`). It was
not run here; on this project it cannot be used for Steam tests as it is.

## 8. Reproduce (Mac only)

```sh
cd build/steam-scout
scripts/cxwine.sh wineboot -u                                  # fresh prefix, CrossOver's wineloader
scripts/cxwine.sh 'C:\dl\SteamSetup.exe' /S                     # copy dl/SteamSetup.exe to drive_c/dl first
scripts/exp.sh baseline                                        # starts Steam, waits for the login window, lists processes
scripts/exp.sh lean -cef-disable-gpu -noverifyfiles ...         # any flags
scripts/cxwine.sh 'C:\probe\steamprobe.exe'                     # IPC probe while Steam runs
scripts/stop.sh
WB=$PWD/wine-build scripts/ecwine.sh 'C:\Program Files (x86)\Steam\steam.exe' -noverifyfiles   # ARM64EC + box64ec
```

## 8. First start on the phone, 2026-12-22

The installed folder from the Mac without logs, settings, the two old CEF folders and the packages
(954 MB, 7154 files), imported into the bottle `steam`. `steam.exe -noverifyfiles`, JIT, 6 slots. No login.

| Step | Result on the phone |
|---|---|
| `steam.exe` | **runs**, draws its loading window (first window 2.9 s after the start) |
| It starts `steamwebhelper.exe` in a second slot | works; the switches come from Wine (`patches/wine/mp`, kernelbase) |
| Web helper | **dies at once**: `chrome_elf.dll` can't reserve its address space, `steam.exe` tries again every 10 s |
| Memory with only `steam.exe` staying up | 248 MB for the whole app |
| Owner of a TCP connection (`GetExtendedTcpTable`) | works (`tcp_owner`); before, there was no `Nsi` device. The state was wrong (6 for 5): fixed, **compiled only** |

**Address space.** iOS gives the app 64 GB for data (0x70_0000_0000 to 0x80_0000_0000); more needs the
`extended-virtual-addressing` entitlement, which a free team can't have. Reservations of the web helper
(traced on the Mac) and what Wine now does with them (**compiled only**):

| # | Probably from | Size | Used after 45 s (Mac) | Placement on iOS |
|---|---|---|---|---|
| 1 | `chrome_elf.dll` | 16 GB | 3 MB | aligned address, 256 MB really reserved |
| 2 | `chrome_elf.dll` | 16 GB | nothing | an address that can't be mapped |
| 3, 4 | `libcef.dll` | 2 x 16 GB | 118 MB, 36 MB | the two free blocks aligned to 16 GB |
| 5, 6, 7 | V8 | 8 + 4 + 0.5 GB | small | anywhere |

The app's JIT alias (256 MB) moved from 0x78_0000_0000 to 0x70_0000_0000 to keep the second block whole.
`-wine-va-log=1` logs the free address space every 5 s.

## 9. Login window on the phone, 2026-12-22 evening

**`steam.exe` reaches its login window on the iPhone 18 Pro, drawn correctly, with a live QR code.** JIT through
lldb on the Mac, 6 slots, 1280x800. Nobody signed in; everything after the login is untested. Section 8's
"dies at once" and "compiled only" for the placement are out of date.

| Measured | Result |
|---|---|
| Login window created | 5 of 5 starts with the final switches (1 with the switch from the environment, 4 built in) |
| Time from the web helper's start to that window | 17.7 to 22.6 s |
| Memory of the whole app at the login window | 1.30 to 1.36 GB |
| Longest run | 108 s, web helper never restarted |

What was in the way, in this order:

| Problem | Cause | Fix |
|---|---|---|
| Web helper dies at once | address space, see section 8 | Wine places the pools (`0026`, `0027`) |
| Web helper dies with 0x80000003 | `wevtapi.dll` missing (delay load, only after an unclean session) | `scripts/dll-sets/steam.txt` |
| Restarted web helper is out of memory | only 3.8 GB of address space left | 4 GB instead of 16 GB for `libcef.dll`'s first pool (`0027`); 27.6 GB free in a run without V8's blocks |
| Web helper hangs in some starts, then `steam.exe` restarts it | Chromium's `StackSamplingProfiler` suspends threads all the time; a suspended thread never answers | `--disable-stack-profiler` (`0027`). **Avoids the trigger only.** The suspend fault itself is open and can hit games whose garbage collector suspends threads |

`-wine-stacks-at=<s>` logs every thread's call stack twice, 2 s apart, without taking locks for the raw part
(`App/Runtime/wi_stacks.c`).

Still wrong, harmless so far: no route table and DNS settings in `nsiproxy` on iOS (`GetAdaptersAddresses failed`,
a log line at every poll), `cryptowinrt.dll` missing, `gldriverquery` and `vulkandriverquery` not in the slim copy. One
`Failed to poll auth session` was logged after about a minute at the login window; not looked into.

## 10. First game started by Steam, 2026-12-22 night

**Deepest Sword (app 1647160, 64-bit, Unity 2021.1.4, Direct3D 11) reaches its title screen on the iPhone 18 Pro, started by
the real Steam client** (`steam.exe -noverifyfiles -applaunch 1647160`), with the owner's own account and copy. Seen in
2 runs; in the second one the owner was in the first level with 6:36 on the game's clock. The owner signed in; downloading and installing through Steam works.

| Measured (JIT through lldb, 6 slots) | Result |
|---|---|
| Game process starts | 31 to 38 s after the app |
| Unity loads its scripts | 18.5 and 19.1 s |
| Title screen | between 86 and 96 s after the app's start |
| Translated code, all processes | 384 MB prepared |
| Address space left | 5.8 GB |

| Problem | Cause | Fix |
|---|---|---|
| Direct3D would find no Vulkan in games | `WINEDLLOVERRIDES=vulkan-1=n` was inherited from Steam | built into Wine, for the web helper only (`0040`); the variable is no longer needed |
| Game crashes 2 s after its start | Steam's overlay puts code into the new process that calls DLLs at Steam's addresses; here each process has its own copies | executable memory in another process is refused (`0041`). **No Steam overlay.** |
| Out of address space, stack overflow | Unity reserves 512 MB per allocator; 15 GB were left | 2 GB instead of 16 GB for `libcef.dll`'s second pool, the rest is for other processes (`0042`): 29 GB |
| Script loading never ends | 256 MB for translated code were full, the rest was interpreted | limit 640 MB (default from now on, **compiled only**; the runs used `-wine-jit-max-mb=640`) |

The **Play button** was thought to do nothing. Steam's `console_log.txt` shows that it works: at 18:30:42 and 18:30:58 it asked for a
launch without a command line, and the first game ended after 4 s, as the ones started with `-applaunch` did before `0041`. Not yet
tried again with `0041`. (The browser's "Timeout of new browser info response" belongs to loading the store page, not to the button.)

Open: Steam's window is drawn over the game's edges; `SteamService.exe` can't start (fixed address 0x400000); Steam's error reporter starts once at about 73 s, reason unknown;
starting takes about 90 s.

## 11. No web helper while a game runs, 2026-12-22 night

`steam.exe` starts both the web helper and the games, so Wine's `CreateProcess` in that process does it (`0044`): 5 s after a game
from `steamapps\common` has started the web helper is ended. While the game runs Steam gets a stand-in for it (`0045`, below).
`WINIOS_KEEP_WEBHELPER=1` turns it off.

| Deepest Sword on the phone | Web helper kept | Ended |
|---|---|---|
| Memory of the whole app | 2.2 to 2.4 GB | **1.26 GB** |
| Address space left at the end | 3.6 to 5.8 GB | **34 to 38 GB** |

2 of 2 measured runs, 118 s each; the game went on. Steam's window comes back after the game (below).
With this the 12 GB of V8 need no trimming for games: they are gone while a game runs.
`-silent` in Steam's arguments keeps its window away, so it no longer covers the game.

**A crash this brought out:** in 1 of about 26 starts the whole app ended (SIGQUIT) while the web helper was being ended. A SIGQUIT had
reached a thread without a slot, and `router()` then restored the default action. It ignores such a signal now; 43 starts since without
that crash. Which thread it was is not known.

**Open: the sword in the ground.** In about 1 of 3 starts (16 of 46 with normal settings) the sword is already in the ground on the title
screen, and the character can only turn. Not the controls, not a hang. One changed Box64 setting does not prevent it (2 of 16);
all strict ones together: 0 of 9, too few to say.

**Steam's window after the game (`0045`).** With `0044` alone it stayed away: after one failed start Steam never starts the web helper
again (`RetryCreateBrowser` every second, blue desktop). Now `CreateProcess` gives it a handle to the game's process that can only be
waited for. When the game ends, Steam sees its web helper gone and starts a real one; that waits 1.5 s, as the game's address space is
not free at once. Phone, Alt+F4 in the game:

| Run | Window back | Remarks |
|---|---|---|
| qt1 (`0044`) | no | |
| qt2 (no wait yet) | yes | first web helper: out of address space, 0x80000003; Steam's second try worked |
| qt3 | yes | web helper crashed after 17 s (0xc0000005, read of 0x7404D3B7A020), restarted by Steam; **not explained** |
| qt4 | yes | |

## 12. Without the phone, 2026-12-22 late evening

**Nothing in this section has run on the phone.**

| Change | Why | State |
|---|---|---|
| Box64 settings for a game that Steam starts (`0046`, `PerformanceProfiles.childTable`) | Settings only reached the program that the app starts. The app now passes a list, `WINIOS_APP_ENV` = `program.exe\|NAME=value NAME=value\|other.exe\|...`, and Wine's `CreateProcess` applies it by file name | **Mac only**: `mp_env.exe env` passes (inherited, ANSI and Unicode environments) |
| IPv4 route table on iOS (`0047`) | The SDK has no `<net/route.h>`, so `GetAdaptersAddresses` failed (Steam and its browser log that at every poll, probably also "Failed to read DnsConfig"). If iOS refuses the query there are no routes, but no error | compiled for iOS; only the shared part runs on the Mac |
| TOS and TTL of received messages (`0047`) | xnu labels them `IP_RECVTOS` (27) and `IP_RECVTTL` (24); Wine dropped them and logged a line each | **Mac only**: `mp_env.exe net` passes |
| Messages that repeat with every frame are logged once (`0048`) | `GetFrameStatistics` and "Multisample resolve" were about 7,700 of 16,900 log lines in a 2-minute game (gm1), the route table another 1,900 | compiled |
| `directmanipulation.dll`, `cryptowinrt.dll` in `scripts/dll-sets/steam.txt` | The browser asks for them; they were built but not staged | staged |

For a trial without changing the app: `-wine-env='WINIOS_APP_ENV=deepest sword.exe|BOX64_DYNAREC_STRONGMEM=1'`.

**Correction:** `tests/mp-app` ran with Windows DLLs from before `0044` until now, so its earlier 56 of 56 said nothing about
`0044` and `0045` (these were tested on the phone only). It now refuses an old `kernelbase.dll`. With the current DLLs (0044 to 0048): `mp-app` 59 of 59, `mp0` 16 of 16. No
Mac test starts Steam, so the browser closing itself is still tested on the phone only.

Starting: Steam uses about 60 % of one core until the game starts (qt4: 22 s of CPU time in 38 s), so most of it is waiting. For what
has to be measured on the phone (`-wine-stacks-at=`).

`steamerrorreporter64.exe`: probably Steam reporting a failed assertion of its own, not a crash. In qt4 it starts a few seconds after the
web helper is ended, when `console_log.txt` has `chrome_ipc_client.cpp (1195) : m_hCEFHandle != INVALID_PROCESS_HANDLE`; a thread that also
does Steam's networking loads `crashhandler64.dll` just before. The runs before `0044` had it as well; there the assertion about
`GetAdaptersAddresses` is a candidate, which `0047` may end. Not proven.

## 13. On the phone, 2026-12-23 (`0046`-`0048`, Release build 0.1.0)

| Checked | Result |
|---|---|
| Steam's window | store page drawn at 75 s, signed in |
| `GetAdaptersAddresses failed` in `cef_log.txt` | gone; no "no route table" line, so iOS answers the query |
| `directmanipulation.dll` | loads, the window is drawn as before |
| Web helper's first start | **ended with 0x80000003** at 16 s: no room for a 32 GB block. Steam started it again at 25 s and that one stayed. Open |
| Deepest Sword, normal settings | 2 of 2 reach the title screen at 60 fps, sword in the ground both times |
| `gldriverquery64.exe` exit code 2; the 32-bit driver queries 0xc0000017; `conhost.exe` 0xc0000135 | no visible effect |

Not run yet: the Play button, the comparison of Box64 settings (`sword3.sh`), stacks during the start.
