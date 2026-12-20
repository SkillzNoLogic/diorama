# M3: Fonts

Wine on iOS had no FreeType, so win32u had no font backend and GUI text could not render.
This adds: FreeType for iOS (static, inside `win32u.so` / `dwrite.so`), Wine's own fonts,
a small set of open fonts mapped to the Windows font names, and iOS system fonts through
CoreText. Date: 2026-12-20. Branch `winios/m3-fonts` (worktree `vendor/wine-fonts-wt`),
3 commits on `winios/m2-integrate`, exported to `patches/wine/m3-fonts/`.

**Status: everything builds and is verified on the Mac. Nothing here has run on the device
yet** (Display-Driver owns the phone). §8 says exactly what is verified and what is assumed;
§9 is the check to run on the device.

| Piece | Result |
|---|---|
| FreeType 2.15.0, static, `arm64-apple-ios27.0` | `build/freetype-ios/lib/libfreetype.a` |
| iOS `win32u.so` with FreeType | links; 2,916,360 bytes (was 2,119,328); stripped 2.6 MB (+0.7 MB) |
| iOS `dwrite.so` with FreeType | links; 813,224 bytes (was 51,488); stripped 0.72 MB |
| Fonts to bundle | 77 files, 7.5 MB (4.0 MB zipped): `build/fonts-runtime/` |
| Windows font names | `build/fonts-runtime/fonts.reg`, imported into the prefix template |
| Mac check (host Wine + the same code path) | PASS, with and without system fonts |

## 1. FreeType for iOS: `scripts/build-freetype-ios.sh`

```
scripts/build-freetype-ios.sh          # iOS arm64   -> build/freetype-ios/
scripts/build-freetype-ios.sh --host   # macOS arm64 -> build/freetype-host/  (sfnt2fon, Mac check)
```
- Source: `freetype-2.15.0.tar.xz` from download.savannah.gnu.org (SourceForge as fallback),
  sha256 `93cd47eb…dea1dd5` (the same hash Homebrew's formula pins), cached in
  `build/downloads/`, unpacked to `vendor/freetype/freetype-2.15.0/`. Not patched.
- CMake, Release `-O2 -g`, static, PIC. `libfreetype.a` is 3.9 MB with DWARF, platform 2
  (iOS), minos 27.0.
- zlib from the SDK. No HarfBuzz, Brotli, libpng, bzip2: Wine uses none of what they add
  (libpng would only decode colour-bitmap glyphs, which GDI can't draw).
- **HVF stays on.** FreeType 2.15 finds Apple's `<hvf/Scaler.h>` + `libhvf` in the SDK and
  uses it for fonts with an `hvgl` table instead of `glyf`, which is what Apple's current
  PingFang (the system Chinese font) is. Without it those fonts load but draw nothing.
  Cost: one extra system library, linked weak (`-Wl,-weak-lhvf`) so a missing
  `/usr/lib/libhvf.dylib` can't keep `win32u.so` from loading.
- Each output dir has `wine-flags.sh` with the `FREETYPE_CFLAGS` / `FREETYPE_LIBS` for Wine:
  `-Wl,-load_hidden,<…>/libfreetype.a -lz -Wl,-weak-lhvf`.

### Static, not a dylib
Wine normally `dlopen()`s FreeType by soname (`SONAME_LIBFREETYPE`). Both options were
possible on iOS; static was chosen:

| | Static in `win32u.so` (chosen) | Bundled `libfreetype.dylib` |
|---|---|---|
| Wine changes | configure option + ~40 lines (no dlopen/dlsym) | also needed: `dlopen("libfreetype.6.dylib")` is a bare name, which iOS won't find; the path would have to be patched in |
| Shipping | nothing new to sign or stage | one more Mach-O to stage and sign inside the bundle |
| Symbols | `-load_hidden`: FreeType's symbols stay local, so no clash if the app ever links another FreeType | exported |
| Size | `win32u.so` +0.7 MB, `dwrite.so` +0.7 MB (two private copies) | one copy, ~0.8 MB |
| Signed-DLLs plan | unaffected (Unix libs are already signed dylibs) | same |

The only cost is FreeType twice (GDI and DirectWrite), about 0.7 MB.

## 2. Wine patches (`patches/wine/m3-fonts/`)

| # | Commit | What |
|---|---|---|
| 1 | configure: Add `--with-freetype=static` | Checks that `FREETYPE_CFLAGS`/`FREETYPE_LIBS` link, defines `HAVE_FREETYPE_STATIC`, substitutes `FREETYPE_STATIC_LIBS` (added to the Unix libs of win32u and dwrite). `dlls/win32u/freetype.c`, `dlls/dwrite/freetype.c` and `tools/sfnt2fon` then call `FT_*` directly; the `pFT_*` names stay as constant pointers, so the rest of the code is untouched. Carries the regenerated `configure` and `include/config.h.in` (autoconf 2.73). |
| 2 | win32u: Enumerate the iOS system fonts | §5. |
| 3 | win32u: Let SystemLink entries resolve to replaced font families | §4, fallback glyphs. |

`scripts/build-wine-ios.sh` now passes `--with-freetype=static --disable-fonts
FREETYPE_CFLAGS=… FREETYPE_LIBS=…` when `build/freetype-ios/` exists **and** the checkout's
`configure` knows the option; otherwise it still passes `--without-freetype`. It reconfigures
by itself when that state changes. New environment overrides `WINE_SRC` / `WINE_OUT` build
another checkout into another dir (used here: `build/wine-ios-fonts`).

`fonts/` stays disabled in the Wine build on purpose. The `.fon` files are made by Wine's
host tool `sfnt2fon`, and the one in `vendor/wine-build-tools` was built without FreeType;
rebuilding the tools would trigger a full 40-minute iOS rebuild. `scripts/stage-fonts.sh`
builds its own `sfnt2fon` instead (§3).

Link check of the iOS `win32u.so` (`build/wine-ios-fonts/dlls/win32u/win32u.so`):
- `LC_BUILD_VERSION` platform 2, minos 27.0.
- 213 local `FT_*` symbols, 0 exported, 0 undefined; no `dlopen` of FreeType left.
- New dependencies: `/usr/lib/libz.1.dylib`, `/usr/lib/libhvf.dylib` (weak). CoreText,
  CoreGraphics and CoreFoundation were already there.
- `dwrite.so`: same, plus `ntdll.so` only.

Only `win32u.so`, `dwrite.so` and what they depend on were built in `build/wine-ios-fonts`,
not the whole tree. In the real build dir about 95 of 7,900 objects depend on `config.h`, so
the reconfigure costs a few minutes, not a full rebuild.

## 3. The fonts: `scripts/stage-fonts.sh`

```
scripts/stage-fonts.sh                            # -> build/fonts-runtime/
scripts/stage-fonts.sh --into build/wine-runtime  # also copy into the staged runtime
```
```
build/fonts-runtime/
  wine/share/wine/fonts/    77 files, 7,527,792 bytes  (<data_dir>/fonts)
  fonts.reg (+ fonts.reg.txt, a readable copy)
  licenses/                 6 texts
  MANIFEST.txt              size + sha256 of every file, sources
```
`<data_dir>/fonts` is where an installed Wine keeps its fonts, and win32u loads every file in
it at start-up (`load_file_system_fonts`). On iOS `data_dir` is `WiniOS.app/wine/share/wine`,
so the fonts are bundled once and shared by all bottles; nothing is copied into
`C:\windows\Fonts`. A font the user drops into a bottle's `C:\windows\Fonts` is picked up too
(checked on the Mac).

| Set | Files | Bytes | Source | Licence |
|---|---|---|---|---|
| Wine TrueType: Tahoma, Tahoma Bold, Marlett, Symbol, Wingdings, Webdings | 6 | 329,036 | `fonts/*.ttf`, checked into Wine's tree | LGPL 2.1+ (Wine) |
| Wine bitmap `.fon`: System, Fixedsys, Courier, MS Sans Serif, Small Fonts (all code pages) | 50 | 483,152 | generated from `fonts/*.ttf` | LGPL 2.1+ (Wine) |
| Liberation Sans / Serif / Mono 2.1.5 (4 styles each) | 12 | 4,359,164 | github.com/liberationfonts, sha256 `7191c669…` | SIL OFL 1.1 |
| DejaVu Sans, Sans Bold, Sans Mono, Sans Mono Bold 2.37 | 4 | 2,135,464 | dejavu-fonts.org (SourceForge zip), sha256 `7576310b…` | Bitstream Vera + Arev licence, DejaVu changes public domain |
| Selawik 1.01 (Regular, Bold, Light, Semibold, Semilight) | 5 | 220,976 | github.com/microsoft/Selawik, sha256 `3f62c51e…` | SIL OFL 1.1 |

- Wine's `.ttf` files are already in the source tree. `fontforge` (not installed) is only
  needed to regenerate them from the `.sfd` sources, which nothing here does.
- The `.fon` files follow the same rules `makedep` writes into `fonts/Makefile` (the
  `#pragma makedep font` lines in each `.sfd`). All 50 are byte-identical to the ones in
  CrossOver 26.3's Wine on this Mac.
- The host `sfnt2fon` is compiled from the Wine tree against `build/freetype-host` into
  `build/fonts-tools/`.
- Open fonts are fetched once into `build/downloads/`, sha256-checked, unpacked into
  `vendor/fonts/<name>/`. The Liberation and Selawik hashes equal the ones Homebrew's casks
  pin; DejaVu's too.
- Liberation is metric-compatible with Arial / Times New Roman / Courier New. Selawik is
  Microsoft's metric-compatible stand-in for Segoe UI (Latin only). DejaVu adds coverage:
  Greek, Cyrillic, Arabic, Hebrew, Armenian, Georgian, symbols, arrows, box drawing.
- **No CJK, Thai or Indic font is bundled.** Those come from the iOS system fonts if the
  sandbox lets us read them (§5). A bundled CJK font is 4 MB (Droid Sans Fallback) to 16+ MB
  (Noto Sans CJK) and is an open decision (§10).

### Licences: what has to ship
`build/fonts-runtime/licenses/` (copied to `wine/share/licenses/` by `--into`):
`Liberation-OFL-1.1.txt` (+ `AUTHORS`), `Selawik-OFL-1.1.txt`, `DejaVu-LICENSE.txt`,
`Wine-fonts-LGPL-2.1.txt`, `FreeType-FTL.txt`.
- OFL 1.1 (Liberation, Selawik): bundling with software is allowed; the copyright notice and
  licence must be included; the fonts must not be sold on their own. Both have Reserved Font
  Names. The files are shipped unmodified, and the Windows names are registry aliases, not
  renamed fonts, so the reserved names are not affected.
- DejaVu / Bitstream Vera: free to redistribute, notice must be included, not sold alone.
- FreeType is used under the FreeType License (FTL): the app's credits must say that it uses
  FreeType, e.g. "Portions of this software are copyright © 2026 The FreeType Project
  (www.freetype.org). All rights reserved."
- The app needs an acknowledgements screen or file for these. Not done here (`App/` is
  Display-Driver's).

## 4. Windows font names: `fonts.reg`

Imported into the prefix template by `scripts/build-prefix-template.sh` (§6). Two mechanisms:

**`HKCU\Software\Wine\Fonts\Replacements`** (42 values, `REG_MULTI_SZ`, the first installed
family in the list wins). win32u enumerates the Windows name as a family of its own, backed
by the replacement's faces: `EnumFontFamilies` lists "Arial" and `GetTextFace` returns
"Arial". An entry is skipped when a real font of that name is installed, so the real Arial
among the iOS system fonts, or fonts a user installs, take over automatically.

| Windows name | Backed by | Match |
|---|---|---|
| Arial, Helvetica | Liberation Sans | metric-compatible |
| Times New Roman | Liberation Serif | metric-compatible |
| Courier New | Liberation Mono | metric-compatible |
| Segoe UI, Segoe UI Light / Semilight / Semibold | Selawik (same weights), then Tahoma | metric-compatible |
| Microsoft Sans Serif, Calibri | Liberation Sans | similar |
| Verdana, Trebuchet MS, Lucida Sans Unicode, Arial Unicode MS, Segoe UI Symbol | DejaVu Sans | similar / coverage |
| Georgia, Cambria, MS Serif | Liberation Serif | serif stand-in |
| Consolas, Lucida Console | Menlo (iOS), then DejaVu Sans Mono | same advance width |
| SimSun, NSimSun, SimHei, Microsoft YaHei (UI) | PingFang SC, then Heiti SC | **system fonts only** |
| PMingLiU, MingLiU, Microsoft JhengHei (UI) | PingFang TC, then Heiti TC | **system fonts only** |
| MS Gothic, MS PGothic, MS UI Gothic, Meiryo (UI), Yu Gothic (UI) | Hiragino Sans | **system fonts only** |
| MS Mincho, MS PMincho | Hiragino Mincho ProN | **system fonts only** |
| Gulim, Dotum, Batang, Malgun Gothic | Apple SD Gothic Neo | **system fonts only** |

**`HKLM\…\FontSubstitutes`** (name mapping at selection time, not enumerated): added
`Segoe UI Variable` (+ Text / Display / Small) → `Segoe UI`. Already written by wineboot and
win32u: `MS Shell Dlg`, `MS Shell Dlg 2` → Tahoma; `Helv` → MS Sans Serif; `Tms Rmn`,
`Times` → Times New Roman; `Helvetica` → Arial.

Names that need nothing: **Tahoma, MS Sans Serif, System, Fixedsys, Courier, Small Fonts,
Marlett, Symbol, Wingdings, Webdings** are Wine's own fonts.

With the bundled fonts alone a Windows program sees 39 families: Arial, Arial Unicode MS,
Calibri, Cambria, Consolas, Courier, Courier New, DejaVu Sans, DejaVu Sans Mono, Fixedsys,
Georgia, Helvetica, Liberation Mono / Sans / Serif, Lucida Console, Lucida Sans Unicode,
Marlett, Microsoft Sans Serif, MS Sans Serif, MS Serif, Segoe UI (+ Light, Semibold,
Semilight, Symbol), Selawik (+ Light, Semibold, Semilight), Small Fonts, Symbol, System,
Tahoma, Times New Roman, Trebuchet MS, Verdana, Webdings, Wingdings. An unknown name falls
back to Liberation Sans.

### Fallback glyphs (font linking)
win32u gives every text font the links of "Microsoft Sans Serif" and "Tahoma" as child
fonts. The default link lists name Microsoft's files (`SEGUISYM.TTF,Segoe UI Symbol`,
`SIMSUN.TTC,SimSun` …), and upstream drops an entry when the file name doesn't match, which
is always the case for a replaced family. Patch 3 lets such an entry use the first face of
the replacing family. Result: DejaVu Sans (as "Segoe UI Symbol") is the last-resort font for
every font, and the system CJK fonts (as SimSun, MS UI Gothic, Gulim, PMingLiU) are linked
when they exist. The `SystemLink` registry key itself is not edited, because win32u rewrites
it whenever the ANSI code page changes (a Japanese or Chinese device locale would wipe it).

Font smoothing: the template already has `FontSmoothing=2`, `FontSmoothingType=1`
(greyscale). That is the right setting for a scaled desktop on a non-RGB-stripe panel;
ClearType would show colour fringes. Left as is.

## 5. iOS system fonts

Wine's macOS code (`load_mac_fonts`) calls `CTFontManagerCopyAvailableFontURLs()`, which the
iOS SDK marks unavailable. Patch 2 gets the same list on iOS from
`CTFontCollectionCreateFromAvailableFonts()` → `CTFontCollectionCreateMatchingFontDescriptors()`
→ `kCTFontURLAttribute` of each descriptor (all three exist on iOS). From there on the code
is shared with macOS: every distinct file path is `mmap`ed and handed to FreeType as an
external font. Wine needs **file paths**; it never asks CoreText for glyphs.

Whether that works on a device depends on two things that can't be tested on the Mac:
1. CoreText must return `file://` URLs for the system fonts (on iOS they live under
   `/System/Library/Fonts/{Core,CoreUI,CoreAddition,LanguageSupport,…}`, downloadable ones
   under `/private/var/MobileAsset/…`).
2. The app sandbox must allow `open` + `mmap` of those files. Other FreeType-based
   engines are reported to read `/System/Library/Fonts` from inside an app, but this has
   not been measured for this app on iOS 27.

Both are **assumed**. If either fails nothing breaks: the bundled set of §3 is complete on
its own for Latin, Greek, Cyrillic and the scripts DejaVu covers, and only the "system fonts
only" rows of §4 stay empty.

Two environment variables (set with `-wine-env=`), read by win32u on iOS:

| Variable | Effect |
|---|---|
| `WINIOS_FONT_DIAG=1` | prints one summary line: descriptors, distinct files, unreadable files, files without a usable face, faces added, milliseconds; plus the first 8 unreadable / unusable paths |
| `WINIOS_SYSTEM_FONTS=0` | skips the system fonts completely (bundled and bottle fonts only) |

Known limits, all by Wine's design: families whose name starts with a dot are ignored (the
San Francisco UI font is `.SF UI`), Type 1 fonts are skipped, Apple Color Emoji has no
outlines FreeType can draw without libpng.

## 6. Prefix template

`scripts/build-prefix-template.sh` imports `build/fonts-runtime/fonts.reg` with `reg import`
right after `wineboot --init` when the file exists (`--no-fonts` skips it). The host Wine
has no FreeType, so only the registry values are written and nothing about the Mac's fonts
can leak in. The manifest records the sha256 of the imported file. The template stays
50 MB / 7.0 MB; `windows/Fonts` stays empty.

Two side changes in the same scripts:
- `PREFIX_OUT` / `PREFIX_WORK` environment overrides, so a template can be built next to
  the live one. That is how this was tested: `build/prefix-template-fonts` (the real
  `build/prefix-template` was not touched, because Display-Driver stages from it).
- `fix-registry.py` now deletes `HKLM\Software\Wine\Drives` `d:`…`z:`. mountmgr records a
  drive type for every volume mounted on the Mac during wineboot; today that was the device
  pairing image (`"d:"="floppy"`). It was a host leak that made the template depend on what
  was mounted; unrelated to fonts, found while diffing.

Bottles created from an older template have no replacements: recreate them (`-wine-fresh`).

Worth knowing: win32u records the external fonts it found under `HKLM\…\Fonts` with their
full path. The bundle path changes with every install, so those entries go stale and are
rewritten on the next start. Wine handles that itself; not checked on a device.

## 7. Integration steps (Display-Driver)

Done. Steps 6 and 7, plus the signed code, are now one command: `scripts/stage-all.sh --x64`.
The device check of §9 is step 3 of `docs/m3/device-test-plan.md`.

1. **Merge the branch**: `git -C vendor/wine merge winios/m3-fonts` into `winios/m3-display`
   (or `git am patches/wine/m3-fonts/*.patch`). A trial merge with today's `m3-display` tip
   (`28ea663`) is clean. If `configure` ever conflicts, keep `configure.ac` from both sides
   and run `autoconf && autoheader`.
2. `scripts/build-freetype-ios.sh` (already built: `build/freetype-ios/`).
3. `scripts/build-wine-ios.sh`: it sees the new `configure` and reconfigures with FreeType by
   itself. Expect ~95 objects to recompile and the Unix libs to relink.
   Check: `nm build/wine-ios/dlls/win32u/win32u.so | grep -c ' t _FT_'` → 213.
4. `scripts/stage-fonts.sh` (already staged: `build/fonts-runtime/`).
5. `scripts/build-prefix-template.sh --no-build` → template with the font names (~2 min).
6. `scripts/stage-wine-runtime.sh …` as before. It must stage `win32u.so` (and `dwrite.so`
   if `dwrite.dll` is staged) from the new build.
7. `scripts/stage-fonts.sh --into build/wine-runtime` **after** step 6 (which wipes that
   dir). It adds `wine/share/wine/fonts/` (7.5 MB), `wine/share/licenses/` and
   `tests/fonttest-*.exe`. The existing "Bundle Wine runtime" build phase copies
   `build/wine-runtime/wine` whole, so `project.yml` needs no change.
8. Run the device check (§9).

`scripts/build-wine-ios.sh --apply-patches` knows the whole chain: ios-build, inproc-server,
m2-integrate, m3-fonts, m3-display, m3-signed.

IPA cost: fonts 7.5 MB (4.0 MB compressed), `win32u.so` +0.7 MB, `dwrite.so` +0.7 MB.

## 8. Verified and assumed

**Verified on the Mac**
- FreeType 2.15.0 builds for iOS arm64 and macOS; the iOS archive is platform 2, minos 27.0.
- Wine cross-configures for iOS with `--with-freetype=static`; `win32u.so` and `dwrite.so`
  compile without warnings and link (§2).
- The 3 patches re-apply to `winios/m2-integrate` and give the branch's exact tree.
- `tests/fonts/run-host.sh`: the macOS host Wine (APFS clone of `build/wine-host`, which is
  left alone) with `win32u.so` relinked from the branch's `freetype.c` + `font.c` and the
  static host FreeType. This is the same static code path, and because the host build is
  compiled with `-D__WINIOS__` it runs the **iOS** CoreText enumeration, not the macOS one.
  `tests/fonts/fonttest.exe` (aarch64) in fresh copies of the font-enabled template:

  | Run | Families | Result |
  |---|---|---|
  | bundled fonts + the Mac's system fonts | 285 (295 files, 587 faces, 0 unreadable; 175 ms cold, ~16 ms warm) | PASS; CJK linked from Tahoma: Han, Kana, Hangul |
  | bundled only (`WINIOS_SYSTEM_FONTS=0`) | 39 | PASS; all 37 required names select the right face and draw; DejaVu fallback works; no CJK (expected) |

  Rendered samples: `fonts-host-bundled-only.png`, `fonts-host-system-fonts.png` (this dir).
- The 50 generated `.fon` files are byte-identical to CrossOver 26.3's.
- FreeType + `libhvf` draws the `hvgl` PingFang on macOS (standalone test, glyph for U+4E2D).
- A font copied into the bottle's `C:\windows\Fonts` is enumerated.
- `fonts.reg` goes into the template through `build-prefix-template.sh`.

**Not verified**
- Anything on iOS: that `win32u.so` with FreeType loads and renders on the device.
- That CoreText on iOS returns file URLs and the sandbox lets FreeType read them (§5).
- The iOS family names in the "system fonts only" rows. They are the documented iOS names;
  on this Mac `PingFang SC` is not in the font collection (macOS keeps PingFang as a hidden
  `.PingFang UI` font), so the Chinese rows resolved through `Heiti SC` here, the Japanese
  and Korean ones through the same names as on iOS.
- Start-up cost of the system-font scan on the device (the in-process server starts fresh
  on every launch, so the scan runs every time; `WINIOS_FONT_DIAG` prints the time).
- `dwrite.so` with FreeType: it links, but DirectWrite has not been run anywhere.
- `fonttest-x86_64.exe` / `-arm64ec.exe` build but were not run (the host Wine can't run x64).
- A full `make` of the iOS tree with the new configure flags (only win32u, dwrite and their
  dependencies were built).

## 9. Device check

After the steps of §7, with the GUI DLL set staged (gdi32, user32, win32u and their imports):
```
scripts/device-jit-test.sh <udid> <bundle-id> -wine-hello -wine-fresh -wine-jit-mb=<enough> \
    -wine-exe=fonttest-aarch64.exe -wine-env=WINIOS_FONT_DIAG=1
```
Add `-wine-env=FONTTEST_LIST=1` to print every family. `fonttest` is a console program that
only uses memory DCs. In `build/wine.log`:

| Output | Meaning |
|---|---|
| `winios: system fonts: N descriptors, F files, 0 unreadable, …, X faces added, T ms` | system fonts work; T is the per-launch cost |
| `… F files, F unreadable …` + `can't read /System/Library/Fonts/…` lines | the sandbox blocks the files: set `WINIOS_SYSTEM_FONTS=0` for good and decide on a bundled CJK font |
| `CoreText returned no font list` or `0 descriptors` | the CoreText call doesn't work as assumed |
| no `winios:` line at all | win32u.so has no FreeType, or GDI never initialised |
| `fonttest: N families enumerated` | 39 = bundled only; a few hundred = system fonts too |
| table rows marked `<-- FAIL`, final `fonttest: PASS/FAIL` | a promised Windows name didn't resolve or drew nothing |
| `font linking from Tahoma to system CJK fonts: Han yes …` | CJK text will render in any font |

`fonttest.exe --bmp C:\sample.bmp` writes a bitmap with one line per font to look at.

## 10. Open questions

1. **Are the system fonts readable in the sandbox?** Decides everything CJK. §9 answers it.
2. **Bundle a CJK font if they are not** (or even if they are, for predictability)? 4–16 MB.
3. **DPI.** The template says 96 dpi. On a phone the virtual desktop will be scaled; if
   Display-Driver raises `LogPixels`, the bitmap fonts (System, MS Sans Serif) only have 96
   and 120 dpi strikes and get scaled.
4. **Per-launch font scan.** Wine's font cache lives in a volatile registry key that dies
   with the in-process server. If the device number is high, persist it or default to
   `WINIOS_SYSTEM_FONTS=0`.
5. **Acknowledgements screen** for the font and FreeType licences (§3).
6. `libhvf` is a public SDK library, but its `.tbd` lists only `arm64e`. Linking for arm64
   works and the Mac loads it; on the device it is weak-linked, so the worst case is no
   glyphs from `hvgl` fonts, not a load failure.

## Files

| Path | What |
|---|---|
| `scripts/build-freetype-ios.sh` | FreeType for iOS / host |
| `scripts/stage-fonts.sh` | fonts, `fonts.reg`, licences → `build/fonts-runtime/` (`--into` a staged runtime) |
| `scripts/build-wine-ios.sh` | static FreeType when available; `WINE_SRC` / `WINE_OUT` |
| `scripts/build-prefix-template.sh`, `scripts/prefix-template/fix-registry.py` | import `fonts.reg`; `PREFIX_OUT` / `PREFIX_WORK`; stray drive letters |
| `patches/wine/m3-fonts/0001…0003` | the Wine series |
| `tests/fonts/fonttest.c`, `build.sh`, `run-host.sh` | font check program, Mac verification |
| `build/wine-ios-fonts/` | iOS `win32u.so` / `dwrite.so` built from the branch |
| `build/prefix-template-fonts/` (+ `.tar.zst`, `.manifest`) | template built with `fonts.reg`, for reference |
| `build/wine-host-fonts/` | APFS clone of the host Wine with FreeType (no real disk use) |
