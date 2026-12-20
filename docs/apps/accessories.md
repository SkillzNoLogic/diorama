# Included programs (Wine's accessories)

Wine's own programs are native ARM64 code. Staged with `--apps` from
`scripts/dll-sets/accessories.txt`, their code is part of the signed code in the bundle, so they
run at full speed with **no JIT and no debugger**. Everything they import was already in
`scripts/dll-sets/apps.txt`; the runtime grew by 9 MB.

2026-12-21 on the phone, no debugger, 1206 x 2334 at 200 % (`-wine-hello -wine-gui -wine-app=acc
-wine-exe=<name>.exe -wine-scale=3 -wine-dpi=192`, the exes copied to `Documents/acc`):

| Program | First window after the driver starts | Notes |
|---|---|---|
| notepad.exe | 0.02 s | |
| wordpad.exe | 0.10 s | fills the screen, toolbars drawn |
| winefile.exe (file manager) | 0.02 s | |
| regedit.exe | 0.02 s | |
| winecfg.exe | 0.02 s | dialog sits in the top left corner, not centred |
| taskmgr.exe | 0.03 s | |
| winemine.exe (Minesweeper) | 0.02 s | draws fixed-size bitmaps: a 172 x 210 pixel window at any DPI, so it wants a 1 pixel per point desktop |

They are the only ARM64 programs that run without JIT (imported ARM64 programs are not signed).

## From a bottle

The bottle page lists them under "Included programs" (Notepad, WordPad, Minesweeper, File Manager,
Registry Editor, Task Manager, Wine Configuration, Clock, Control Panel). An ARM64 program in
`C:\windows\system32` whose file is also in the bundle does not need JIT; imported ARM64 programs
still do. Minesweeper runs on a 1 pixel per point desktop (402 x 778 on the phone), the others on
the automatic native / 200 % one.

Verified on the phone with no debugger (2026-12-21):

| Command | Result |
|---|---|
| `-run-bottle=tools '-run-exe=C:\windows\system32\winemine.exe' '-wine-tap=40,120@4;80,160@5;120,200@6'` | window in 0.01 s, the three taps uncover cells, timer counts |
| `-run-bottle=tools '-run-exe=C:\windows\system32\notepad.exe' '-wine-type=...@5'` | maximized at 1206 x 2334, typed text shown |
