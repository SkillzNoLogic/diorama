#!/usr/bin/env bash
# Builds libidevice_ffi.a (MIT, https://github.com/jkcoxson/idevice) for the JIT helper
# extension (App/JITHelper), from a pinned public commit. No prebuilt library is used.
#
#   scripts/bootstrap-idevice.sh [--fetch-only | --force]
#
#   --fetch-only  download the toolchain, the source and every crate, print the packages that
#                 run code while building (build.rs, proc macros), and stop. Nothing of the
#                 downloads is executed. Use it to review an update of the pin.
#   --force       build again even if the result is there.
#
# Everything stays in this repository's build/: the Rust toolchain (build/idevice/rustup) and
# the crates (build/idevice/cargo) too, so ~/.cargo and ~/.rustup are not changed. Needs
# `rustup` in PATH or ~/.cargo/bin, Xcode, python3. About 1.5 GB while building.
#
# What pins what:
#   IDEVICE_COMMIT   the git commit (git checks the content against it)
#   LOCK_SHA256      its Cargo.lock, which has the SHA-256 of every crate (--locked)
#   RUST_VERSION     the compiler; rustup checks its downloads against the release manifest
#
# Result:
#   build/idevice/out/libidevice_ffi.a, idevice.h, module.modulemap
#   build/idevice/out/BUILD-INFO.txt          commit, compiler, features, checksums
#   build/idevice/out/idevice-crates.txt      name, version, licence of every crate inside
#   build/idevice/out/idevice-licenses.txt    idevice's licence and those of all crates
set -euo pipefail

IDEVICE_URL="https://github.com/jkcoxson/idevice"
IDEVICE_COMMIT="49e95846aede47a819177fcd51fcfbf92f1087a1"      # 2026-12-02, version 0.1.68
LOCK_SHA256="ad4905f60ba63e3cff1f69c5fe9603be23f1177fd935b9a568d2b1a4053c21f2"
RUST_VERSION="1.100.0"
TARGET="aarch64-apple-ios"
# Only what the helper calls: the loopback tunnel with a pairing record, the debugger, and
# the Developer Disk Image (a "cryptex" since iOS 26.4). ring instead of aws-lc: no cmake.
FEATURES="ring,tcp,tunnel_tcp_stack,debug_proxy,cryptexd"
export IPHONEOS_DEPLOYMENT_TARGET="27.0"

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BASE="$ROOT/build/idevice"; SRC="$BASE/src"; OUT="$BASE/out"
FETCH_ONLY=0; FORCE=0
for a in "$@"; do
  case "$a" in
    --fetch-only) FETCH_ONLY=1 ;;
    --force) FORCE=1 ;;
    -h|--help) sed -n 2,30p "$0"; exit 0 ;;
    *) echo "usage: $0 [--fetch-only | --force]" >&2; exit 2 ;;
  esac
done

STAMP="$IDEVICE_COMMIT $RUST_VERSION $FEATURES $IPHONEOS_DEPLOYMENT_TARGET"
if [[ $FORCE = 0 && $FETCH_ONLY = 0 && -f "$OUT/libidevice_ffi.a" && "$(cat "$OUT/.stamp" 2>/dev/null)" == "$STAMP" ]]; then
  echo "idevice ${IDEVICE_COMMIT:0:12} already built in build/idevice/out"; exit 0
fi

RUSTUP="$(command -v rustup || echo "$HOME/.cargo/bin/rustup")"
[[ -x "$RUSTUP" ]] || { echo "error: rustup not found (https://rustup.rs)" >&2; exit 1; }
export RUSTUP_HOME="$BASE/rustup" CARGO_HOME="$BASE/cargo" CARGO_TARGET_DIR="$BASE/target"
export RUSTUP_TOOLCHAIN="$RUST_VERSION"
mkdir -p "$BASE"
"$RUSTUP" toolchain install "$RUST_VERSION" --profile minimal --target "$TARGET" --no-self-update >&2
cargo() { "$RUSTUP" run "$RUST_VERSION" cargo "$@"; }

if [[ "$(git -C "$SRC" rev-parse HEAD 2>/dev/null)" != "$IDEVICE_COMMIT" ]]; then
  rm -rf "$SRC"; git init -q "$SRC"
  git -C "$SRC" fetch -q --depth 1 "$IDEVICE_URL" "$IDEVICE_COMMIT"
  git -C "$SRC" checkout -q FETCH_HEAD
fi
[[ "$(git -C "$SRC" rev-parse HEAD)" == "$IDEVICE_COMMIT" ]] || { echo "error: wrong idevice commit" >&2; exit 1; }
git -C "$SRC" checkout -q -- .
have="$(shasum -a 256 "$SRC/Cargo.lock" | cut -d' ' -f1)"
[[ "$have" == "$LOCK_SHA256" ]] || { echo "error: Cargo.lock has SHA-256 $have, expected $LOCK_SHA256" >&2; exit 1; }

cd "$SRC"
cargo fetch --locked >&2
META="$BASE/metadata.json"
cargo metadata --locked --offline --format-version 1 --filter-platform "$TARGET" \
  --manifest-path ffi/Cargo.toml --no-default-features --features "$FEATURES" > "$META"
mkdir -p "$OUT"
cargo tree --locked --offline -p idevice-ffi --no-default-features --features "$FEATURES" --target "$TARGET" \
  -e normal --prefix none --format '{p}' | sed 's/ (.*//' | sort -u > "$BASE/linked.txt"
cargo tree --locked --offline -p idevice-ffi --no-default-features --features "$FEATURES" --target "$TARGET" \
  -e normal,build --prefix none --format '{p}' | sed 's/ (.*//' | sort -u > "$BASE/used.txt"
python3 -I "$ROOT/scripts/idevice-notices.py" "$META" "$BASE/linked.txt" "$BASE/used.txt" "$SRC" "$OUT"
if [[ $FETCH_ONLY = 1 ]]; then exit 0; fi

# Without SDKROOT: rustc and cc find the iOS SDK by themselves, and the build scripts (Mac
# programs) must not be linked against it.
env -u SDKROOT "$RUSTUP" run "$RUST_VERSION" cargo rustc --release --locked --offline -p idevice-ffi --lib \
  --crate-type staticlib --target "$TARGET" --no-default-features --features "$FEATURES" >&2
cp "$CARGO_TARGET_DIR/$TARGET/release/libidevice_ffi.a" "$OUT/"
cp ffi/idevice.h "$OUT/"
git checkout -q -- .
printf 'module idevice {\n    header "idevice.h"\n    link "idevice_ffi"\n    export *\n}\n' > "$OUT/module.modulemap"
{
  echo "idevice $IDEVICE_URL commit $IDEVICE_COMMIT"
  echo "features $FEATURES, target $TARGET, iOS $IPHONEOS_DEPLOYMENT_TARGET"
  "$RUSTUP" run "$RUST_VERSION" rustc --version
  xcodebuild -version | tr '\n' ' '; echo
  (cd "$OUT" && shasum -a 256 libidevice_ffi.a idevice.h idevice-licenses.txt)
} > "$OUT/BUILD-INFO.txt"
echo "$STAMP" > "$OUT/.stamp"
cat "$OUT/BUILD-INFO.txt"
cmp -s "$OUT/idevice-licenses.txt" "$ROOT/App/Resources/Licenses/idevice-licenses.txt" \
  || echo "note: the licences changed; copy build/idevice/out/idevice-licenses.txt to App/Resources/Licenses/" >&2
