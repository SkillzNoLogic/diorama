# M5: A TLS provider for schannel (WinHTTP, WinINet, SSPI) (2026-12-22, Mac only)

Follow-up of `docs/m5/root-certificates.md`. Nothing here was run on the phone.

## Problem

Wine's schannel (`dlls/secur32`, Unix side `schannel_gnutls.c`) is GnuTLS or nothing. Both the
iOS Wine and the Mac host Wine are configured `--without-gnutls`, so every HTTPS request through
WinHTTP, WinINet or a program's own SSPI code fails with `0x80090305` `SEC_E_SECPKG_NOT_FOUND`
(WinINet: error 12157). Measured again tonight (`tests/pe-https`, run `control` below). Launchers,
updaters and many games use WinHTTP/WinINet. crypt32's PFX import (`PFXImportCertStore`) also uses
GnuTLS and was off for the same reason. (bcrypt does not: Wine 12 uses SymCrypt on the PE side.)

## Decision: GnuTLS as an embedded framework (option A)

| | **A: GnuTLS (chosen)** | B: revive `schannel_macosx.c` (SecureTransport) |
|---|---|---|
| Wine code | none needed: upstream's own backend; Wine only `dlopen()`s the library | gone from Wine (not even in our clone's history: `git log --all -- dlls/secur32/schannel_macosx.c` is empty); a rewrite against today's unixlib interface (~20 entry points: handshake, encrypt/decrypt, ALPN, DTLS, session keys, channel bindings, client certs) |
| TLS 1.3 | yes (tested) | no: SecureTransport stops at TLS 1.2 |
| Apple API | none (libSystem only) | `SecureTransport.h` is still in the iPhoneOS 27.1 SDK, every function `API_DEPRECATED("No longer supported. Use Network.framework.", ios(5.0, 13.0))`; can disappear any release |
| Cost | ~1 h tonight to build; 2.7 MB in the app | days, and a backend nobody else maintains |
| Licence | LGPL (see below), same family as Wine itself | Apple system library, none |

Network.framework works on sockets, not on schannel's buffer-in/buffer-out API, so it was never an
option for schannel.

## What was built

### `scripts/build-gnutls-ios.sh [--host] [--clean] [-jN]`

Same pattern as `scripts/build-freetype-ios.sh`. Pinned tarballs (SHA-256 checked) in
`vendor/tls-dl/<name>-<version>/`, unpacked into `build/tls-src/`, nothing patched:

| Library | Version | SHA-256 | Licence | How |
|---|---|---|---|---|
| GMP | 6.3.0 | `a3c2b80201b89e68616f4ad30bc66aee4927c3ce50e33929ca819d5c43538898` | LGPL-3+ / GPL-2+ | static, PIC, C only (`--disable-assembly`) |
| Nettle | 3.10.2 | `fe9ff51cb1f2abb5e65a6b8c10a92da0ab5ab6eaf26e7fc2b675c45f1fb519b5` | LGPL-3+ / GPL-2+ | static, PIC, `--enable-arm64-crypto` (AES, GHASH, SHA in ARMv8 crypto-extension assembly; checked: no use of x18) |
| libtasn1 | 4.21.0 | `1d8a444a223cc5464240777346e125de51d8e6abf0b8bac742ac84609167dc87` | LGPL-2.1+ | static, PIC, library only (GnuTLS 3.8 has no internal copy any more) |
| GnuTLS | 3.8.14 | `7e2d258071f5db9620aa7ff34259331d004f7beafa3eb18560cfaf60acfbf02a` | LGPL-2.1+ | **one dylib** with the three above inside |

URLs: `ftp.gnu.org/gnu/{gmp,nettle,libtasn1}/`, `www.gnupg.org/ftp/gcrypt/gnutls/v3.8/`, fetched over
HTTPS on 2026-12-22. No `gpg` on this Mac, so the signatures were **not** checked;
all four are trust-on-first-download over HTTPS from the GNU/GnuPG servers (worth checking the `.sig` files once).

GnuTLS configuration: no p11-kit, libidn2, TPM, zlib/brotli/zstd, tools, docs, tests, C++, NLS;
internal libunistring; no GnuTLS hardware acceleration (its aarch64 code is ELF-only, the AES/GCM
speed comes from Nettle's assembly instead); no default trust store (certificates are verified by
crypt32 with the root bundle of 0031, not by GnuTLS). The dylib imports only libSystem (plus
Security/CoreFoundation link entries with no symbols used); every function Wine `dlsym()`s
(41 in secur32, 32 in crypt32, 8 optional) is exported (checked with `nm`).

Output:

| | iOS (default) | `--host` |
|---|---|---|
| Library | `build/tls-gnutls-ios/GnuTLS.framework/GnuTLS` (2.7 MB, local symbols stripped; `platform IOS minos 27.0`), install name `@rpath/GnuTLS.framework/GnuTLS`, `Info.plist` | `build/tls-gnutls-host/lib/libgnutls.30.dylib`, install name = its absolute path |
| Headers | `<out>/include/gnutls/` | same |
| For Wine | `<out>/wine-flags.sh`: `GNUTLS_CFLAGS`, `GNUTLS_LIBS`, `GNUTLS_SONAME` | same |
| Licences | `build/tls-gnutls-ios/licenses/` (COPYING texts of all four) | |

Build time on this Mac (loaded by other agents): ~6 min per target.

### Wine side

* **Loading:** schannel and crypt32 `dlopen(SONAME_LIBGNUTLS)`. On iOS the name is the framework's
  install name, exactly like MoltenVK (`0014`): `@rpath/GnuTLS.framework/GnuTLS`, resolved through
  the app's `Frameworks/` rpath. Wine's configure probe only recognises `lib*.dylib` names, so the
  build script hands it the name through configure's cache variable
  `ac_cv_lib_soname_gnutls=@rpath/GnuTLS.framework/GnuTLS`; no configure patch is needed.
  Checked: `configure` of the worktree with that (`build/tls-wine-ios-full`, configure only) says
  `checking for -lgnutls... (cached) @rpath/GnuTLS.framework/GnuTLS`, `gnutls_cipher_init... yes`,
  and `config.h` has `#define SONAME_LIBGNUTLS "@rpath/GnuTLS.framework/GnuTLS"`.
* **`scripts/build-wine-ios.sh`:** opt-in `WINE_GNUTLS=1` → `--with-gnutls GNUTLS_CFLAGS=...
  GNUTLS_LIBS=... ac_cv_lib_soname_gnutls=...` (else `--without-gnutls` as before; the reconfigure
  trigger includes the GnuTLS state). Default builds are unchanged.
* **`project.yml`:** new post-build phase "Embed GnuTLS" (copy of "Embed MoltenVK"): copies
  `build/tls-gnutls-ios/GnuTLS.framework` into `WiniOS.app/Frameworks/` and signs it; a note and
  no-op when it was not built. Not yet run through `xcodegen`/Xcode.
* **Patch `patches/wine/apps/0041-WINIOS-secur32-Offer-TLS-1.3-when-a-program-asks-for.patch`**
  (branch `winios/tls` in worktree `build/tls-wine-src` = `winios/apps` + 0027, 0028, 0031, 0032,
  0041): schannel's protocol table had no TLS 1.3 entry, so a program asking for
  `SP_PROT_TLS1_3_CLIENT` got `SEC_E_ALGORITHM_MISMATCH` although the GnuTLS backend knows it. On
  `__WINIOS__` TLS 1.3 is now enabled but off by default (as on Windows 10: default credentials
  negotiate up to TLS 1.2); the connection info reports TLS 1.3 instead of 0. Default HTTPS
  (WinHTTP/WinINet) did not need it.

## Verification on the Mac

Host Wine `build/tls-wine-host` = APFS clone of `build/rc-wine-host` (the root-certificate host
build: ARM64EC ntdll, `-D__WINIOS__`, crypt32 with 0031/0032) with `secur32.so` and `crypt32.so`
recompiled with GnuTLS on and `secur32.dll` (aarch64 + arm64ec, ARM64X) recompiled with 0041, by
`build/tls-test/rebuild-gnutls-unixlibs.sh` and `build/tls-test/rebuild-secur32-pe.sh` (they take
the build dir's own compile/link commands from `make -n`, add `GNUTLS_CFLAGS` and
`-DSONAME_LIBGNUTLS`, and touch nothing else). Mac roots hidden with the `noroots.dylib` probe;
roots only from the bundle mechanism (`WINIOS_CA_BUNDLE` = Mozilla bundle + a test CA).

Test `tests/pe-https/` (`https.c`, `https-wininet.c`, `build.sh`, `host-run.sh`): WinHTTP GET
`https://example.com/`, WinINet GET `https://example.com/`, and a raw SSPI schannel client
(socket, `AcquireCredentialsHandle(UNISP_NAME)`, `InitializeSecurityContext` loop, server
certificate through `CertGetCertificateChain` + `CertVerifyCertificateChainPolicy(SSL, host)`,
`EncryptMessage` "GET / HTTP/1.0", `DecryptMessage` until a reply starting `HTTP/1.`) against a
local `openssl s_server -www` (OpenSSL 4.1.1, test CA EC P-256, server RSA-2048, SAN localhost)
or any `--sspi HOST PORT`.

| Run (`build/tls-test/<tag>.log`) | Wine | exe | Result |
|---|---|---|---|
| `control` | `build/rc-wine-host` (no GnuTLS) | aarch64 | **FAIL as expected**: WinHTTP `0x80090305`, WinINet 12157, `AcquireCredentialsHandle` `0x80090305` |
| `gnutls1` | tls-wine-host | aarch64 | WinHTTP **200** (577 bytes, 135 ms), WinINet **200** (59 ms), SSPI handshake OK (TLS 1.2, AES-256, 6 ms), test cert verified; (the decrypt loop of this first version of the test hung on a server that keeps the connection open: fixed with a receive timeout) |
| `gnutls2` | tls-wine-host | aarch64 | SSPI: handshake, cert, encrypted GET → `HTTP/1.0 200 ok` (5309 bytes): **PASS** |
| `x64` | tls-wine-host | **x86_64 via box64ec** | everything: **PASS** (WinHTTP 159 ms, WinINet 66 ms) |
| `untrusted` (`NO_TEST_CA=1`, `--expect-untrusted`) | tls-wine-host | aarch64 | cert check `0x800B0109` (`CERT_E_UNTRUSTEDROOT`) as it must: **PASS** |
| `tls13` (`s_server -tls1_3`, `--tls13`) | tls-wine-host + 0041 | aarch64 | handshake TLS 1.3 (0x2000), GET OK: **PASS**; without 0041: `0x80090331` |
| `tls13only-default` (`s_server -tls1_3`, default creds) | tls-wine-host + 0041 | aarch64 | `0x80090304`: default creds stop at TLS 1.2 (by design, see 0041) |
| `public` (`--sspi example.com 443 --tls13`) | tls-wine-host + 0041 | aarch64 | TLS 1.3 to Cloudflare, cert verified with the Mozilla bundle, `HTTP/1.1 403` (no Host header): **PASS** |
| `public12` (`--sspi example.com 443`) | same | aarch64 | **PASS**, TLS 1.2; cipher reported as `0x0` (ChaCha20-Poly1305, which Windows doesn't have and Wine doesn't map; harmless) |

Re-run: `scripts/build-gnutls-ios.sh --host`, `tests/pe-https/build.sh`,
`tests/pe-https/host-run.sh <tag> [--wine dir] [--exe exe] [--tls13|--tls12] [-- https.exe args]`
(`BOX64EC=<host box64ec.dll>` for the x86_64 exe; used `build/box64-host-perf/arm64ec/box64ec.dll`).

## iOS: compiled only

`build/tls-wine-ios` = APFS clone of `build/rc-wine-ios` (= `build/wine-ios` + crypt32 0031/0032)
with `secur32.so`, `crypt32.so` (worktree sources, GnuTLS on) and `secur32.dll` (0041) rebuilt by
the same two helper scripts: they compile and link for `arm64-apple-ios27.0` (iPhoneOS 27.1 SDK)
without warnings, and both `.so` files contain the name `@rpath/GnuTLS.framework/GnuTLS`.
`build/wine-ios`, `build/wine-runtime` and every other build dir were not touched.

**Not done**: a full `WINE_GNUTLS=1` iOS build of the worktree (only its configure ran, in
`build/tls-wine-ios-full`), because the Mac had **5.7 GB free** and a load average over 100 from the
other agents' builds; a full build dir is ~3.4 GB.

## Licences (LGPL in a sideloaded app)

GnuTLS and libtasn1 are LGPL-2.1+; Nettle and GMP are dual LGPL-3+ / GPL-2+ (we use LGPL-3+). Wine
itself is LGPL-2.1+, so the app already has these obligations; nothing new in kind:

* The libraries are a **separate dynamic library** (`GnuTLS.framework`) that Wine only `dlopen()`s:
  the user can replace it with a modified build of the same libraries. That is the LGPL's "suitable
  shared library mechanism". Static linking into `secur32.so` would oblige us to ship object files
  for relinking, so don't.
* Ship the licence texts (`build/tls-gnutls-ios/licenses/`; the app's licence/about screen should
  list GnuTLS, Nettle, GMP, libtasn1 next to Wine) and make the exact sources available.
  `scripts/build-gnutls-ios.sh` pins URL + SHA-256, but `vendor/tls-dl/` is git-ignored, so the
  tarballs themselves are not in the repository: attach them to each release that ships the IPA
  (or give a written offer); upstream URLs alone are not a reliable source offer.
* LGPL-3's "Installation Information" clause (Nettle, GMP) is about User Products sold with locked
  software. With sideloading the user signs the app themselves (Sideloadly), so they can replace
  `Frameworks/GnuTLS.framework` and re-sign: fine. This would be a real problem only for App Store
  distribution, which WiniOS doesn't do (and couldn't anyway).

## One-process app: lsass inside the app

2026-12-22, follow-up of the first phone run. Mac only unless it says phone.

**Result: lsass is not needed for HTTPS. The app was missing `schannel.dll`.** Fix: one line in
`scripts/dll-sets/apps.txt`. No Wine change, no patch, no rebuild. Not yet run on the phone.

### What failed on the phone

`https-x86_64.exe --sspi example.com 443`, with and without JIT (`build/q1222/https-{N,J}.log`):

    err:secur32:start_samss Failed to open service manager
    err:secur32:load_auth_packages Failed to get security packages list: 80090304
    FAIL winhttp 0x80090305 ; wininet 12157 ; sspi AcquireCredentialsHandle 0x80090305

The two `err:` lines are real but unrelated. The Mac runs in the table above that **passed**
(`gnutls1`, `public`, `tls13`, `x64`, ...) print the same two lines: they had no services either.

* secur32 has two separate providers. schannel is built in and runs in the calling process
  (`SECUR32_initSchannelSP`, GnuTLS). lsass only serves the SSP/AP packages (Negotiate, NTLM, Kerberos).
* The schannel provider is registered with the module name `schannel.dll`, and
  `SECUR32_findPackageW` does `LoadLibraryW("schannel.dll")` on first use. If that fails, the
  package counts as not found: `0x80090305`, with no message.
* `schannel.dll` was built but in no DLL set. Nothing imports it, so `dll-closure.py` can't find it.
* GnuTLS very probably did load on the phone: when it doesn't, secur32 prints
  `no schannel support, expect problems` (err class, on in those runs), and the logs don't have it.
  Checked on the Mac with an unloadable library name (`ti-nolib`): both that line and
  `winediag: Failed to load libgnutls` appear.
  That is an inference from the logs; no handshake has run on the phone yet.

### Evidence (Mac)

`build/ti-wine-host-phoneset` = clone of `build/tls-wine-host` with every PE module removed that
`stage-all.sh --x64 --apps` does not stage (no services.exe, lsass.exe, rpcss.exe). Only
`schannel.dll` differs between "before" and "after". x86_64, arm64ec and aarch64 test programs each:

| Run | before | after |
|---|---|---|
| `--sspi example.com 443` | FAIL, same three errors as the phone | PASS (WinHTTP 200, WinINet 200, TLS 1.2) |
| the same with `--tls13` | FAIL (measured on `build/ti-wine-host-noschannel`) | PASS (TLS 1.3) |
| local `s_server`, TLS 1.2 and 1.3 (`--no-net`) | not run | PASS |
| `tests/pe-tls --net` | chain checks PASS, its WinHTTP GET fails `0x80090305` (`noschannel`) | PASS, WinHTTP 200 |

The two lsass errors are printed in every run, before and after. Logs: `build/tls-test/ti-*.log`,
`build/rc-test/ti-*.log`.

### Why lsass is not hosted in the app (for now)

It is possible: the server functions in `programs/lsass/lsass.c` already treat a NULL binding as
"in process" (`SECPKG_CALL_IN_PROC`), so secur32 could call them directly, without RPC or a thread,
when `OpenSCManager` fails. But on iOS there would be nothing behind it:

* NTLM (`msv1_0`) starts Samba's `ntlm_auth` with `posix_spawnp`: impossible in the app, and there is no such binary.
* Kerberos: `dlls/kerberos` is disabled in the iOS build (no GSSAPI library).
* That leaves Negotiate, which only forwards to those two.

Programs would see a Negotiate package that can never log in. It becomes worthwhile together with an
NTLM implementation that needs no helper process. Until then these fail in the app: NTLM/Negotiate
logins (company proxies and servers, WinHTTP/WinINet integrated authentication) and
`LsaLookupAuthenticationPackage`.

## Phone test (to do)

1. `git am patches/wine/apps/0041-*.patch` on `winios/apps` (after 0027, 0028, 0031, 0032; it
   touches only `dlls/secur32`), then `WINE_GNUTLS=1 scripts/build-wine-ios.sh` (full reconfigure
   and rebuild; free disk first). Quicker for a first look: stage `build/tls-wine-ios`
   (`WINE_BUILD=build/tls-wine-ios WINE_RUNTIME=build/tls-wine-runtime scripts/stage-all.sh --x64 --apps`);
   `secur32.dll` changed, so its signed-code pages must be regenerated (stage-all's last step).
   Checked tonight: `scripts/stage-wine-runtime.sh --apps --no-prefix-template` with that
   `WINE_BUILD`/`WINE_RUNTIME` (288 MB, `build/tls-test/stage.out`) stages `secur32.so` and
   `crypt32.so` with GnuTLS (no staging change needed: the apps set copies a DLL's `.so` when the
   build has one), `winhttp.dll`, `wininet.dll` and `ca-certificates.crt`. Fonts and signed code
   (the rest of `stage-all.sh`) were not run.
2. `scripts/build-gnutls-ios.sh` (already built), `scripts/device-build.sh` (runs `xcodegen`;
   check the build log says nothing like "GnuTLS not embedded" and that
   `WiniOS.app/Frameworks/GnuTLS.framework/GnuTLS` is signed).
3. In a bottle with network: `tests/pe-https/build/https-aarch64.exe` and `https-x86_64.exe`
   with arguments `--sspi example.com 443` (and once more with `--tls13`): expect `RESULT: PASS`
   (WinHTTP 200, WinINet 200, SSPI handshake, certificate verified, `HTTP/1.1 403`).
4. If schannel still says `0x80090305`: first check that `schannel.dll` is staged (section above), then `-wine-env=WINEDEBUG=+secur32,+winediag` and look for
   `Failed to load libgnutls` (dlopen failed: framework missing, unsigned, or the rpath is not
   searched from `secur32.so`; MoltenVK proves the same path works from `win32u.so`). Fallback that
   needs no rpath: configure with `ac_cv_lib_soname_gnutls=@executable_path/Frameworks/GnuTLS.framework/GnuTLS`.
5. Local-server variant (own CA): run `openssl s_server -www` on the Mac's LAN address with a
   certificate whose SAN is that IP, put the Mozilla bundle + the test CA into the app's
   Documents (`D:`), `-wine-env=WINIOS_CA_BUNDLE=<that file's Unix path>`, run
   `https.exe --no-net --sspi <ip> <port>`.
6. Real-world: steamcmd does its own TLS (already works); try a launcher that uses WinHTTP.

## Ideas / next steps

* Make `WINE_GNUTLS=1` the default in `build-wine-ios.sh` once the phone test passes.
* TLS 1.3 by default (as Windows 11): flip 0041's "disabled by default" to FALSE once programs
  have been seen working with it (servers that refuse TLS 1.2 are rare).
* Map ChaCha20-Poly1305 or leave it out of the default priority string (Windows doesn't offer it;
  some programs print the cipher id).
* GMP is built without assembly; RSA/ECDHE cost per handshake is a few ms on the Mac. If handshakes
  show up on the phone, try GMP's arm64 assembly (`--enable-assembly`, needs testing on Darwin).
* `gpg --verify` the four tarballs against the GNU keyring once `gpg` is installed.
* Send 0041's two `get_protocol` lines upstream (they're correct everywhere); the table entry too
  with a registry default.

## Files

| File | What |
|---|---|
| `scripts/build-gnutls-ios.sh` | GMP + Nettle + libtasn1 + GnuTLS, iOS framework / host dylib |
| `vendor/tls-dl/{gmp-6.3.0,nettle-3.10.2,libtasn1-4.21.0,gnutls-3.8.14}/` | pinned tarballs |
| `scripts/build-wine-ios.sh` | `WINE_GNUTLS=1` (opt-in) |
| `project.yml` | "Embed GnuTLS" phase |
| `patches/wine/apps/0041-WINIOS-secur32-Offer-TLS-1.3-when-a-program-asks-for.patch` | TLS 1.3 on request |
| `tests/pe-https/` | `https.c`, `https-wininet.c`, `build.sh`, `host-run.sh` |
| `build/tls-wine-src` (worktree, branch `winios/tls`), `build/tls-gnutls-{ios,host}`, `build/tls-src`, `build/tls-wine-host`, `build/tls-wine-ios`, `build/tls-wine-ios-full` (configure only), `build/tls-test` (logs, prefixes, certs, the two rebuild helpers) | work dirs (git-ignored) |
