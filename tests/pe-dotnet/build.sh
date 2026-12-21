#!/bin/bash
# Builds the .NET Framework 4 test programs into tests/pe-dotnet/build/ (docs/m4/dotnet.md).
#
#   dnhello-x64.exe      console, PE32+ x86-64, IL only
#   dnhello-anycpu.exe   console, PE32 "AnyCPU": Wine runs it as an x86-64 process
#   dnhello-arm64.exe    console, PE32+ ARM64, IL only: a native ARM64 process (needs Mono's ARM64
#                        runtime, scripts/bootstrap-wine-mono.sh --arm64; experiments only)
#   dnforms-x64.exe, dnforms-anycpu.exe, dnforms-arm64.exe   Windows Forms window
#   dnxna-x64.exe        FNA (XNA replacement) load check
#   dnhello-x86.exe      PE32 marked "32-bit required": WiniOS refuses it (no 32-bit yet)
#   dnhello-anycpu32.exe PE32 "AnyCPU, prefer 32-bit" (flags 0x20003): a 32-bit process in Wine too
#
# Compiler: the C# compiler (Roslyn) of the `dotnet` SDK that is on the PATH, run as
# `dotnet <sdk>/Roslyn/bincore/csc.dll`. Nothing is installed or downloaded: the reference
# assemblies are Wine Mono's own (vendor/wine-mono-<version>/lib/mono/4.8-api, and the GAC for
# FNA), so the results are real .NET Framework 4.x programs (they reference mscorlib 4.0.0.0).
# -deterministic: the same sources, compiler and references give the same bytes.
set -euo pipefail
cd "$(dirname "$0")"
ROOT="$(cd ../.. && pwd)"
MONO="${WINE_MONO:-$(ls -d "$ROOT"/vendor/wine-mono-*.*.[0-9] 2>/dev/null | sort | tail -1)}"
[ -n "$MONO" ] && [ -d "$MONO/lib/mono/4.8-api" ] || { echo "no Wine Mono in vendor/ (scripts/bootstrap-wine-mono.sh)" >&2; exit 1; }
API="$MONO/lib/mono/4.8-api"
command -v dotnet >/dev/null || { echo "no dotnet SDK on the PATH (its C# compiler is used)" >&2; exit 1; }
SDK="$(dotnet --list-sdks | tail -1 | sed 's/^\([^ ]*\) \[\(.*\)\]$/\2\/\1/')"
CSC="$SDK/Roslyn/bincore/csc.dll"
[ -f "$CSC" ] || { echo "no C# compiler at $CSC" >&2; exit 1; }
export DOTNET_CLI_TELEMETRY_OPTOUT=1 DOTNET_NOLOGO=1
mkdir -p build

csc() { # output target platform source references...
  local out="$1" target="$2" platform="$3" src="$4"; shift 4
  local refs=(-r:"$API/mscorlib.dll" -r:"$API/System.dll" -r:"$API/System.Core.dll")
  local r; for r in "$@"; do refs+=(-r:"$r"); done
  dotnet "$CSC" -nologo -noconfig -nostdlib -deterministic -optimize+ -debug- -langversion:7.3 \
    -nowarn:1701,1702 -target:"$target" -platform:"$platform" -out:"build/$out" "${refs[@]}" "$src"
}

for p in x64 anycpu arm64; do
  csc "dnhello-$p.exe" exe "$p" dnhello.cs
  csc "dnforms-$p.exe" winexe "$p" dnforms.cs "$API/System.Windows.Forms.dll" "$API/System.Drawing.dll"
done
# For the app's PE header rules only (tests/app-flow): x86-only and "prefer 32-bit" programs.
csc dnhello-x86.exe exe x86 dnhello.cs
csc dnhello-anycpu32.exe exe anycpu32bitpreferred dnhello.cs
FNA="$(ls "$MONO"/lib/mono/gac/Microsoft.Xna.Framework/*/Microsoft.Xna.Framework.dll | head -1)"
FNAGAME="$(ls "$MONO"/lib/mono/gac/Microsoft.Xna.Framework.Game/*/Microsoft.Xna.Framework.Game.dll | head -1)"
FNAGFX="$(ls "$MONO"/lib/mono/gac/Microsoft.Xna.Framework.Graphics/*/Microsoft.Xna.Framework.Graphics.dll | head -1)"
# The XNA assemblies only forward their types to WineMono.FNA; the compiler needs that one too.
FNAREAL="$(ls "$MONO"/lib/mono/gac/WineMono.FNA/*/WineMono.FNA.dll | head -1)"
csc dnxna-x64.exe exe x64 dnxna.cs "$FNA" "$FNAGAME" "$FNAGFX" "$FNAREAL"

echo "compiler: $(dotnet "$CSC" -version), references: ${API#$ROOT/}"
for f in build/*.exe; do printf "%8d  %s  %s\n" "$(stat -f %z "$f")" "$(shasum -a 256 "$f" | cut -c1-16)" "$f"; done
