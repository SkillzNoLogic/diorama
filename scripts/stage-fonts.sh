#!/usr/bin/env bash
# Stage the fonts WiniOS ships into build/fonts-runtime/. Docs: docs/m3/fonts.md
#
#   scripts/stage-fonts.sh [--into <runtime dir>] [--no-open-fonts] [--clean]
#
#   --into DIR        also copy the fonts into DIR/wine/share/wine/fonts/ (DIR is normally
#                     build/wine-runtime, right after scripts/stage-wine-runtime.sh, which
#                     wipes it). The app's "Bundle Wine runtime" step copies DIR/wine whole.
#                     Licence texts go to DIR/wine/share/licenses/, and the font check program
#                     (tests/fonts/build/fonttest-*.exe, if built) to DIR/tests/.
#   --no-open-fonts   only Wine's own fonts (no Liberation / DejaVu / Selawik)
#
# Output:
#   build/fonts-runtime/
#     wine/share/wine/fonts/   <data_dir>/fonts: win32u loads every file in it at start-up
#        marlett.ttf symbol.ttf tahoma.ttf tahomabd.ttf webdings.ttf wingding.ttf   (Wine)
#        *.fon                 System, Fixedsys, Courier, MS Sans Serif, Small Fonts (Wine,
#                              generated here from fonts/*.ttf with sfnt2fon)
#        Liberation*.ttf DejaVuSans*.ttf selawk*.ttf                                (open fonts)
#     fonts.reg                Windows font names -> these fonts (Replacements / substitutes);
#                              scripts/build-prefix-template.sh imports it into the template
#     licenses/                licence texts that must ship with the app
#     MANIFEST.txt             sizes, sha256, provenance
#
# Inputs:
#   Wine's fonts: $WINE_SRC/fonts (default vendor/wine; fonts/ is the same on every branch).
#     The .ttf files are checked in (regenerating them needs fontforge, which is not needed
#     here). The .fon files are made by Wine's host tool sfnt2fon, which needs FreeType: it is
#     compiled here against build/freetype-host (scripts/build-freetype-ios.sh --host), because
#     vendor/wine-build-tools was configured --without-freetype.
#   Open fonts: pinned release archives (sha256 checked), cached in build/downloads/ and
#     unpacked into vendor/fonts/<name>/.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
WINE_SRC="${WINE_SRC:-${ROOT}/vendor/wine}"
TOOLS="${ROOT}/vendor/wine-build-tools"
OUT="${ROOT}/build/fonts-runtime"
DL="${ROOT}/build/downloads"
VENDOR="${ROOT}/vendor/fonts"
FTHOST="${ROOT}/build/freetype-host"
TOOLDIR="${ROOT}/build/fonts-tools"
INTO=""
OPEN_FONTS=1

while [[ $# -gt 0 ]]; do
  case "$1" in
    --into) INTO="$2"; shift ;;
    --no-open-fonts) OPEN_FONTS=0 ;;
    --clean) rm -rf "${OUT}" "${TOOLDIR}" ;;
    -h|--help) sed -n 2,31p "$0"; exit 0 ;;
    *) echo "unknown option $1" >&2; exit 2 ;;
  esac
  shift
done
[[ -f "${WINE_SRC}/fonts/tahoma.ttf" ]] || { echo "error: no Wine source at ${WINE_SRC}" >&2; exit 1; }

# name | version | sha256 | url | archive file name
OPEN_SETS=(
  "liberation|2.1.5|7191c669bf38899f73a2094ed00f7b800553364f90e2637010a69c0e268f25d0|https://github.com/liberationfonts/liberation-fonts/files/7261482/liberation-fonts-ttf-2.1.5.tar.gz|liberation-fonts-ttf-2.1.5.tar.gz"
  "dejavu|2.37|7576310b219e04159d35ff61dd4a4ec4cdba4f35c00e002a136f00e96a908b0a|https://downloads.sourceforge.net/dejavu/dejavu-fonts-ttf-2.37.zip|dejavu-fonts-ttf-2.37.zip"
  "selawik|1.01|3f62c51e05e3b5a1e6241cf92a371f0be2ea1183aa87b30718bbd40832a8d423|https://github.com/microsoft/Selawik/releases/download/1.01/Selawik_Release.zip|Selawik_Release-1.01.zip"
  # The Selawik release zip has no licence file; this is LICENSE.txt at the 1.01 tag.
  "selawik-license|1.01|77b7c2506d4efb22e09c8ccf10159f4956eab3ef7c007fef95de136bcf45300c|https://raw.githubusercontent.com/microsoft/Selawik/1.01/LICENSE.txt|Selawik-1.01-LICENSE.txt"
)
# Files taken from each set (path inside vendor/fonts/<name>/).
LIBERATION_FILES=(LiberationSans-{Regular,Bold,Italic,BoldItalic}.ttf LiberationSerif-{Regular,Bold,Italic,BoldItalic}.ttf LiberationMono-{Regular,Bold,Italic,BoldItalic}.ttf)
DEJAVU_FILES=(DejaVuSans.ttf DejaVuSans-Bold.ttf DejaVuSansMono.ttf DejaVuSansMono-Bold.ttf)
SELAWIK_FILES=(selawk.ttf selawkb.ttf selawkl.ttf selawksb.ttf selawksl.ttf)

sha256() { shasum -a 256 "$1" | cut -d' ' -f1; }

# ---- 1. fetch the open fonts ------------------------------------------------------------
fetch_set() {
  local name ver sha url file
  IFS='|' read -r name ver sha url file <<< "$1"
  local archive="${DL}/${file}" dir="${VENDOR}/${name}"
  [[ "$(cat "${dir}/.winios-version" 2>/dev/null)" == "${ver} ${sha}" ]] && return 0
  if [[ ! -f "${archive}" || "$(sha256 "${archive}")" != "${sha}" ]]; then
    mkdir -p "${DL}"
    echo "fetching ${url}"
    curl -fL --retry 3 -sS -o "${archive}.part" "${url}"
    [[ "$(sha256 "${archive}.part")" == "${sha}" ]] || { echo "error: sha256 mismatch for ${url}" >&2; rm -f "${archive}.part"; exit 1; }
    mv "${archive}.part" "${archive}"
  fi
  rm -rf "${dir}"; mkdir -p "${dir}"
  case "${file}" in
    *.tar.gz) tar -xzf "${archive}" -C "${dir}" --strip-components 1 ;;
    *.zip)    unzip -q -o "${archive}" -d "${dir}" ;;
    *)        cp "${archive}" "${dir}/LICENSE.txt" ;;
  esac
  echo "${ver} ${sha}" > "${dir}/.winios-version"
}
if [[ ${OPEN_FONTS} -eq 1 ]]; then
  for s in "${OPEN_SETS[@]}"; do fetch_set "$s"; done
fi

# ---- 2. host sfnt2fon with FreeType ---------------------------------------------------------
SFNT2FON="${TOOLDIR}/sfnt2fon"
[[ -f "${FTHOST}/wine-flags.sh" ]] || "${ROOT}/scripts/build-freetype-ios.sh" --host
[[ -f "${TOOLS}/include/config.h" ]] || { echo "error: run scripts/build-wine-tools.sh first" >&2; exit 1; }
# shellcheck disable=SC1091
source "${FTHOST}/wine-flags.sh"
if [[ ! -x "${SFNT2FON}" || "${WINE_SRC}/tools/sfnt2fon/sfnt2fon.c" -nt "${SFNT2FON}" || "${FTHOST}/lib/libfreetype.a" -nt "${SFNT2FON}" ]]; then
  mkdir -p "${TOOLDIR}"
  # SONAME_LIBFREETYPE only switches the real implementation on (the tool links FreeType
  # directly, it never dlopen()s); config.h comes from the host tools build.
  # shellcheck disable=SC2086
  xcrun --sdk macosx clang -std=gnu23 -O2 -w -D__WINESRC__ -DWINE_UNIX_LIB \
    -DSONAME_LIBFREETYPE='"static"' -DHAVE_FT2BUILD_H=1 \
    -I"${TOOLS}/include" -I"${WINE_SRC}/include" -I"${WINE_SRC}/tools/sfnt2fon" ${FREETYPE_CFLAGS} \
    -o "${SFNT2FON}" "${WINE_SRC}/tools/sfnt2fon/sfnt2fon.c" ${FREETYPE_LIBS}
fi

# ---- 3. Wine's fonts ----------------------------------------------------------------------------
rm -rf "${OUT}"
FONTS="${OUT}/wine/share/wine/fonts"
mkdir -p "${FONTS}" "${OUT}/licenses"
MAN="${OUT}/MANIFEST.txt"
{
  echo "# WiniOS fonts, staged by scripts/stage-fonts.sh"
  echo "# wine fonts: ${WINE_SRC#${ROOT}/}/fonts @ $(git -C "${WINE_SRC}" rev-parse --short HEAD 2>/dev/null || echo '?') ($(git -C "${WINE_SRC}" log -1 --format=%h -- fonts 2>/dev/null || echo '?') last touched fonts/)"
  echo "# sfnt2fon: $(cat "${FTHOST}/VERSION")"
} > "${MAN}"

# The same rules tools/makedep.c writes into fonts/Makefile: a .sfd with
# "#pragma makedep install" installs its .ttf; every "#pragma makedep font <name> <args>"
# line makes one bitmap .fon from the .ttf with sfnt2fon. The pragmas sit in the UComments
# field, UTF-7 encoded, with "+AAoA" as the line separator.
nfon=0; nttf=0
for sfd in "${WINE_SRC}"/fonts/*.sfd; do
  base="$(basename "${sfd}" .sfd)"
  ttf="${WINE_SRC}/fonts/${base}.ttf"
  [[ -f "${ttf}" ]] || { echo "error: ${ttf} missing (it needs fontforge to regenerate)" >&2; exit 1; }
  pragmas="$(grep '^UComments:' "${sfd}" | sed -e 's/^UComments: *"//' -e 's/"$//' -e 's/+AAoA/\
/g' | sed -n 's/^ *# *pragma  *makedep  *//p')"
  while IFS= read -r line; do
    case "${line}" in
      install*) cp "${ttf}" "${FONTS}/${base}.ttf"; nttf=$((nttf + 1)) ;;
      font\ *)
        # shellcheck disable=SC2086
        set -- ${line#font }
        fon="$1"; shift
        "${SFNT2FON}" -q -o "${FONTS}/${fon}" "${ttf}" "$@"
        nfon=$((nfon + 1)) ;;
    esac
  done <<< "${pragmas}"
done
[[ ${nttf} -ge 6 && ${nfon} -ge 40 ]] || { echo "error: only ${nttf} .ttf / ${nfon} .fon from Wine's fonts (pragma parsing broke?)" >&2; exit 1; }
cp "${WINE_SRC}/COPYING.LIB" "${OUT}/licenses/Wine-fonts-LGPL-2.1.txt"
# FreeType itself is linked into win32u.so / dwrite.so; it is used under the FreeType
# License, which asks for an acknowledgement in the product documentation.
FTL="$(ls "${ROOT}"/vendor/freetype/freetype-*/docs/FTL.TXT 2>/dev/null | head -1)"
[[ -n "${FTL}" ]] && cp "${FTL}" "${OUT}/licenses/FreeType-FTL.txt"

# ---- 4. open fonts ---------------------------------------------------------------------------------
if [[ ${OPEN_FONTS} -eq 1 ]]; then
  for f in "${LIBERATION_FILES[@]}"; do cp "${VENDOR}/liberation/${f}" "${FONTS}/"; done
  for f in "${DEJAVU_FILES[@]}";     do cp "${VENDOR}/dejavu/dejavu-fonts-ttf-2.37/ttf/${f}" "${FONTS}/"; done
  for f in "${SELAWIK_FILES[@]}";    do cp "${VENDOR}/selawik/${f}" "${FONTS}/"; done
  cp "${VENDOR}/liberation/LICENSE" "${OUT}/licenses/Liberation-OFL-1.1.txt"
  cp "${VENDOR}/liberation/AUTHORS" "${OUT}/licenses/Liberation-AUTHORS.txt"
  cp "${VENDOR}/dejavu/dejavu-fonts-ttf-2.37/LICENSE" "${OUT}/licenses/DejaVu-LICENSE.txt"
  cp "${VENDOR}/selawik-license/LICENSE.txt" "${OUT}/licenses/Selawik-OFL-1.1.txt"
  for s in "${OPEN_SETS[@]}"; do IFS='|' read -r n v h u _ <<< "$s"; echo "# ${n} ${v} sha256 ${h} ${u}" >> "${MAN}"; done
fi
chmod 644 "${FONTS}"/* "${OUT}/licenses"/*

# ---- 5. fonts.reg -----------------------------------------------------------------------------------
# Written as UTF-16LE with BOM (what regedit exports), so REG_MULTI_SZ lists are unambiguous.
python3 -I - "${OUT}/fonts.reg" "${OPEN_FONTS}" <<'PY'
import sys
out, open_fonts = sys.argv[1], sys.argv[2] == "1"

# HKCU\Software\Wine\Fonts\Replacements: "Windows family" -> first installed family of the
# list. win32u (load_gdi_font_replacements) then enumerates the Windows name as a family of
# its own, backed by the replacement's faces, and skips the entry when a real font of that
# name is installed (e.g. the real Arial among the iOS system fonts, or one the user copied
# into C:\windows\Fonts). Names that only exist when the iOS system fonts are readable come
# first where they are the better match; a list with no installed member is ignored.
SANS, SERIF, MONO = "Liberation Sans", "Liberation Serif", "Liberation Mono"
DJ, DJM = "DejaVu Sans", "DejaVu Sans Mono"
repl = [
    # metric-compatible
    ("Arial",                [SANS]),
    ("Times New Roman",      [SERIF]),
    ("Courier New",          [MONO]),
    ("Segoe UI",             ["Selawik", "Tahoma"]),
    ("Segoe UI Light",       ["Selawik Light", "Selawik", "Tahoma"]),
    ("Segoe UI Semilight",   ["Selawik Semilight", "Selawik", "Tahoma"]),
    ("Segoe UI Semibold",    ["Selawik Semibold", "Selawik", "Tahoma"]),
    # close in style and width, not metric-compatible
    ("Microsoft Sans Serif", [SANS, "Tahoma"]),
    ("Helvetica",            [SANS]),
    ("Verdana",              [DJ]),
    ("Lucida Sans Unicode",  [DJ]),
    ("Arial Unicode MS",     [DJ]),
    ("Calibri",              [SANS]),
    ("Trebuchet MS",         [DJ]),
    ("Georgia",              [SERIF]),
    ("Cambria",              [SERIF]),
    ("MS Serif",             [SERIF]),
    ("Consolas",             ["Menlo", DJM]),
    ("Lucida Console",       ["Menlo", DJM]),
    # Fallback glyphs: win32u gives every font the links of "Microsoft Sans Serif" and
    # "Tahoma" as children, and its built-in link lists end with "Segoe UI Symbol". Backing
    # that name with DejaVu Sans makes DejaVu the last-resort font for every text font
    # (Arabic, Armenian, Georgian, symbols, arrows, box drawing ...). The SystemLink registry
    # key isn't used for this: win32u rewrites it whenever the code page changes.
    ("Segoe UI Symbol",      [DJ]),
    # CJK: nothing is bundled; these only resolve when the iOS system fonts are readable.
    ("SimSun",               ["PingFang SC", "Heiti SC"]),
    ("NSimSun",              ["PingFang SC", "Heiti SC"]),
    ("SimHei",               ["PingFang SC", "Heiti SC"]),
    ("Microsoft YaHei",      ["PingFang SC", "Heiti SC"]),
    ("Microsoft YaHei UI",   ["PingFang SC", "Heiti SC"]),
    ("PMingLiU",             ["PingFang TC", "Heiti TC"]),
    ("MingLiU",              ["PingFang TC", "Heiti TC"]),
    ("Microsoft JhengHei",   ["PingFang TC", "Heiti TC"]),
    ("Microsoft JhengHei UI",["PingFang TC", "Heiti TC"]),
    ("MS Gothic",            ["Hiragino Sans", "Hiragino Kaku Gothic ProN"]),
    ("MS PGothic",           ["Hiragino Sans", "Hiragino Kaku Gothic ProN"]),
    ("MS UI Gothic",         ["Hiragino Sans", "Hiragino Kaku Gothic ProN"]),
    ("Meiryo",               ["Hiragino Sans", "Hiragino Kaku Gothic ProN"]),
    ("Meiryo UI",            ["Hiragino Sans", "Hiragino Kaku Gothic ProN"]),
    ("Yu Gothic",            ["Hiragino Sans", "Hiragino Kaku Gothic ProN"]),
    ("Yu Gothic UI",         ["Hiragino Sans", "Hiragino Kaku Gothic ProN"]),
    ("MS Mincho",            ["Hiragino Mincho ProN"]),
    ("MS PMincho",           ["Hiragino Mincho ProN"]),
    ("Gulim",                ["Apple SD Gothic Neo"]),
    ("Dotum",                ["Apple SD Gothic Neo"]),
    ("Batang",               ["Apple SD Gothic Neo"]),
    ("Malgun Gothic",        ["Apple SD Gothic Neo"]),
]
if not open_fonts:
    keep = ("Tahoma", "PingFang", "Heiti", "Hiragino", "Apple SD", "Menlo")
    repl = [(n, [v for v in vs if v.startswith(keep)]) for n, vs in repl]
    repl = [(n, vs) for n, vs in repl if vs]

# HKLM\...\FontSubstitutes: a plain name mapping applied when a font is selected; the name
# is not enumerated. wineboot/win32u already write "MS Shell Dlg", "MS Shell Dlg 2" ->
# Tahoma, "Helv" -> MS Sans Serif, "Tms Rmn"/"Times" -> Times New Roman, "Helvetica" -> Arial.
subst = [
    ("Segoe UI Variable", "Segoe UI"),
    ("Segoe UI Variable Text", "Segoe UI"),
    ("Segoe UI Variable Display", "Segoe UI"),
    ("Segoe UI Variable Small", "Segoe UI"),
]

def multi_sz(values):
    data = "".join(v + "\0" for v in values) + "\0"
    b = data.encode("utf-16-le")
    return "hex(7):" + ",".join("%02x" % x for x in b)

lines = ["Windows Registry Editor Version 5.00", ""]
lines.append(r"[HKEY_CURRENT_USER\Software\Wine\Fonts\Replacements]")
for name, values in repl:
    lines.append('"%s"=%s' % (name, multi_sz(values)))
lines.append("")
lines.append(r"[HKEY_LOCAL_MACHINE\Software\Microsoft\Windows NT\CurrentVersion\FontSubstitutes]")
for name, value in subst:
    lines.append('"%s"="%s"' % (name, value))
lines.append("")
with open(out, "wb") as f:
    f.write(b"\xff\xfe" + "\r\n".join(lines).encode("utf-16-le"))

# Readable copy for reviews and the docs (not imported).
with open(out + ".txt", "w") as f:
    f.write("# HKCU\\Software\\Wine\\Fonts\\Replacements (REG_MULTI_SZ, first installed family wins)\n")
    for name, values in repl:
        f.write("%-24s -> %s\n" % (name, " | ".join(values)))
    f.write("\n# HKLM\\Software\\Microsoft\\Windows NT\\CurrentVersion\\FontSubstitutes\n")
    for name, value in subst:
        f.write("%-24s -> %s\n" % (name, value))
PY

# ---- 6. manifest, optional copy into the runtime -----------------------------------------------------
{
  echo "# wine: ${nttf} ttf + ${nfon} fon; open fonts: $([[ ${OPEN_FONTS} -eq 1 ]] && echo yes || echo no)"
  (cd "${OUT}" && find wine licenses fonts.reg -type f | LC_ALL=C sort | while read -r f; do
     printf "%8d  %s  %s\n" "$(stat -f %z "$f")" "$(shasum -a 256 "$f" | cut -c1-16)" "$f"; done)
  printf "total fonts: %s files, %s bytes\n" "$(find "${FONTS}" -type f | wc -l | tr -d ' ')" \
    "$(find "${FONTS}" -type f -exec stat -f %z {} + | awk '{s+=$1} END {print s}')"
} >> "${MAN}"
tail -1 "${MAN}"

if [[ -n "${INTO}" ]]; then
  [[ -d "${INTO}/wine/share/wine" ]] || { echo "error: ${INTO} is not a staged Wine runtime (no wine/share/wine)" >&2; exit 1; }
  rm -rf "${INTO}/wine/share/wine/fonts"
  cp -R "${FONTS}" "${INTO}/wine/share/wine/fonts"
  mkdir -p "${INTO}/wine/share/licenses"
  cp "${OUT}/licenses"/* "${INTO}/wine/share/licenses/"
  echo "copied into ${INTO}/wine/share/wine/fonts (+ wine/share/licenses)"
  # The font check program, next to the hello test programs (bundled as wine/tests/).
  if ls "${ROOT}"/tests/fonts/build/fonttest-*.exe >/dev/null 2>&1 && [[ -d "${INTO}/tests" ]]; then
    cp "${ROOT}"/tests/fonts/build/fonttest-*.exe "${INTO}/tests/"
    echo "copied tests/fonts/build/fonttest-*.exe into ${INTO}/tests"
  fi
fi
echo "ok: ${OUT}"
