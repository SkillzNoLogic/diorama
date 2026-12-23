# Faster, smaller, more reliable genuine Steam: what similar apps offer Diorama

Reading only. Nothing downloaded was built or run, no phone, no Steam servers. Peer paths are relative to
`src`; "ours" is ``.
Labels: **[code]** read in source; **[claim]** stated in that project's documents only; **[inference]** my conclusion.

## Recommendation

Stay with Valve's official, self-updating client. First hold Chromium's address blocks early, keep `steam.exe` running
between games, and measure the start without lldb attached. Then test, with the owner's account, whether `steam.exe`
can start a game before any web helper exists. That test decides whether most of Dock's gain is available without Dock.
Treat Dock as an owner decision, not a next step: it does not support the client build we have.

## 1. Dock (madeira-dock)

GPL-3.0-or-later plus a "Madeira Converter Exception", about 2,000 lines of C.

### How it works [code]
- `src/main.c` 75-99: refuses to run beside steam.exe or steamwebhelper.exe. 130-152: SHA-256 of `steamclient64.dll` selects a table of offsets. 280-303: loads that DLL and asks for `SteamClient021` and `CLIENTENGINE_INTERFACE_VERSION005`.
- `src/session.c` 129-148 checks the method tables; 205-208 passes a one-use token to `SetLoginToken`; 230 calls `LogOn`; 282-283 waits until logged on and connected.
- `src/launch.c` 216-225 checks the install folder; 253-261 publishes its own PID in `ActiveProcess`; 265 calls the client's `LaunchApp`; 335 accepts only Valve's error 0; 376 polls until the game ends.

### Do ownership and launch really come from Valve's client?
Yes, as far as the code shows. `src/session.c` 313-354 asks the client (`BIsSubscribedApp`, `GetSubscribedApps`) and passes only if the app is in the list; 365-366 launches only then. The offline path has the same gate (112). I found no patching or emulation in Dock.

Limits of that statement:
- Its HANDOFF document says the single-app query returned true even for invalid IDs, which is why the list is used. A test with an account that lacks the game was never done [claim].
- The surrounding apps have routes that do not go through it: Madeira's "Start with: The game" (`madeira/docs/STEAM_LIBRARY.md` 75-92; `SteamAppId` set in `madeira/app/Madeira/WineProcessBridge.m` 1772-1773), Madeira copying a chosen exe over the launcher's name (`madeira/docs/MADEIRA_DOCK.md` 104-112), and Porthole starting a program with CreateProcess instead of `LaunchApp` (patch 0075). Do not copy these.

### Supported builds and Valve updates
- Exactly two DLL hashes: `caba4826...` (202609) and `71b391fe...` (202601), `src/client_layout.c` 9-26 [code].
- **Our Mac test prefix has `ab7eded1...`: not supported.** Dock would stop with result 30 before sign-in. I hashed only that prefix, not the phone's copy.
- It fails closed. Each Valve update needs a new reverse-engineered table (about 17 offsets plus method slots).
- Madeira therefore pins a January client, about 72 MB in three packages (`madeira/app/Madeira/SteamRuntime.swift` 21-30) [code]. It gets no security fixes, and Valve could stop accepting it [inference].

### Numbers
| | Dock | Ours (`docs/m5/steam.md`) |
|---|---|---|
| Memory | 99.93 MiB private on a **Windows PC**; the document says it is not an iOS prediction [claim] | steam.exe alone: 248 MB, whole app; with login window: 1.30-1.36 GB |
| Start | game window 8 s after host start, **offline**, iPhone 18,3 [claim] | game process 31-38 s after the app starts; title 86-96 s |
| With a game | about 2.9 GB for a 32-bit game [claim] | 2.2-2.4 GB with web helper; 1.26 GB after ending it |

They measured different things, so no speed-up factor can be derived. No online start time or host-only iOS memory is published. Since we already end the web helper during a game, Dock's memory gain is mostly before the game, not during it [inference].

### Under our Wine/Box64 slots [inference]
Plausible, untested. `dockhost.exe` is a small x64 console program that needs one slot, toolhelp, registry and sockets; our steam.exe already loads the same DLL. We would add:
- a separate folder with a pinned client (the official client would update the shared one);
- a client table for each build; app manifests (the official client already writes them); launch-option choice;
- sign-in: either our own (third-party, see below) or Dock's developer mode, which uses the login saved by the official client (`src/session.c` 209-216);
- a check that Box64 drops translated code when a DLL is unloaded (they crashed on this, `MADEIRA_DOCK.md` 530-537).

Games with CEG need the 32-bit SteamService, which cannot run for us. The overlay also fails under Dock [claim].

### Account and terms risk
- Private, undocumented interfaces are called by slot number.
- Madeira's own sign-in handles password, QR and Guard codes, and requests a token of the *Steam client* type (`madeira/app/Madeira/SwiftSteam/Auth/SteamCredentialAuth.swift` 75, `SteamQRAuth.swift` 53) [code]. It is stored in the Keychain [claim].
- Porthole's `docs/COMPLIANCE.md` 45-47 calls the terms question unresolved. I did not read the Steam Subscriber Agreement: it is on a Steam server. This is not legal advice.

## 2. A similar gain with the official client only

No switch is known to run steam.exe without its web helper: `-textclient` exits, `-cef-single-process` is ignored, and a killed helper is restarted (`docs/m5/steam.md` section 3).

1. **Keep steam.exe up between games.** A later game skips most of the 31-38 s. Send the launch to the running client (`steam.exe -applaunch <id>`); iDeck also never starts a second client. Our stand-in (0044, 0045) already keeps steam.exe content during a game.
2. **No web helper before the game.** Give steam.exe the 0045 stand-in from the start when a login is saved and `-applaunch -silent` is used. Possible gain: about 1 GB at the peak and part of the start time. Unproven. Strings in our client's DLLs show the risks: `CMsgBrowserReady`, `Timed out waiting for webhelper init`, `webhelper crashing too often, stopping restart`, and `GameAction ... waiting for user response`. Cloud conflicts, EULAs and launch options need a window. Requires a fallback that starts the real helper when a launch step waits.
3. **Skip update and verify** after a controlled update: `-nobootstrapperupdate -skipinitialbootstrap -noverifyfiles` (all present as strings in our steam.exe). Gain unknown; a periodic normal start must remain so that updates arrive.
4. **Offline Mode**, Valve's own setting; `SteamUI.dll` also contains `-offlinemode`. The effect of the switch is untested. Costs cloud saves and online play.
5. **Measure first.** Steam used 22 s of CPU in 38 s (section 12), so much of the start is waiting. iDeck saw web helper bring-up of 89 s with a debugger intercepting traps against 9 s without (`iDeck/build/ntdll-unix/process_ios.c` 1953-1956) [claim, FEX]. Our timings had lldb attached; repeat them detached before optimising.

## 3. iDeck's CEF fixes

GPL-3.0-or-later, Wine parts LGPL-2.1-or-later. It uses FEX, not Box64, on an iPhone 15 Pro Max.

| Their fix | For us |
|---|---|
| Reserves all CEF ranges in a native constructor before Metal and Wine, handed out by exact size and role (`build/ntdll-unix/cef64_owned_slots.h`, `steam64_layout.h`) [code] | **Take the idea.** Ours must be reusable after the helper restarts; theirs is for one lifetime |
| Source-built `chrome_elf.dll` with 1 GiB pools | No: replaces a Valve file and pins the client |
| Official i386 CEF | No: needs 32-bit support |
| Rejects overlapping pools; warns against shrinking backing while masks stay unchanged (`CEF64_BUILDING.md` 391-393) | We do shrink. Audit, see below |
| Finds UI freezes after games from V8 tables of 512 MB per isolate, 3 growing to 12 (`CEF64_GAME_RETURN_FAILURE.md` 9-57) [claim] | Our helper restart after each game should avoid the build-up. iDeck still froze after the third return |
| Splices `--disable-features`, because Chromium uses only the last one (`process_ios.c` 1853-1857) [code] | Needed only if we add such a flag; we do not today |
| `--js-flags=--jitless` | Experiment only; their reason was a stall under FEX |
| Foreground window handover after a game | Check ours if input is lost after a game |
| Root certificate list emptied by the first process that reads it | Low concern: the read is destructive in ours too (`vendor/wine/dlls/crypt32/unixlib.c` 1052-1068), but each slot has its own library copy |
| Diagnostics off: thread sampling slowed the UI [claim] | Keep ours off in normal runs |
| Big Picture: first UI after about 90 s [claim] | No gain |

### Our first-start failure
`reserve_chromium_pool` (`vendor/wine/dlls/ntdll/unix/virtual.c`, loop at 6384) needs the *start* of a 16 GB-aligned block to be free. `winios_map_data_area` (2318) places ordinary data first-fit from the exec limit upward and does not avoid those starts. One small mapping there blocks a whole slot; with no slot left the code takes the normal path and Chromium asks for 32 GB [inference: fits the 0x80000003 exit in section 13; no log names the blocking mapping].

Proposal: at app start hold only the parts needed (about 256 MB, 4 GB and 2 GB at three aligned starts, plus room for V8's 8 GB and 4 GB blocks), hand them to the web helper, and take them back when it ends. These are reservations, not memory. The second start came 9 s after the first died (16 s to 25 s), so that is roughly the time saved when it happens.

### Remaining risk in our pool patches
Patch 0042 keeps this process out of the tail of libcef's second pool. The tail of its first pool holds V8 blocks by design, and the chrome_elf tails have no guard. The comment in the code argues this is safe. It is a candidate to check for the unexplained web helper crash (read at 0x7404D3B7A020), not a finding.

## 4. Library, downloads, cloud saves

| | Madeira SwiftSteam | Porthole `app/Sources/Steam` |
|---|---|---|
| Size | about 22,500 lines with tests and documents | 6,448 lines of Swift |
| Licence | GPL-3.0-or-later plus exception | GPL-3.0-or-later (optional exception) |
| Origin | Derived from another author's client; permission is a chat message (`STEAM_SIGNIN.md` 87-97) | States it is written from the protocol, no third-party code [claim] |
| Method | Own connection to Steam, licence list, depot keys, chunk download and check, resume, manifest written last | Same approach |
| Cloud | `SteamCloud.swift`, 1,043 lines | 417 + 386 lines |

Both sign in as an unofficial client, so the account risk above applies. We need neither: the official client downloads games and syncs saves. `steamcmd` already downloads on our phone without an account (`docs/m5/steamcmd.md`); with an account it is untested.

Useful small pieces from Porthole (GPL, compatible with ours):
- `ValveAppInfoCache.swift` (101 lines): reads launch options from Steam's own `appinfo.vdf`, no connection. With app manifests this gives an in-app list of installed games.
- `SteamOverlayBlock.swift`: they saw the overlay search endlessly for executable memory (2 million refusals) [claim]. Check that our 0041 refusal does not cause the same loop.
- `SteamClientTraces.swift`: removes the saved login and keeps it out of backups.

Madeira's `SteamDownloadBackground.swift` (250 lines) shows iOS 26 background tasks for long downloads.

## 5. Ranked plan

S = up to 2 days, M = up to 2 weeks, L = more; engineering estimates, not measured.

| # | Idea | Gain | Effort | Owner's account |
|---|---|---|---|---|
| 1 | Hold and re-lease Chromium's address blocks | Removes a failure and about 9 s when it occurs | S | No, login window is enough |
| 2 | Measure the start detached from lldb, with stacks and bootstrap switches | Shows where the waiting is | S | For the signed-in part |
| 3 | Keep steam.exe up between games | Most of 31-38 s from the second game on | S-M | Yes |
| 4 | Start with the stand-in, web helper on demand | Up to about 1 GB at peak, part of the start | M | Yes |
| 5 | Audits: overlay loop, pool tails, focus after a game | Reliability | S each | Partly |
| 6 | In-app list of installed games from Steam's files | Convenience, fewer store pages | S-M | No |
| 7 | Downloads through steamcmd, background task | 264-269 MB peak instead of 1.3 GB | M | Yes, for owned games |
| 8 | Dock experiment: separate pinned client, saved official login | Largest possible, unmeasured | M-L | Yes, and an owner decision |

Not recommended: own sign-in, downloader or cloud code; a replaced chrome_elf; i386 CEF; GPU mode for CEF.

## 6. To avoid: Playport's Steam API emulator

Located by file name only, not studied: `playport/app/SteamClient/Sources/SteamClientKit/Install/SteamAPISwap.swift` and `SteamStub.swift`, `SteamAPISwapTests.swift`, `playport/app/tests/steamclient_calls_test.c`, `playport/tools/tests/test_steamclient_slots.py`, related entries in `playport/app/artifacts.tsv` and `pins.lock`, and possibly `playport/patches`.

## 7. Not verified

- Dock on our slots, its online start time, and its memory on iOS.
- Whether steam.exe starts a game when no web helper has ever run.
- Which mapping blocks the 16 GB slots; the cause of the web helper crash.
- The client build on the phone; the effect of `-offlinemode`.
- Valve's terms.
- Every number marked [claim].
