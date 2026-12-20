# WiniOS: handoff (2026-12-20)

CrossOver-style iOS 27 app that runs Windows programs: **Wine 12.0-rc3 (iOS port) +
Box64's ARM64EC emulator (box64ec.dll)**, sideloaded (Sideloadly for users; Xcode free
team for dev). Repo: https://github.com/SkillzNoLogic/winios (private, branch `main`).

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
- **Now (night of 2026-12-20):** target program is Notepad++ portable x64
  (`build/apps/npp`, downloaded, not in git); work on the DLL set it needs, raw performance,
  and the app's import/run flow.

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
- Run x64 hello: `scripts/device-jit-test.sh 00008160-001529522180000A dev.winios.app.46656N78RW -wine-hello -wine-fresh -wine-jit-mb=8 -wine-exe=hello-x86_64.exe`
  → output in `build/wine.log`.
- Gotchas:
  - lldb misses the attach in ~1 of 10 runs: check the log says `jit attached`, else retry.
  - The phone must be unlocked (Auto-Lock: Never while testing).
  - Mac lldb sometimes segfaults; the script retries.
  - Only one agent may use the phone at a time.
- Sideloadly IPA: `scripts/package-ipa.sh` → `build/WiniOS.ipa`.
- StikDebug on-device JIT is **not yet tested** (needs the user to install and pair StikDebug).

## Working conventions (the user's preferences)
- **Name every sub-agent after its job** (e.g. Display-Driver, Font-Builder) and report by that name.
- **Test on device automatically** when work finishes; don't wait to be asked.
- **Commit + push to `main`** after each milestone, ending commit messages with the
  Co-Authored-By line. `vendor/` and `build/` stay ignored; ported changes live in `patches/`.
- Keep a parallel-agent setup where possible (≤ 5), each in its own branch/worktree/dirs;
  one device owner at a time.
- Agents must not edit `docs/ROADMAP.md` / `docs/ARCHITECTURE.md`; the coordinator updates them.
- Explain plans briefly before big new phases; keep reports short with tables.

## Next: M3 plan (was about to start)
1. **Display-Driver** (device owner): new Wine user driver `wineuikit.drv`, modelled on
   `dlls/wineandroid.drv` / win32u window surfaces. **Virtual desktop** composited into one
   buffer shown in a UIView. Input: touch → mouse (tap/long-press/drag), hardware keyboard.
   The explorer.exe `/desktop` and rpcss functionality must run **in-process** (no child
   processes). Branch `winios/m3-display` from `winios/m2-integrate`; patches →
   `patches/wine/m3-display/`. Target: `tests/pe-hello/build/hello-gui-x86_64.exe` (MessageBox)
   visible on device, then clicks reach it. Docs: `docs/m3/display-driver.md`.
2. **Font-Builder** (no device): FreeType for iOS (bundle-signed dylib or static in
   win32u.so), Wine's fonts, iOS system fonts via CoreText if readable from the sandbox,
   else bundled open fonts + registry substitutes (Arial, Tahoma, Segoe UI, …) merged into
   the prefix template. Branch `winios/m3-fonts` (worktree `vendor/wine-fonts-wt`).
   Docs: `docs/m3/fonts.md`.
3. Then: **Signed-DLLs** (ship Wine's PE code as signed pages, so no priming and a debugger
   detach becomes possible), **StikDebug** on-device test (needs the user), the
   no-debugger interpreter mode, and per-app JIT pool sizing / lazy priming.

## Open issues to remember
- One Windows process per app; a program's `exit()` ends the app; child processes unsupported.
- wineboot can't run on device (the template replaces it); explorer/rpcss launches are pending (M3/M5).
- box64ec fault paths (self-modifying code, KUSER fallback, alignment) are untested on device.
- JIT pool priming dominates startup (32 MB ≈ 2.3 s over USB lldb).
- Mixed code+data 16 KB pages use store emulation in ntdll (`unix/winios_store.c`), which is slow under a debugger.
