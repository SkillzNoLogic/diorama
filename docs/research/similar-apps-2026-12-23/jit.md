# JIT without StikDebug and without a computer: how the peers do it, and a plan for Diorama

JIT-scout, 2026-12-23. Reading only: nothing was built, run, or tried on a phone.
Paths starting with `madeira/`, `playport/`, `Porthole/`, `iDeck/`, `stikjit-up/`, `stikdebug-up/` are under
``. `ref/` is under `.../peers/ref/`. Other paths are in ``.

Labels: **[code]** read in source. **[peer log]** a peer's dated test record, not repeated by us.
**[claim]** README or doc text only. **[inference]** my conclusion.

## 0. Verdict

Feasible, and our app-side protocol already fits. A small app extension becomes the debugger, using StikJIT (MPL-2.0).
Pairing happens once on the phone (iOS 27). LocalDevVPN must stay installed, with its tunnel up when JIT is turned on.
"No StikDebug, no computer" is therefore true after the install; "no other app" is not, on a free Apple ID.

The main work for us is not the helper. **Every peer detaches the debugger before the game starts; Diorama stays attached.**
Our detach mode currently falls back to the interpreter. Fix that first: it is useful with StikDebug too.

## 1. Mechanism

### Who is the debugger
- iOS's own debugserver attaches. The process driving it is an app extension inside the app's bundle. A process cannot
  debug itself: debugserver suspends all its threads. [code] `playport/app/Sources/PlayportJIT/JITHelper.swift:2-7`
- The extension borrows the point `com.apple.ar.viewer` with a `FALSEPREDICATE` rule, so iOS never offers it.
  [code] `madeira/app/MadeiraJITHelper/Info.plist:23-47`
- The app starts it with private `NSExtension` methods, by the bundle ID read from the installed appex, so a renamed bundle ID
  still works. [code] `madeira/app/Madeira/JITBuiltInHost.swift:8-24, 63-68, 82-106`
- An ExtensionKit extension did not survive a sideloader's rename. [claim] `madeira/docs/JIT.md`, "Enabling JIT"
- Two ways to pass data:
  - Madeira: JSON in the request item, answer in the returned item. No class-check change. [code] `MadeiraJITHelper.swift:156-180`
  - Playport and Porthole: XPC with progress messages, which needs a swizzle of `NSXPCDecoder`. Playport turns the check off
    (`playport/app/Sources/PlayportJITEntry/entry.c:16-30`); Porthole allows one class only (`Porthole/app/Helper/ExtensionMain.m:14-29`).
  - **Madeira's is the simpler one to follow.**

### Steps inside the helper [code]
1. Find the remote-pairing port by Bonjour, else 49152; connect to `10.7.0.1`. `stikjit-up/Sources/StikJIT.swift:73-91`, `EndpointProbe.swift:7-34`
2. Check the Developer Disk Image (once per boot). If missing, download it from GitHub `doronz88/DeveloperDiskImage` and mount it.
   `StikJIT.swift:155-171`, `DeveloperDiskImageService.swift:105`
3. Open the tunnel with the pairing file, connect to the debug proxy. `JITSession.swift:78-132`
4. Run a JavaScript file that attaches to the app's PID and answers its `brk` calls. `JITSession.swift:49-51`, `ScriptRunner.swift:25-58`

Pass `forceScript: true` (Madeira `:133`, Porthole `JITRequestHandler.swift:51`), otherwise a device where TXM reads as absent only gets attach and
detach, and our first `brk` kills the app.

### Pairing on iOS 27 without a computer
- The app plays the computer. It advertises `_remotepairing-pairable-host._tcp`; the user opens **Settings > Privacy & Security >
  Developer Mode > Pair with <app>** and types a six-digit code. The result is a small plist with a private key.
  [code] `madeira/app/Madeira/JITPairing.swift:11-31`, `madeira/build/rppairing-ios/src/lib.rs`
- It works on a real phone. [peer log] Playport, iPhone Air, iOS 27.0: pair, verify and play in one run.
  `playport/docs/evidence/2026-09-30-on-device-pairing.md`
- The app must stay alive while the user is in Settings. Madeira uses a `BGContinuedProcessingTask` and falls back to about 30 s if iOS refuses
  the identifier (`JITPairing.swift:23-29`). Playport uses a background task and an optional floating code window.
- No link opens the Developer Mode page directly. [peer log] same file, "Reaching Settings"
- iOS 26 and older: a file made on a computer. Not relevant to us (iOS 27 minimum).
- Resetting or changing the passcode invalidates the file. [claim] `stikdebug-up/PAIRING.md`

### Why a VPN
- The phone's debug service is reached at `10.7.0.1`. A loopback tunnel swaps source and destination of each packet, so the phone talks to itself.
  [code] `Porthole/app/Tunnel/PacketTunnelProvider.swift:5-17`
- An app can only provide this with the Network Extension entitlement. Peers state that a free Apple ID cannot have it. [claim]
  `Porthole/docs/TUNNEL-AND-UPDATING.md`, `playport/app/Sources/S1Probe/LocalDevVPN.swift:3-7`
- So free accounts need the LocalDevVPN app. `localdevvpn://enable?scheme=<ours>` connects it and comes back. [code] `LocalDevVPN.swift:9-17, 43-44`
- Limits [claim]: does not work while cellular data is the network in use; one VPN at a time. `madeira/docs/JIT.md`

### Preparing code pages: same as ours
| | StikDebug `universal.js` | Madeira script | Playport script | Diorama |
|---|---|---|---|---|
| Call | `brk #0xf00d`, x16 | same | same | same (`App/Runtime/wi_jit.c:76-84`) |
| 0 detach, 1 prepare | yes | yes | yes | uses both (`wi_jit.h:194-195`) |
| Unknown x16 (our ping `0x57490000`) | skipped, x0 unchanged | skipped, x0 unchanged | **error, script ends** | needs "skipped" (`wi_jit.c:210`) |
| Stop that is not a brk | forwarded as a signal | forwarded | **error, script ends** | needs forwarding if attached |
| Other brk number | loops on it | skipped, x0 = 0 | error | none left after Box64 `0041` |
| Address limit | 64 GB | 64 GB | 64 GB | enforced (`wi_jit.c:24`) |

Sources: `stikjit-up/Scripts/universal.js:86-127, 167-176`; `madeira/app/Madeira/madeira-jit.js:163-321`; `playport/app/PlayportJIT/playport-universal.js:83-113`.

- **Yes, we expect the same commands.** `universal.js` works unchanged. Playport's script does not work with our app.
- Preparation is one byte per 16 KB page in batches of 128, in StikJIT itself. The 64 GB limit is there too, so a custom script does not lift it.
  `stikjit-up/Sources/ScriptRunner.swift:73-144`
- Speed [peer log]: 896 MB in 1.5 s, whole JIT step 3.1 to 3.4 s, against 10.9 s with StikDebug. `playport/docs/evidence/2026-09-24-builtin-jit.md`.
  Ours with StikDebug: 8 MB in 0.017 s (`docs/m4/device-results.md:177`), a similar rate.

### The app in front for an hour
- **No peer keeps the helper attached that long, so there is no evidence.** They prepare one pool, detach, and the helper's job ends.
  `madeira/app/Madeira/ContentView.swift:3370-3376` (`earlyDetach = true`); `playport/docs/evidence/2026-09-24-builtin-jit.md` section 3.2
- The helper ends 20 to 50 ms after the app does, whatever it tries. [peer log] `playport/docs/evidence/2026-09-29-helper-lifetime.md`
- Staying attached is risky. Madeira records StikDebug being killed by iOS (watchdog, and the 48 s CPU per 60 s limit), then about 54 s of total
  freeze on the next fault because the debugger's port was dead. [code comments] `madeira-jit.js:52-59`, `madeira/build/ntdll-unix/signal_arm64_ios.c:8446-8461`
- Porthole: do not kill the helper while it is attached; it can wedge the app. `Porthole/app/Sources/Core/BuiltinJIT.swift:173-178`

## 2. Free Apple ID

| Item | Free account | Basis |
|---|---|---|
| `get-task-allow` | yes, needed for any JIT | our phone build |
| Increased memory limit | **yes, if the signing tool asks Apple for it** | our Xcode free-team build; SideStore issue 1616 |
| Extended virtual addressing | no | our entitlements file; not needed |
| Network Extension (own tunnel) | no | [claim] peers |
| App extension | yes; Playport's ran on a free team | [peer log] |

- Porthole says a free account cannot have the memory limit (`InstallCheck.swift:127`). Our own Xcode build and the SideStore issue contradict that.
- **App IDs:** the helper normally costs one more, so Diorama would use 2 of 10 per 7 days. It takes no extra slot of the 3 installed apps.
  [peer log] builtin-jit section 2; limits from <https://sideloadly.io/faq>. Removing StikDebug frees a slot; LocalDevVPN is an App Store app and takes none.
- Some tools sign the helper with the app's own profile (SideInstaller, iloader), so no second ID. [claim] `madeira/docs/JIT.md`

### Sideloadly
- It has a "Remove Extensions" option (<https://sideloadly.io>). The user must leave the helper in. What it does by default was not confirmed.
- Nested code: Madeira moved StikJIT into the app's own `Frameworks` because tools left it unsigned inside the helper. [code comment]
  `madeira/app/Madeira.xcodeproj/project.pbxproj:1077`
- **Memory limit: probably lost.** One project's document says Sideloadly "does not enable it", without a test
  (<https://github.com/LNPANDY/NX2Apple/blob/main/ENTITLEMENTS.md>). Another says to keep it when the tool offers a choice. Sideloadly's site is silent. **Unverified.**
- Repair [claim]: GetMoreRam with the same Apple ID, add the capability to Diorama's App ID, reinstall. `playport/README.md`, "SideStore: when Memory has no tick"

### Detecting it at run time
1. **Signature:** `SecTaskCopyValueForEntitlement(SecTaskCreateFromSelf(NULL), "com.apple.developer.kernel.increased-memory-limit")`. Private, but worked on
   iOS 27.0. [code] `madeira/app/Madeira/EntitlementChecker.swift:7-33`; [peer log] `playport/docs/evidence/2026-09-28-memory-limit.md`
2. **Real limit:** `os_proc_available_memory()` + `phys_footprint`. About 3.3 GB means missing; 6 to 8 GB means present. Read it again later:
   Playport saw 6144 MB rise to 8192 MB when Game Mode came on.
3. **Cause:** read `embedded.mobileprovision`. In the profile but not the signature: the tool dropped it. Not in the profile: the App ID lacks it.
   [code] `EntitlementChecker.swift:113-137`

The 3.3 GB figure comes from an 8 GB phone and one other project; use the signature as the main test.

## 3. Exceptions and signals

- With any debugger attached, StikDebug or our own helper, the path is the same: thread port, then the debugger's task port, then the signal.
  **The helper does not make faults cheaper. Detaching does.**
- Ours: a thread port for `EXC_BAD_ACCESS` answers three kinds of fault (`patches/wine/apps/0010`, line 342); the rest goes through the debugger. Measured: about 8 ms
  per thread suspend with StikDebug, about 28 ms per fault with lldb (`docs/m4/device-results.md:151, 177-178`).
- Madeira: thread ports for bad access and bad instruction, **plus the task port**, including breakpoints, taken after the detach.
  `signal_arm64_ios.c:8506-8515, 8606-8611`. No per-fault cost published that I found.
- After a detach nothing passes through a debugger, and prepared pages keep working (our test: `docs/m2/jit-protocol.md` section 4).

### A trap in Madeira's script
It tries to reduce stops with `QSetIgnoredExceptions` and `QPassSignals` **after** attaching, separated by `;` (`madeira-jit.js:49-76`). In LLVM's public debugserver:
- `QSetIgnoredExceptions` is refused once a process is attached, and the separator is `|`. `ref/RNBRemote.cpp:2266-2294`
- `QPassSignals` is commented out. `ref/RNBRemote.cpp:551-553`

So both lines probably do nothing [inference; Apple's build on the phone may differ]. If we stay attached, our script should send
`QSetIgnoredExceptions:EXC_BAD_ACCESS|EXC_BAD_INSTRUCTION|EXC_ARITHMETIC` **before** `vAttach`, as our Mac setup does (`scripts/lldb_wait_attach.py:41-45`).
That covers faults. The suspend signal would still stop.

### What blocks detaching in Diorama
1. `h_alloc` refuses memory once detached, so Box64 interprets. `App/Runtime/wi_wine.c:524`; `docs/m5/suspend-context.md`, "`exc-Jdetach` ran the interpreter"
2. The code cache cannot grow afterwards. Steam plus a Unity game prepared 384 MB, and 256 MB was too small (`docs/m5/steam.md` section 10).
3. Imported ARM64 programs need pages prepared as they load (`h_make_exec`, `wi_wine.c:515-519`). They must stay attached, or load from a prepared pool.
   Wine's own signed modules are fine.
4. A prepared pool counts fully as used memory. Our `MADV_FREE_REUSABLE` test cut 64 MB from 81 to 17 MB and stayed executable
   (`docs/spikes/M2-signed-code-results.md:34-36`), but real reclaim was never seen. Madeira lost execute permission on swept ranges; Playport's fix is to
   touch a page through the r-x view first, and had not run on a phone when written (`playport/docs/decisions/0184-*.md`). **Test under memory pressure.**

## 4. Private API and the pairing file

| Private or undocumented use | Where | If it breaks |
|---|---|---|
| `NSExtension` start methods, borrowed extension point | app | helper does not start; use StikDebug |
| `NSXPCDecoder` swizzle | only with the XPC design | avoid with Madeira's design |
| `SecTask...` | status check | hide the row |
| Remote pairing, debug proxy, image mount | StikJIT | update StikJIT |

This rules out the App Store, which JIT already does. iOS updates do break this area: StikDebug issues 471 (27.2) and 497 (27.2.1) were reported. Both are closed; 471 was
traced by one user to an old pairing file, 497 to a missing script.

**The pairing file is a key to the phone.** Whoever holds it and can reach the phone's service can act as a trusted computer: debug apps signed for
development, install apps, read app files through developer services [inference from what the peers use it for].
- Do not store it in `Documents`. Diorama shares that folder (`Info.plist`: `UIFileSharingEnabled`), and Windows programs run inside our process.
- Keychain, this device only, not synced: Madeira uses `WhenUnlockedThisDeviceOnly` (`JITSetup.swift:96`), Porthole and Playport `AfterFirstUnlockThisDeviceOnly`.
- StikJIT wants a file path, so the helper writes a temporary file and deletes it. Use complete file protection, as Playport does (`JITHelper.swift:276-281`);
  Madeira's lacks it (`MadeiraJITHelper.swift:86-88`). A crash can leave the file behind: clear leftovers at start.
- The Keychain is not a wall against hostile code in our own process; a Windows program that escapes Wine could ask for it. [inference]
- Never log the file, the code or device names. Offer "Forget pairing". The disk image is third-party download data; iOS checks its signature when mounting [inference].

## 5. Plan for Diorama

### Order
| Step | Content | Effort |
|---|---|---|
| A | Setup checklist: JIT, debugger attached now, `get-task-allow`, memory limit | S |
| B | Make detach work: serve prepared memory after it, fixed pool, choose per program (x64: detach; imported ARM64: stay attached) | M |
| C | Helper extension with StikJIT and `universal.js`, **imported pairing file** | M |
| D | Pairing on the phone | M |
| E | LocalDevVPN hand-off, error texts, "JIT method" setting | S to M |
| F | Own tunnel for paid accounts | M, later |

C before D proves the risky part (extension, signing, tunnel) with the least code.

### Files
- `App/JITHelper/JITHelper.swift`, `Info.plist`: the extension (Madeira's request design).
- `App/JIT/BuiltInJIT.swift` (start the helper), `JITMethod.swift` (Built-in, StikDebug, wait), `PairingStore.swift` (Keychain), `OnDevicePairing.swift`,
  `LocalDevVPN.swift`, `InstallCheck.swift`, `App/Views/SetupChecklistView.swift`.
- Change `project.yml` (extension target `$(PRODUCT_BUNDLE_IDENTIFIER).JITHelper`, StikJIT in the app's `Frameworks`, signed), `Info.plist`
  (`NSLocalNetworkUsageDescription`, `NSBonjourServices` with `_remotepairing-pairable-host._tcp` and `_remotepairing._tcp`, `BGTaskSchedulerPermittedIdentifiers`, a URL scheme),
  `Runtime.swift`, `JITStatusView.swift`, `wi_wine.c`, `wi_jit.c`, `package-ipa.sh` (fail if the helper is missing).
- `scripts/device-build.sh` passes one entitlements file to the whole build; the helper must not inherit the memory entitlement by accident.

### Dependencies, size, licence
| Piece | Rust to build? | Size | Licence | With GPL-3.0-or-later |
|---|---|---|---|---|
| StikJIT 2.0.1 (peers tested 1.6 and 1.9) | no, prebuilt | zip 3.0 MB; the 1.9.0 binary is 3.2 MB | MPL-2.0, no "incompatible" notice in the sources | yes |
| idevice, inside StikJIT | inside | included | MIT, plus about 60 to 130 Rust crates | yes, notices needed |
| `universal.js` | no | 10 KB | in StikJIT's MPL repository; the same file is in the AGPL StikDebug app | take it from StikJIT, or write our own |
| Madeira's helper, launcher, pairing UI | no | small | GPL-3.0-or-later plus an extra permission | yes, keep notices |
| Pairing, option 1: Porthole's Swift code | **no** | about 1,100 lines, 5 files | GPL-3.0-or-later | yes |
| Pairing, option 2: idevice wrapper (Madeira) | yes | not measured | MIT and others | yes |
| LocalDevVPN | separate app | none | not bundled | no issue |

- **Recommended: StikJIT prebuilt plus Porthole's Swift pairing. No Rust toolchain.** Porthole's code has Mac tests against a simulated phone
  (`Porthole/app/Tests/Pairing/run.sh`); its README claims iOS 27 use, but I found no dated device log. Playport's and Madeira's route uses idevice and has the better evidence, so it is the fallback.
- Size: roughly 3 to 4 MB on a 152 MB IPA [estimate].
- **Licence gap:** StikJIT's repository contains a prebuilt idevice library without its source revision (`playport/docs/release-audits/stikjit-rust.md`). For a public GPL release, build
  idevice ourselves at a pinned commit, or get the revision from the authors. This is my reading, not legal advice.
- Do not copy from the StikDebug app (AGPL-3.0) or StikPair (non-commercial, per Porthole's notes).

### StikDebug stays
A setting with three choices: Built-in, StikDebug, wait for a debugger. No silent switch after a failure. StikDebug is needed if the helper was removed, inside LiveContainer
(`JITBuiltInHost.swift:54-56`), or if an iOS update breaks the private calls.

### A person must test on the phone
1. Does the helper start and attach, signed by Xcode with the free team?
2. The same through **Sideloadly**: helper kept, signed, memory limit present?
3. Pairing in Settings, including a slow user (over 30 s) and Local Network denied.
4. After a restart of the phone: image download and mount.
5. LocalDevVPN off, not installed, on cellular data, with another VPN active.
6. Detached x64 run: speed, faults, suspends; then an hour of play.
7. Large pool with released pages under memory pressure.
8. Imported ARM64 program with the helper attached for an hour.
9. The current iOS version: peers' dated tests are on 27.0.

## 6. Quick wins (no helper needed)
1. **Checklist** with JIT, memory limit and debuggable status, each with a fix. S. Today's screen shows raw flags (`JITStatusView.swift:47-50`).
2. **"JIT was on, but the debugger left"** as its own banner. We already read both flags (`Runtime.swift:12-18`); only the detail screen shows it. S.
3. **Warn before starting a large program** when the memory limit is missing. S.
4. **Correct `docs/SIDELOADING.md`:** keep app extensions, how to check the memory limit, GetMoreRam. S.
5. **Send our own script to StikDebug** by `script-data` (accepted: `stikdebug-up/StikDebug/Views/HomeView.swift:247`), with ignored exceptions set before the attach. S, test needed. Helps ARM64 programs that must stay attached.
6. **Detach fix** (step B). M, and the largest gain for speed and stability with StikDebug as it is.
7. **Sign the released IPA ad hoc with its entitlements.** `scripts/package-ipa.sh` builds with `CODE_SIGNING_ALLOWED=NO`, so the IPA carries no entitlements
   for a sideloader to read [inference: some tools then cannot know to request the memory limit]. Playport signs ad hoc for this reason (its decision 0038). S; effect in Sideloadly untested.

## 7. Not verified
- Anything on a phone; every device result is a peer's or from our own earlier documents.
- Sideloadly: whether it keeps the memory limit, and what it does with extensions by default.
- A helper attached for an hour.
- Apple's capability table: the page did not show the free-account marks.
- Whether the phone's debugserver behaves like LLVM's public source.
- Whether reclaimed pool pages still execute.
- StikJIT 2.0.x with a peer app; Madeira ships 1.9.0. The script runner is unchanged between 1.9.0 and the current source (not in the `git diff --stat`).
- Porthole's pairing on a real phone, beyond its README.
