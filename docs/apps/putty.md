# PuTTY on WiniOS

PuTTY 64-bit x86 (`putty.exe` from the project's site, in `build/apps/putty`, not in git), a single
exe. Its import closure is inside `scripts/dll-sets/apps.txt`; nothing had to change.

```sh
xcrun devicectl device copy to --device $U --domain-type appDataContainer --domain-identifier $B \
  --source build/apps/putty/putty.exe --destination Documents/putty.exe
scripts/device-jit-test.sh $U $B --no-debugger -run-bottle=tools -import-from-documents=putty.exe \
  -run-screen=fit -wine-scale=2 -wine-shot=6
```

2026-12-20, no debugger: the configuration dialog is on screen 0.04 s after the display driver
starts. Log notes: `secur32: no schannel support`, `Failed to open service manager` (no services
on iOS). Not tried yet: opening a connection.
