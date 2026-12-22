# M5: SteamCMD as the in-app way to download owned Steam games (scouting, 2026-12-22)

Option 1 of `docs/m5/steam.md`. Everything here was run **on the Mac only** (Apple M2 Pro), never
on the phone. Two Wines, each with a fresh prefix:

- **our CPU path**: the project's host Wine `build/wine-host` (ARM64EC ntdll, the phone's code path)
  with `box64ec.dll` from `build/box64-host-perf-lto/arm64ec/` (dynarec; `BOX64_DYNAREC=0` for the
  interpreter), prefix copied from `build/prefix-template`, as `tests/perf/host-run.sh` does;
- **control**: CrossOver 26.3's Wine (x86_64 under Rosetta), private `WINEPREFIX`.

No account was logged in, only `login anonymous` (not a user account). No emulator, no DRM bypass.
Downloads, prefixes, logs and scripts: `build/steamcmd-scout/` (`scripts/run.sh`, `scripts/ec.sh`,
`scripts/cx.sh`, `probe/noroots.c`, `logs/`). steamcmd version 1797452023 (built 2026-12-16).

## Verdict

**SteamCMD works on our CPU path.** Under the host ARM64EC Wine + box64ec it bootstraps itself,
reaches `Steam>`, logs in anonymously, prints app info and downloads and validates a depot
(Steamworks SDK Redist, appid 1007, 68 MB) with files **byte-identical** to CrossOver's download.
No box64ec fault, no crash, in dynarec or interpreter mode, so there is no box64ec bug to fix and
no patch. It is one 64-bit console process (two for a few seconds while it updates itself).

What stands between this and the phone is not the CPU but integration, all of it S-sized except
the second point:

1. **Root certificates (blocker, small fix).** steamcmd checks every TLS chain against Wine's
   Windows root store (`CertGetCertificateChain`). On iOS that store is empty (crypt32 is built
   without `SecTrustSettings`, `/etc/ssl/certs` does not exist). Simulated on the Mac: steamcmd
   cannot fetch its update manifest (`http error 0`) and hangs at `Connecting anonymously to Steam
   Public...`. Putting the root certificates into the prefix's registry fixes it (measured, §4).
2. **More than one run per app launch.** The first start (and every steamcmd update, every few
   weeks) ends with steamcmd starting itself again with `CreateProcess`. WiniOS has no
   `CreateProcess` and ends the app when a program exits. The update is already complete on disk
   when it relaunches, so simply **running it again** works (measured, §3). That needs either
   "run again in the same app launch" (MP-1 teardown / approach C of `multiprocess.md`) or the user
   closing and reopening the app.
3. **The 32-bit download.** Valve's `steamcmd.zip` holds a 2013 **32-bit** bootstrapper, which
   WiniOS cannot run. Valve's update server also offers the 64-bit `steamcmd.exe` as a plain zip
   (3.2 MB, listed with its SHA-256 in the public manifest); started alone in an empty folder it
   installs the rest itself (measured, §2). The app can fetch that zip on the device.
4. **No console input.** steamcmd reads keys through the console API (`PeekConsoleInputA`,
   `ReadConsoleInputA`); piped or file stdin is **ignored** (both Wines). WiniOS runs programs with
   stdin = `/dev/null` and no console. So everything goes on the command line or in a
   `+runscript` file, and the app's own UI asks for username, password and Steam Guard code.

Effort: **S to M** after the multi-run work; **S** with "close and reopen the app" as the
workaround. Games downloaded this way run only if they start without a running Steam client
(DRM-free); games that call `SteamAPI_Init` need the full client (`steam.md`, option 4), out of
scope here.

## 1. Summary (Mac only)

| Item | Our path: host ARM64EC Wine + box64ec | Control: CrossOver Wine (Rosetta) |
|---|---|---|
| Original `steamcmd.zip` (775 KB, 2013, **i386**) | **cannot start**: `c0000017`, nothing can be mapped below 4 GB (same as the phone) | runs; downloads 32-bit then 64-bit packages, restarts itself several times (`steam.md`) |
| 64-bit `steamcmd.exe` alone (8.0 MB) first run, `+quit` | **works**: downloads 32.7 MB (6 packages), installs, relaunches itself once, exits 0. 8.5 s (dynarec), **84 s (interpreter)** | works, 16 s |
| Later `+quit` (no update) | 5.3 s, 1.6 s CPU, no child process | 5.1 s |
| Reaches `Steam>` | yes (both with a tty and with stdout to a file) | yes |
| `+login anonymous +app_info_update 1 +app_info_print 1007 +quit` | **works**, 18 s | works, 13 s |
| `+login anonymous +app_update 1007 validate +quit` (24 MB download, 68 MB on disk) | **works**, 8.9 s, 2.5 s CPU; interpreter 25.7 s, 46.8 s CPU (about 2 cores busy) | works, 22 s wall, but the same CPU time (2.5 s): the difference is waiting, not computing |
| `validate` of the installed 68 MB | 6.5 s total (dynarec), 19.6 s (interpreter) | – |
| Files compared (SHA-1 of all 8 files) | **identical** to CrossOver's download | – |
| Kill -9 during a download, run again | resumes from the staged files, no new download | – |
| `+runscript` file with `force_install_dir`, `login anonymous`, `app_update` | works | – |
| Windows processes | 1 (`steamcmd.exe`); 2 during the self-update relaunch (parent waits for the child) | same |
| Threads | 16 at `+quit`, 20 idle at `Steam>`, 25 to 38 while downloading | 20 to 36 |
| Memory (max RSS of the steamcmd process) | ~440 MiB dynarec, ~325 MiB interpreter | 180 to 270 MiB |
| CPU at the idle `Steam>` prompt | ~1 % (0.14 s in 15 s) | – |
| box64ec faults, crashes | **none** in 20+ runs | none |
| On disk | 167 MB after the bootstrap (+33 MB cached update packages in `package/`) | same |

Times are wall-clock on the Mac with a fast Sydney Steam cache; download times depend on the
network. CPU time is from `/usr/bin/time -l` (the steamcmd process). The interpreter numbers are the
closest thing to "phone without JIT"; the phone's cores are slower than the M2's, so expect them
to be a few times higher there. Rough guess for a phone without JIT: a few minutes per GB, mostly
decompression and SHA-1 checks; with JIT, network-bound.

## 2. Getting steamcmd onto the device without 32-bit code

| Source | Contents | Usable in WiniOS |
|---|---|---|
| `https://steamcdn-a.akamaihd.net/client/installer/steamcmd.zip` (Valve's documented download) | `steamcmd.exe`, **i386**, 1.7 MB, 2013 | no (32-bit; WoW64 is not in the app) |
| `https://client-update.steamstatic.com/steam_cmd_win64` (the manifest steamcmd itself reads) | VDF: version and, per package, plain `file` + `sha2`, and an LZMA `zipvz` variant | yes, text |
| package `steamcmd_win64` from that manifest, plain zip (`steamcmd_win64.zip.<sha1>`, 3,249,916 bytes) | **`steamcmd.exe`, x64, 8,010,904 bytes**, same SHA-256 (`db8237…b788`) as the one steamcmd installs | **yes**: unzip, start it in an empty folder |

Started alone, the 64-bit exe logs `Downloaded new manifest ... installed version 0`, fetches the six
win64 packages (32.7 MB, `client-update.steamstatic.com`), installs them, prints `Update complete,
launching...` and starts itself (§3). The app only has to do one HTTPS GET for the manifest, one
for the zip, check the SHA-256 and unzip: steamcmd does the rest. (The app should read the file
name from the manifest, not hard-code it: it changes with each steamcmd release.)

## 3. Self-update and restart

| Question | Answer (measured) |
|---|---|
| When | first start of a fresh folder, and whenever Valve ships a new steamcmd (`Checking for available updates...` on every start, 1 to 2 s) |
| What it downloads | the six `*_win64` packages from the manifest (32.7 MB, LZMA `.vz`), into `package/`, then extracts into its folder (`MoveFileTransactedW`, Wine's semi-stub is fine) |
| How it restarts | `CreateProcessW(NULL, "C:\steamcmd\steamcmd.exe <same arguments>")`, then the **parent waits** for the child (polls `NtQueryInformationProcess`) and exits with the child's exit code. Same in both Wines. Not "start and exit at once" |
| Is the update complete before the relaunch? | **yes**: `Committing NTFS transaction`, `Cleaning up`, then `launching`. Test: the relaunched child was killed at once (`kill -9`); the parent exited 1; a plain new run said `Nothing to do`, verified all executable checksums and worked |
| Other process starts | one `CreateProcessW(app "", cmdline " -pid=<n>")` right after a failed Direct3D adapter probe at startup (an optional helper that is not shipped with steamcmd; it fails and nothing else happens) |
| Can it be skipped? | not by a known flag; but with an up-to-date folder there is no restart |

So in WiniOS: **exec-style restart is enough** (end the parent, start the child with the same
command line: the parent only waits to pass on the exit code), and even **no restart at all**
works if the app runs steamcmd again after a run whose output ends with `Update complete,
launching...`. Today's limit is that a run ends the app (`HANDOFF.md`: one Windows process per app
run), so this second run currently means "close and reopen the app".

## 4. Network and TLS

| Need | What steamcmd does | Our host Wine | iOS |
|---|---|---|---|
| HTTPS (update manifest/packages, CM directory, content CDN) | **its own TLS** (HTTP/2 to `*.steamcontent.com`, WebSocket to CM servers on 443); Wine's schannel is not used (`no schannel support` on the host build does not matter) | works | sockets and DNS work on the phone (PuTTY telnet, `docs/apps/putty.md`) |
| Certificate check | `CertOpenSystemStoreW` + `CertGetCertificateChain` on every connection (9 chains in a login, 4 to 5 certificates each) against **Wine's root store** | 151 roots imported from the macOS keychain into the prefix registry | **empty**: `dlls/crypt32/unixlib.c` has no keychain on `__WINIOS__`; the `/etc/ssl/certs` fallback does not exist |
| GetAdaptersAddresses | fails (`returned 2`, an assert line on stdout) | `nsiproxy` not running (`Start=3` in the template) | same; harmless for downloads |

**Empty root store, simulated on the Mac** (`probe/noroots.c`: a `DYLD` interposer making
`SecTrustSettingsCopyCertificates` return "no settings", fresh prefix): every chain ends with
`CERT_TRUST_IS_UNTRUSTED_ROOT` (`0x20`, 1,700+ retries), the bootstrapper logs `Download failed:
http error 0`, and login hangs at `Connecting anonymously to Steam Public...` (killed after
180 s). **Fix, measured:** copy the 151 `Software\Microsoft\SystemCertificates\Root\Certificates\*`
keys into the prefix's `system.reg` **and** an empty `Software\Wine\HostImportedCertificates` key,
with the same empty host store: login, app info and all chains succeed (`error status 0`). The empty
`HostImportedCertificates` key matters: without it Wine marks all cached roots as host-imported
and deletes them because the host has none (`rootstore.c`, `sync_trusted_roots_from_known_locations`).
For WiniOS: put a CA set into `build/prefix-template` this way, or teach crypt32's iOS build to read
a PEM bundle shipped in the app (the latter keeps them up to date with app updates).

## 5. Console input and how the app would drive it

| Way | Result (both Wines) | In WiniOS |
|---|---|---|
| Everything as `+command` arguments, ending with `+quit` | works; stdout is plain text (progress lines `Update state (0x61) downloading, progress: 17.00 (11534336 / 67863136)`) | **fits today's model** (`-run-args`, stdin `/dev/null`, stdout to the log) |
| `+runscript C:\path\job.txt` (`@ShutdownOnFailedCommand 1`, `@NoPromptForPassword 1`, `force_install_dir`, `login`, `app_update`, `quit`) | works; commands are echoed into `logs/console_log.txt` | fits; keeps the command line short |
| Commands piped or redirected into stdin | **ignored**: it sits at `Steam>` forever | no |
| A real terminal (pty, Wine starts its Unix-mode console) | works interactively (`login anonymous`, `app_status 1007`, `quit`) | no conhost and no tty on iOS |
| No `+quit` and stdin `/dev/null` | waits at `Steam>` forever, ~1 % CPU | the app must always end with `quit` or stop the run |

Prompts that would need console input (strings in `steamconsole64.dll` / `steamclient64.dll`, **not
run**: no login allowed tonight): `password:`; `Please check your email for the message from Steam,
and enter the Steam Guard ...`; `Enter the current code from your Steam Guard Mobile Authenticator
app`; `Please confirm the login in the Steam Mobile app on your phone.`;
`FAILED (No cached credentials and @NoPromptForPassword is set)`. The syntax is
`login <username> [<password>] [<Steam guard code>]`. So, without a console:

| Account protection | Flow in WiniOS (expected, untested) |
|---|---|
| Mobile authenticator, approve in the Steam app | one run: `+login user pass`, steamcmd waits for the approval in the Steam app on the same phone |
| Mobile authenticator code | the app asks for the code first, one run: `+login user pass CODE` |
| Email code | run 1 triggers the email and fails (no console to type into); run 2 `+login user pass CODE` |
| Later runs | steamcmd caches a login token in `config/config.vdf`; `+login user` alone should then work |

Privacy: steamcmd writes its full command line to `logs/bootstrap_log.txt` (truncated after ~40
characters) and script lines to `logs/console_log.txt`, and the WiniOS launcher logs its arguments
too. Before the first real login, check with a real account (the owner) what ends up in those
files, and prefer a runscript that the app deletes after the run, or the cached token.

## 6. What WiniOS needs

| Need | Status in WiniOS | Size |
|---|---|---|
| x64 console program, one process | works today (box64ec, console `hello.exe`, PuTTY) | – |
| Root certificates in the Windows store | **missing** (§4) | S |
| Fetch the 64-bit `steamcmd.exe` (manifest + zip + SHA-256 check) | new, in the app | S |
| Run again after the self-update (exec-style or sequential runs) | missing: a run ends the app; workaround: user reopens the app | S on top of MP-1; nothing for the workaround |
| Command-line arguments / runscript | `-run-args` exists for test runs; needs a UI path | S |
| Native UI: username, password, Steam Guard code, app ID, progress (parse stdout or `logs/console_log.txt`) | new | M |
| Network: TCP 443, DNS | works on the phone | – |
| Disk: `C:\steamcmd` ~200 MB, games in `steamapps\common\<installdir>` or `force_install_dir` (must come before `login`) | bottle folder; big games need free space checks | – |
| Long downloads | iOS suspends apps in the background; steamcmd resumes after a kill (measured), so a lost run is just restarted. Interpreter-only speed (§1) | S (keep awake / resume) |
| After download | add the game's exe as a program of the bottle; warn when `steam_api64.dll` is present (the game may need the client) | S |

Not needed: services, `conhost`, 32-bit code, Direct3D (its adapter probe fails harmlessly), JIT
for correctness (the interpreter works, only slower).

## 7. Which downloaded games will run

steamcmd only downloads; it does **not** offer the `Steam3Master` pipe that games' `steam_api64.dll`
connects to (`steam.md` §4). So:

| Game | Runs from the steamcmd download? |
|---|---|
| DRM-free (no `steam_api*.dll`, or one that tolerates a missing client) | yes, as any other program in the bottle |
| Calls `SteamAPI_Init` and quits without the client, or `SteamAPI_RestartAppIfNecessary` | no: needs the full client (`steam.md` option 4) |
| Steam DRM wrapper (`.bind` section) | no |

Not tested tonight (needs a login). The owner's Celeste would be a good first real test once a login
is allowed: its Windows build is 32-bit .NET/XNA (`HANDOFF.md`), so it also needs WoW64.

## 8. Reproduce (Mac only)

```sh
cd build/steamcmd-scout
scripts/ec.sh mkprefix                         # fresh prefix-ec from build/prefix-template + host box64ec
mkdir -p prefix-ec/drive_c/steamcmd && cp dl/win64-plainzip/x/steamcmd.exe prefix-ec/drive_c/steamcmd/
scripts/run.sh ec ec-first 300 'C:\steamcmd\steamcmd.exe' +quit                      # bootstrap
scripts/run.sh ec ec-anon-update 600 'C:\steamcmd\steamcmd.exe' +login anonymous +app_update 1007 validate +quit
BOX64_DYNAREC=0 scripts/run.sh ec ec-interp 600 ...                                  # interpreter
scripts/run.sh cx cx-... 300 'C:\sc64\steamcmd.exe' ...                              # CrossOver control (prefix-cx)
# empty root store: ECPREFIX=$PWD/prefix-ec-noroots EC_INSERT=$PWD/probe/noroots.dylib scripts/run.sh ec ...
```

`run.sh <cx|ec> <tag> <timeout> <command...>` writes `logs/<tag>.{out,err,ps,wall}`: stdout, stderr
with `/usr/bin/time -l`, and a process sample every 0.5 s (pid, RSS, CPU time, threads) of the
processes whose working folder is under `build/steamcmd-scout`. Sampling slows short runs by 1 to
3 s. steamcmd's own logs are in `<prefix>/drive_c/steamcmd/logs/` (`bootstrap_log.txt`,
`connection_log.txt`, `content_log.txt`, `console_log.txt`).

## 9. On the phone (iPhone 18 Pro, iOS 27.0.1), 2026-12-22

Anonymous login, download of app 1007 (68 MB). With StikDebug-style JIT and without.

| Test | Result |
|---|---|
| Self-update, then steamcmd starts itself again | works (JIT) |
| Download, JIT | works, 3 of 3 |
| Download, no JIT (interpreter) | works, 3 of 3 |

Highest memory of the app (`phys_footprint`, `-wine-mem-log=25`) during the same download:

| Mode | Before | After |
|---|---|---|
| JIT | 554 MB | 264 to 269 MB (258 to 259 MB in two later runs) |
| No JIT | 420 MB | 149 to 156 MB |

What made the difference:

| Change | Where |
|---|---|
| Debug data stripped from `xtajit64.dll` | `scripts/stage-wine-runtime.sh` |
| Compact jump table in Box64 (`SAVE_MEM`); geometric mean of the speed tests 0.989, worst 0.95 | `patches/box64/0052` |
| DLLs mapped from a cache of ready-made files, so their pages are clean | `patches/wine/mp/0021`; off with `-wine-image-cache=off` |
| No full-screen surface for an empty desktop | `patches/wine/mp/0020`, `wi_display.c` |

Not tested: a login with an account (the owner's to do) and starting a downloaded game.
