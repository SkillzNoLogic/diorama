# M2: Windows cross-compiler toolchain (llvm-mingw)

**Version:** llvm-mingw `20261215`, UCRT, macos-universal (clang/lld 23.1.8)
**Path:** `vendor/llvm-mingw` (`vendor/llvm-mingw/bin/clang`), about 765 MB installed
**Install:** `scripts/bootstrap-toolchain.sh`. The version and sha256 are pinned
(`b4351e7d…3c783bf46c`). The tarball is cached in `build/downloads/`. The script does
nothing if `vendor/llvm-mingw/.winios-version` already matches, and `--force` reinstalls.

## Target triples in `bin/`
`x86_64`, `i686`, `aarch64`, `arm64ec`, `armv7` (`-w64-mingw32`, plus `…-w64-mingw32uwp` variants).
Each triple has `-clang`, `-clang++`, `-ld`, `-dlltool`, `-windres` and **`-widl`**.
`lld-link`, `llvm-rc`, `llvm-dlltool` and `llvm-objdump` are also included.
- There is no separate `arm64ec-w64-mingw32/` sysroot. arm64ec uses the
  `aarch64-w64-mingw32/` sysroot, whose import and CRT libs are hybrid ARM64/ARM64EC.
- Wine's PE side needs `aarch64-w64-mingw32-clang`, `arm64ec-w64-mingw32-clang` and widl.
  All of them are present.

## Proof: `tests/pe-hello/build.sh`
Outputs go to `tests/pe-hello/build/`. Machine fields were read from the PE header:

| exe | machine | subsystem | CHPE metadata | `file` |
|---|---|---|---|---|
| hello-x86_64.exe | 0x8664 (AMD64) | console | none | PE32+ console x86-64 |
| hello-aarch64.exe | 0xAA64 (ARM64) | console | none | PE32+ console Aarch64 |
| hello-arm64ec.exe | **0x8664** | console | **present** (load-config CHPEMetadataPointer ≠ 0) | PE32+ console x86-64 |
| hello-gui-x86_64.exe (`-mwindows`, MessageBoxA) | 0x8664 | GUI | none | PE32+ GUI x86-64 |

ARM64EC images have the AMD64 machine field. The CHPE metadata in the load config is
what marks them as ARM64EC. 0xA641 never shows up in a linked image.

**ARM64X:** `lld-link -machine:arm64x` linked a minimal no-CRT DLL from one aarch64 object
plus one arm64ec object. The result has machine 0xAA64 and is a hybrid image. Linking an
ARM64X DLL against the mingw CRT with plain `lld-link` failed: it needs `__CTOR_LIST__`
and `__os_arm64x_*` symbols, and the mingw `ld` driver has no arm64x mode. Wine does not
need this, because it supplies its own CRT (winecrt0) and load config.

The executables were built and checked only. None has been run yet: that needs Wine.
