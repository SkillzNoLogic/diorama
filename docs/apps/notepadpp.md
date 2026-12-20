# Notepad++ on WiniOS

Target program for the first "real application" runs: Notepad++ 8.9.9.1 portable x64
(`npp.8.9.9.1.portable.x64.zip` from the project's GitHub releases; unpacked in `build/apps/npp`,
not in git).

## How it is run today (from the Mac)

```sh
U=00008160-001529522180000A; B=dev.winios.app.46656N78RW
scripts/stage-all.sh --x64 --apps && scripts/device-build.sh $U 46656N78RW
xcrun devicectl device copy to --device $U --domain-type appDataContainer --domain-identifier $B \
  --source build/apps/npp --destination Documents/npp          # once
scripts/device-jit-test.sh $U $B -wine-hello -wine-fresh -wine-gui -wine-scale=2 \
  -wine-app=npp -wine-exe=notepad++.exe -wine-timeout=30 -wine-shot=15
```

`-wine-app=<folder in Documents>` links that folder as `C:\app` and runs `C:\app\<-wine-exe>`.
`-wine-scale=2` gives an 804 x 1556 desktop scaled into the view.

## Log

| When | Result |
|---|---|
| 2026-12-20, run 1 | Program loaded, plugins loaded, main window created, nothing on screen. The first window call came from a DllMain of an import; the in-process desktop thread could not start under the loader lock. |
| 2026-12-20, run 2 | With `patches/wine/apps/0001`: **window on screen 0.36 s after the driver starts** (menus, toolbar, tab bar, editor, status bar). `notepadpp-first-run.png`. JIT attached (Mac lldb), 32 MB code cache. |

## What it needs

- DLL set: `scripts/dll-sets/apps.txt` (103 Wine modules: the import closure of notepad++.exe and
  its plugins from `scripts/dll-closure.py`, plus modules programs load by name). Staged with
  `stage-wine-runtime.sh --apps`; 105 signed images, 37.5 MB of code.
- Unix modules staged with them: crypt32, dnsapi, dwrite, netapi32, secur32, winspool, ws2_32.
