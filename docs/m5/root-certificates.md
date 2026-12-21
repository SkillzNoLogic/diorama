# M5: Root certificates for WiniOS bottles (2026-12-22, Mac only)

Follow-up of `docs/m5/steamcmd.md` §4. Nothing here was run on the phone.

## Problem

Windows programs that check TLS chains with CryptoAPI (`CertGetCertificateChain`,
`CertVerifyCertificateChainPolicy`, and everything built on them: steamcmd, launchers,
schannel/WinHTTP/WinINet users) need roots in the Windows `ROOT` store. Wine fills that store
from the host (`dlls/crypt32/unixlib.c` `load_root_certs`, called by `rootstore.c`
`CRYPT_ImportSystemRootCertsToReg` the first time a process opens `ROOT`): on macOS from
`SecTrustSettingsCopyCertificates`, elsewhere from `/etc/ssl/certs` and friends. On iOS
`ios-build/0012` removed the SecTrustSettings part (not in the iOS SDK) and no known path
exists, so the store holds only Wine's five built-in Microsoft roots and every public chain fails
with `CERT_TRUST_IS_UNTRUSTED_ROOT`. (The template has no roots either: the template build never
opens `ROOT`.)

## Decision: the app ships a PEM bundle, crypt32 reads it (option b)

| | (a) roots written into the template's `system.reg` | **(b) crypt32 reads a bundle in the app (chosen)** |
|---|---|---|
| New bottles | yes | yes |
| Existing bottles | **no**: a prefix keeps what the template had when it was created (`HANDOFF.md`), and the app has no bottle-update step | **yes**: synced the next time any program opens `ROOT` |
| Roots updated / removed (distrust) | needs a new update mechanism | app update ships a new file; Wine's own host-sync adds new roots and deletes removed ones |
| Wine change | none | ~50 lines in `crypt32/unixlib.c`, iOS only (`__WINIOS__`) |
| Cost per process | none | first `ROOT` open in a bottle: parse + check 113 roots (Mac: 37 to 46 ms ARM64, 68 ms x64/box64ec); later opens ~20 ms |

(b) reuses exactly the mechanism Wine has for Linux/macOS hosts, so the bookkeeping is
upstream code: `rootstore.c` `sync_trusted_roots_from_known_locations` records every root it
imports from the host in `HKLM\Software\Wine\HostImportedCertificates` (value = SHA-1, `1`) and
deletes registry roots that are marked there but no longer delivered by the host. That is the
logic the scout hit: copying root keys into `system.reg` **without** an (empty)
`HostImportedCertificates` key makes Wine treat them all as "imported by an older Wine" and delete
them because the host delivers none. With (b) the host is the bundle, so nothing has to be
pre-seeded and the bookkeeping stays consistent. Roots a program or user adds itself are not
marked and are never deleted.

### What crypt32 does on iOS (`patches/wine/apps/0031`)

In `load_root_certs`, `#ifdef __WINIOS__`, after the (macOS-only) keychain block and before the
`/etc/ssl` list:

1. `WINIOS_CA_BUNDLE` set: read that PEM file; set but empty: no bundle (test switch).
2. otherwise `<data dir>/ca-certificates.crt`, data dir from `ntdll_get_data_dir()` (the NT path
   `\??\unix\...` turned back into a Unix path). In the app that is
   `WiniOS.app/wine/share/wine/ca-certificates.crt` (next to `nls/`, same rule ntdll uses for the
   NLS files). In a Wine build tree (no data dir): `<build dir>/ca-certificates.crt`.

PEM parsing is Wine's existing `import_certs_from_path` (`-----BEGIN CERTIFICATE-----` blocks;
the curl bundle's comment lines are skipped). No App/ change: the launcher does not need to set
anything.

### Second patch: partial chains were accepted (`patches/wine/apps/0032`)

Found with the empty store: the example.com chain the server sends ends in a cross-signed
"SSL.com TLS ECC Root CA 2022" whose issuer (AAA Certificate Services) was not in the store, so
the chain is `CERT_TRUST_IS_PARTIAL_CHAIN` (0x10000) without `CERT_TRUST_IS_UNTRUSTED_ROOT`,
and Wine's `CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL)` returned **0 (trusted)**.
Same for a leaf sent without its intermediate. Both the SSL and the base policy only looked at
`UNTRUSTED_ROOT`/`CYCLIC`. That is a real hole in upstream Wine 12.0-rc3, independent of iOS:
any program that trusts the policy result accepts a chain that ends in an issuer nobody knows
(e.g. an attacker's made-up intermediate). Windows answers `CERT_E_CHAINING` (0x800B010A),
which is what 0032 returns now, unless the caller passes the unknown-CA ignore flags
(`SECURITY_FLAG_IGNORE_UNKNOWN_CA`, `CERT_CHAIN_POLICY_ALLOW_UNKNOWN_CA_FLAG`; I believe those
also cover partial chains on Windows, not verified). Wine's own conformance tests
(`dlls/crypt32/tests/chain.c`) were not run (tests are disabled in our builds); worth sending
upstream with a test.

## The bundle

| | |
|---|---|
| Source | Mozilla's root program (NSS `certdata.txt`), as converted by curl: `https://curl.se/ca/cacert-2026-12-03.pem` (the same bytes as `https://curl.se/ca/cacert.pem` on the fetch date) |
| Mozilla data as of | Thu Dec 3 04:12:02 2026 GMT (header of the file) |
| Fetched | 2026-12-22, `curl -fsSL` over HTTPS |
| SHA-256 | `e356a5219f234da64b8589947e3a6f1ed9fc0906358c8d354d804bf3c0ff2f12` (matches curl.se's `.sha256` file) |
| Size | 189,475 bytes, 113 certificates (TLS server-auth trust only) |
| In the repo | `scripts/root-certs/cacert-2026-12-03.pem` |
| Update | `scripts/root-certs/update-ca-bundle.sh [<date> <sha256>]` (pinned date + hash; refuses a mismatch), then re-stage |
| In the app | `scripts/stage-wine-runtime.sh` copies the newest `scripts/root-certs/cacert-*.pem` (or `$CA_BUNDLE`) to `build/wine-runtime/wine/share/wine/ca-certificates.crt`; `project.yml` already copies all of `wine/` into the app |

Mozilla's set rather than the Mac's `SystemRootCertificates.keychain`: it is the standard
portable TLS set, has a dated, hash-checked download, and does not depend on which macOS the
build machine runs. It has no code-signing-only roots (Authenticode); Wine's five Microsoft roots
stay as before.

112 of the 113 are imported. `e-Szigno TLS Root CA 2023` is rejected by Wine's
`check_and_store_certs`; the trace does not name the error bits. It is the bundle's ECDSA P-521 /
SHA-512 root, so missing P-521 support in Wine's chain check is the likely cause (not verified).
Because it is never stored it counts as "new" and is checked again in every
process that opens `ROOT` (one chain build, small). Not a problem for now.

## Verification (Mac, empty host store)

Host Wine = `build/wine-host` (ARM64EC ntdll, same `-D__WINIOS__` build as for the template, but
its crypt32 still has the macOS keychain code), with the host roots hidden by
`build/steamcmd-scout/probe/noroots.dylib` (`SecTrustSettingsCopyCertificates` reports nothing;
the Mac's `/etc/ssl/certs` is empty), i.e. what crypt32 sees on iOS. The patched build is
`build/rc-wine-host`: an APFS clone of `build/wine-host` with `crypt32.so` (0031) and
`crypt32.dll` (0032) rebuilt from the same changes applied to `vendor/wine-host-wt`'s files
(`build/rc-host-src/`), bundle at `build/rc-wine-host/ca-certificates.crt` (the build-tree
default path, so the NT-to-Unix data-dir path is exercised, not only the env override). Every
run uses a fresh copy of `build/prefix-template` unless noted.

One gotcha for anyone reproducing: `DYLD_INSERT_LIBRARIES` must be set on the command line of
`/usr/bin/env` right before `wine`; exported through `perl`/`bash` (SIP binaries) it is dropped
and the Mac's 151 keychain roots are imported silently.

### Test program `tests/pe-tls` (`build.sh`, `host-run.sh`)

`tls.exe` (aarch64, x86_64, arm64ec): count of the `ROOT` store; the real chains of
`example.com` (Cloudflare/SSL.com, ECDSA) and `client-update.steamstatic.com` (Let's Encrypt
YR2 / ISRG), captured on 2026-12-22 and checked at leaf notBefore + 1 day (does not expire);
the same chain with a wrong host name; a self-signed certificate; a leaf without its
intermediate (no AIA download); optional `--net` WinHTTP GET.

| Run | Wine | ROOT | example.com | steamstatic | wrong name | self-signed | partial chain | Result |
|---|---|---|---|---|---|---|---|---|
| control, `--expect-empty` | unpatched | 5 | **0 (trusted!)** | 0x800B0109 | (0x800B010F) | 0x800B0109 | **0 (trusted!)** | FAIL: shows the policy hole |
| bundle, fresh prefix | 0031+0032 | 117 (5 MS + 112) | 0 | 0 | 0x800B010F | 0x800B0109 | 0x800B010A | **PASS** |
| x86_64 exe via box64ec | 0031+0032 | 117 | 0 | 0 | 0x800B010F | 0x800B0109 | 0x800B010A | **PASS** |
| existing bottle (the control prefix, already used with the empty store) | 0031+0032 | 117 | 0 | 0 | ok | ok | ok | **PASS**, 2nd run same, `ROOT` open 20 ms |
| bundle without ISRG Root X1 (`WINIOS_CA_BUNDLE`), same prefix | 0031+0032 | 116 | 0 | 0x800B0109 | | | | FAIL as intended: removed root deleted from the bottle |
| full bundle again, same prefix | 0031+0032 | 117 | 0 | 0 | ok | ok | ok | **PASS**: root restored |
| `WINIOS_CA_BUNDLE=` (off), `--expect-empty` | 0031+0032 | 5 | 0x800B010A | 0x800B0109 | | 0x800B0109 | 0x800B010A | PASS (nothing trusted) |

The prefix after the bundle run: 117 root keys in `system.reg`, 112 values in
`HostImportedCertificates`. Logs: `build/rc-test/*.log`, prefixes `build/rc-test/prefix-*`.

**WinHTTP** (`--net`): `0x80090305` `SEC_E_SECPKG_NOT_FOUND`. The host Wine and the iOS Wine are
both configured `--without-gnutls`, so schannel has no TLS provider: **WinHTTP/WinINet HTTPS
does not work in WiniOS at all, with or without roots.** The root store helps programs that do
their own TLS and check chains with CryptoAPI (steamcmd measured; others likely, e.g. programs
whose TLS library takes its roots from the Windows store). A TLS provider for schannel on iOS is a separate task.

### steamcmd (`build/rc-steamcmd/run.sh`)

steamcmd 1797452023 (the bootstrapped 64-bit copy from the scout, `steamapps/` and logs
removed), box64ec dynarec, fresh template prefix, noroots probe,
`+login anonymous +app_info_update 1 +app_update 1007 validate +quit`:

| Wine | Result |
|---|---|
| `build/wine-host` (no bundle) | `Download failed: http error 0 (client-update.steamstatic.com/steam_cmd_win64)`, then hangs at `Loading Steam API...`; killed after 90 s |
| `build/rc-wine-host` (0031+0032 + bundle) | update check OK, `Connecting anonymously to Steam Public...OK`, 68 MB depot downloaded, `Success! App '1007' fully installed.`, exit 0 after **12 s**; the 8 files are byte-identical (SHA-1) to the scout's CrossOver-verified download |

## iOS build

`build/rc-wine-ios`: APFS clone of `build/wine-ios` with its `Makefile` pointed at
`build/rc-wine-src`'s `crypt32/unixlib.c` and `chain.c`; `make dlls/crypt32/crypt32.so
dlls/crypt32/aarch64-windows/crypt32.dll` builds without warnings (`arm64-apple-ios27.0`,
iPhoneOS 27.1 SDK); `crypt32.so` imports `ntdll_get_data_dir`, `ntdll_get_build_dir`,
`ntdll_wcstoumbs` (all exported by our ntdll.so). Staging test:
`WINE_BUILD=build/rc-wine-ios WINE_RUNTIME=build/rc-wine-runtime scripts/stage-wine-runtime.sh
--no-prefix-template` puts `wine/share/wine/ca-certificates.crt` (189,475 bytes) into the
runtime. `build/wine-ios` and `build/wine-runtime` were not touched.

To ship: `git am patches/wine/apps/0031-*.patch patches/wine/apps/0032-*.patch` on the
`winios/apps` branch of `vendor/wine` (they apply on 7627b4a; the worktree with both commits is
`build/rc-wine-src`, branch `winios/root-certs`), rebuild Wine for iOS, `stage-all.sh`. Patches
0029/0030 are reserved for another agent; 0031/0032 touch only `dlls/crypt32`.

## Phone test (not done)

1. Build with 0031+0032 and the staged bundle; check the app contains
   `wine/share/wine/ca-certificates.crt`.
2. Run `tests/pe-tls/build/tls-aarch64.exe` and `tls-x86_64.exe` in a **new** bottle: expect
   `RESULT: PASS`, `ROOT store: 117 certificates`; note the "opened in N ms" (first open per bottle
   checks all 113 roots).
3. Run it in an **old** bottle (created before the change): must also pass (sync on first open).
4. With `-wine-env=WINEDEBUG=trace+crypt`: the log should show
   `import_bundled_root_certs bundle ".../WiniOS.app/wine/share/wine/ca-certificates.crt"` and
   `existing 0, deleted 0, new 113` the first time, `existing 112, deleted 0, new 1` later (the
   rejected e-Szigno root is re-checked, and rejected, on every first `ROOT` open of a process). If the path is missing,
   the data dir is not what ntdll thinks; `-wine-env=WINIOS_CA_BUNDLE=<path>` is the fallback.
5. steamcmd per `docs/m5/steamcmd.md` (still needs the re-run workaround for the self-update).

## Files

| File | What |
|---|---|
| `patches/wine/apps/0031-WINIOS-crypt32-Import-root-certificates-from-a-CA-bu.patch` | bundle import on iOS |
| `patches/wine/apps/0032-WINIOS-crypt32-Reject-partial-chains-in-the-base-and.patch` | `CERT_E_CHAINING` for partial chains |
| `scripts/root-certs/cacert-2026-12-03.pem`, `update-ca-bundle.sh` | the bundle, pinned fetch |
| `scripts/stage-wine-runtime.sh` | stages the bundle as `wine/share/wine/ca-certificates.crt` |
| `tests/pe-tls/` | `tls.c`, `chains/*.pem`, `build.sh`, `host-run.sh` |
| `build/rc-wine-src` (worktree), `build/rc-wine-host`, `build/rc-host-src`, `build/rc-wine-ios`, `build/rc-wine-runtime`, `build/rc-test`, `build/rc-steamcmd` | work dirs (git-ignored) |

`scripts/build-prefix-template.sh` is unchanged: with (b) the template needs nothing. If the
template build ever opens `ROOT` (its host Wine still has the macOS keychain code), the Mac's
roots would land in the template marked as host-imported; the bundle sync on iOS would then
delete the ones Mozilla does not have, so it would be harmless, but `fix-registry.py` could
assert that no `Root\Certificates\*` key is present.
