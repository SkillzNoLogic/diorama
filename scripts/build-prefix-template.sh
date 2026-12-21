#!/usr/bin/env bash
# Build the WiniOS bottle template: a Wine 12.0-rc3 prefix made by `wineboot --init` on the
# Mac, then cleaned up so the app can copy it into every new bottle (iOS can't run wineboot,
# it spawns processes). Docs: docs/m2/prefix-template.md
#
# Output:
#   build/prefix-template/            the template (copy as Bottles/<uuid>/prefix)
#   build/prefix-template.tar.zst     the same, archived
#   build/prefix-template.manifest    system32 placeholder manifest + sizes
#
# Usage: scripts/build-prefix-template.sh [--no-build] [--full-dlls] [--no-fonts] [--box64ec <path/to/box64ec.dll>] [-jN]
#   --no-build    reuse build/wine-host as is
#   --full-dlls   keep wineboot's full builtin copies in system32 (default: placeholders)
#   --no-fonts    don't import build/fonts-runtime/fonts.reg
#   --box64ec P   also copy P into system32 (the Wow64\amd64 value names box64ec.dll either way)
#
# Fonts (docs/m3/fonts.md): when build/fonts-runtime/fonts.reg exists (scripts/stage-fonts.sh) it
# is imported after wineboot: font Replacements in HKCU and FontSubstitutes in HKLM that map the
# Windows font names to the fonts in the app bundle. The font files are not part of the template.
#
# PREFIX_OUT / PREFIX_WORK (environment) redirect build/prefix-template and build/prefix-work,
# e.g. to try a change without replacing the template other scripts are staging from.
#
# Host Wine: vendor/wine-host-wt (git worktree of vendor/wine at c8cb728 = wine-12.0-rc3), branch
# winios/prefix-host = patches/wine/prefix-host/* + patches/wine/ios-build/0008..0010 (TEB in TSD
# slot 6). Built for macOS arm64 with PE archs aarch64,arm64ec into build/wine-host.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SRC="${ROOT}/vendor/wine-host-wt"
BUILD="${ROOT}/build/wine-host"
WORK="${PREFIX_WORK:-${ROOT}/build/prefix-work}"
OUT="${PREFIX_OUT:-${ROOT}/build/prefix-template}"
FONTS_REG="${ROOT}/build/fonts-runtime/fonts.reg"
TOOLS="${ROOT}/vendor/wine-build-tools"
MINGW="${ROOT}/vendor/llvm-mingw"
HERE="${ROOT}/scripts/prefix-template"
JOBS="-j4"
DO_BUILD=1
FULL_DLLS=0
BOX64EC=""
USERNAME_GENERIC="winios"
COMPUTERNAME_GENERIC="WINIOS"

while [[ $# -gt 0 ]]; do
  case "$1" in
    --no-build) DO_BUILD=0 ;;
    --full-dlls) FULL_DLLS=1 ;;
    --no-fonts) FONTS_REG="" ;;
    --box64ec) BOX64EC="$2"; shift ;;
    -j*) JOBS="$1" ;;
    -h|--help) sed -n 2,27p "$0"; exit 0 ;;
    *) echo "unknown option $1" >&2; exit 1 ;;
  esac
  shift
done

export PATH="/opt/homebrew/opt/bison/bin:${MINGW}/bin:/opt/homebrew/bin:${PATH}"
log() { printf '\n== %s\n' "$*"; }

# ---------------------------------------------------------------- 1. host Wine
if [[ ${DO_BUILD} -eq 1 ]]; then
  if [[ ! -d "${SRC}" ]]; then
    log "creating worktree ${SRC}"
    git -C "${ROOT}/vendor/wine" worktree add "${SRC}" c8cb728
  fi
  if ! git -C "${SRC}" rev-parse -q --verify winios/prefix-host >/dev/null; then
    log "creating branch winios/prefix-host"
    git -C "${SRC}" checkout -q -b winios/prefix-host c8cb728
    git -C "${SRC}" -c user.name=winios -c user.email=winios@localhost am -q \
      "${ROOT}"/patches/wine/prefix-host/*.patch \
      "${ROOT}"/patches/wine/ios-build/0008-*.patch \
      "${ROOT}"/patches/wine/ios-build/0009-*.patch \
      "${ROOT}"/patches/wine/ios-build/0010-*.patch
  fi
  [[ "$(git -C "${SRC}" rev-parse --abbrev-ref HEAD)" == winios/prefix-host ]] || { echo "error: ${SRC} is not on winios/prefix-host" >&2; exit 1; }
  mkdir -p "${BUILD}"
  if [[ ! -f "${BUILD}/Makefile" || "${SRC}/configure" -nt "${BUILD}/Makefile" ]]; then
    log "configuring ${BUILD}"
    # __WINIOS__ only switches on the TEB-in-TSD-slot code from ios-build 0008-0010: macOS
    # zeroes x18 on preemption and the custom-x18 ABI SIGTRAPs without Apple's restricted
    # cross-architecture-support entitlement.
    (cd "${BUILD}" && "${SRC}/configure" \
      --with-wine-tools="${TOOLS}" \
      --enable-archs=aarch64,arm64ec --with-mingw=llvm-mingw --disable-tests \
      --without-x --without-freetype --without-fontconfig --without-gnutls \
      --without-gstreamer --without-cups --without-sane --without-gphoto \
      --without-krb5 --without-netapi --without-opencl --without-pcap \
      --without-pcsclite --without-sdl --without-usb --without-v4l2 \
      --without-vulkan --without-wayland --without-capi --without-dbus \
      --without-inotify --without-pulse --without-alsa --without-oss \
      --without-udev --without-opengl --without-ffmpeg --without-coreaudio \
      CFLAGS="-O2 -g -D__WINIOS__" aarch64_CFLAGS="-g -O2 -D__WINIOS__" arm64ec_CFLAGS="-g -O2 -D__WINIOS__" \
      > configure.log 2>&1) || { tail -20 "${BUILD}/configure.log"; exit 1; }
  fi
  log "building host Wine (make ${JOBS}, log: ${BUILD}/build.log)"
  (cd "${BUILD}" && make ${JOBS} > build.log 2>&1) || { grep -E ' error:|Error [0-9]' "${BUILD}/build.log" | head -20; exit 1; }
fi
[[ -x "${BUILD}/wine" && -x "${BUILD}/server/wineserver" ]] || { echo "error: no host Wine in ${BUILD}" >&2; exit 1; }

# ---------------------------------------------------------------- 2. wineboot --init
log "wineboot --init into ${WORK}/prefix"
rm -rf "${WORK}" "${OUT}" "${OUT}.tar.zst" "${OUT}.manifest"
mkdir -p "${WORK}/home"
export WINEPREFIX="${WORK}/prefix"
# Generic identity, no link to the real home: shell32 links users/<name>/{Desktop,Documents,...}
# to $HOME/... when those exist; an empty HOME makes them plain directories.
export HOME="${WORK}/home" USER="${USERNAME_GENERIC}" LOGNAME="${USERNAME_GENERIC}"
# No wine-mono / wine-gecko download prompts (the template would grow by ~200 MB).
export WINEDLLOVERRIDES="mscoree,mshtml="
export WINEDEBUG="${WINEDEBUG:--all}"
unset DISPLAY WAYLAND_DISPLAY
WINE="${BUILD}/wine"
SERVER="${BUILD}/server/wineserver"
"${SERVER}" -k 2>/dev/null || true
"${WINE}" wineboot --init > "${WORK}/wineboot.log" 2>&1 || { tail -30 "${WORK}/wineboot.log"; exit 1; }

# ---------------------------------------------------------------- 2b. fonts
# The host Wine has no FreeType, so this only writes the registry values; nothing about the
# Mac's own fonts can leak into the template.
FONTS_NOTE="fonts.reg: not imported"
if [[ -n "${FONTS_REG}" && -f "${FONTS_REG}" ]]; then
  log "importing ${FONTS_REG#${ROOT}/}"
  "${WINE}" reg import "${FONTS_REG}" > "${WORK}/fonts-reg.log" 2>&1 || { cat "${WORK}/fonts-reg.log"; exit 1; }
  FONTS_NOTE="fonts.reg: imported, sha256 $(shasum -a 256 "${FONTS_REG}" | cut -d' ' -f1)"
elif [[ -n "${FONTS_REG}" ]]; then
  echo "note: no ${FONTS_REG#${ROOT}/} (scripts/stage-fonts.sh); the template gets no font replacements"
fi

# ---------------------------------------------------------------- 3. registry
log "registry tweaks"
"${WINE}" wineboot --shutdown >/dev/null 2>&1 || true
"${SERVER}" -k 2>/dev/null || true   # flushes system.reg / user.reg / userdef.reg
"${SERVER}" -w 2>/dev/null || true
sleep 1
# Everything that must not leak into the template: host name, real user, real home, repo path.
python3 -I "${HERE}/fix-registry.py" "${WINEPREFIX}" "${USERNAME_GENERIC}" "${COMPUTERNAME_GENERIC}" \
  "$(hostname -s)" "$(id -un)" "$(eval echo ~"$(id -un)")" "${ROOT}" "${WORK}" | tee "${WORK}/registry-changes.txt"

# ---------------------------------------------------------------- 4. files
log "files"
P="${WINEPREFIX}"
# dosdevices: only c:. ntdll creates c: and z: -> / only when dosdevices/ is missing
# (unix/server.c setup_config_dir), so shipping the directory keeps z: away for good.
find "${P}/dosdevices" -mindepth 1 -maxdepth 1 ! -name 'c:' -exec rm -f {} +
[[ "$(readlink "${P}/dosdevices/c:")" == "../drive_c" ]] || { rm -f "${P}/dosdevices/c:"; ln -s ../drive_c "${P}/dosdevices/c:"; }
# Never let a later wineboot (if processes ever become possible) re-run the wine.inf install
# over the bottle: wineboot's update_timestamp() skips the update when the file says "disable".
echo disable > "${P}/.update-timestamp"
rm -rf "${P}/.wineserver"
# Any symlink left inside drive_c would point outside the bottle.
if find "${P}/drive_c" -type l | grep -q .; then
  echo "warning: removing symlinks in drive_c:"; find "${P}/drive_c" -type l -print -delete
fi
# Temp / caches created during boot.
rm -rf "${P}/drive_c/users/${USERNAME_GENERIC}/AppData/Local/Temp/"* "${P}/drive_c/windows/temp/"* 2>/dev/null || true
if [[ -n "${BOX64EC}" ]]; then
  cp "${BOX64EC}" "${P}/drive_c/windows/system32/box64ec.dll"
fi
# .NET (docs/m4/dotnet.md): the registry keys and C:\windows\Microsoft.NET files of Wine Mono's
# support MSI; Mono itself stays in the app bundle (linked at launch by wi_wine.c). Needs vendor/wine-mono-*.
if ls -d "${ROOT}"/vendor/wine-mono-*.*.[0-9] >/dev/null 2>&1; then
  python3 -I "${HERE}/add-dotnet.py" apply "${P}" --wine-build "${BUILD}"
fi

MANIFEST="${WORK}/manifest.txt"
{
  echo "# WiniOS prefix template manifest ($(date -u +%Y-%m-%dT%H:%M:%SZ))"
  echo "# wine: $(git -C "${SRC}" describe --tags --always 2>/dev/null) branch winios/prefix-host @ $(git -C "${SRC}" rev-parse --short HEAD 2>/dev/null)"
  echo "# ${FONTS_NOTE}"
  echo "# size before placeholders: $(du -sk "${P}" | cut -f1) KiB"
} > "${MANIFEST}"
if [[ ${FULL_DLLS} -eq 0 ]]; then
  log "replacing builtin copies with placeholders"
  python3 -I "${HERE}/mkplaceholder.py" "${P}/drive_c" >> "${MANIFEST}"
else
  log "stripping DWARF from the full builtin copies"
  find "${P}/drive_c" -type f \( -iname '*.dll' -o -iname '*.exe' -o -iname '*.sys' -o -iname '*.drv' -o -iname '*.cpl' -o -iname '*.ocx' -o -iname '*.acm' -o -iname '*.ax' -o -iname '*.tlb' \) \
    -exec "${MINGW}/bin/aarch64-w64-mingw32-strip" --strip-debug {} + 2>/dev/null || true
fi
echo "# size after: $(du -sk "${P}" | cut -f1) KiB" >> "${MANIFEST}"

# ---------------------------------------------------------------- 5. package
log "packaging"
mv "${P}" "${OUT}"
cp "${MANIFEST}" "${OUT}.manifest"
# Deterministic order; keep the dosdevices/c: symlink.
(cd "$(dirname "${OUT}")" && find "$(basename "${OUT}")" -print | LC_ALL=C sort > "${WORK}/filelist" &&
  tar -c -n --uid 0 --gid 0 --uname root --gname wheel -f - -T "${WORK}/filelist" | zstd -q -19 -T4 -o "${OUT}.tar.zst")
du -sh "${OUT}" "${OUT}.tar.zst"
echo "ok: ${OUT}"
