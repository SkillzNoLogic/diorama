# Installing WiniOS with Sideloadly

1. Build the IPA on your Mac: `./scripts/package-ipa.sh` → `build/WiniOS.ipa`.
2. Open Sideloadly, connect your iPhone/iPad, drag in `build/WiniOS.ipa`.
3. Sign with your Apple ID. A **paid developer account** is strongly recommended: the
   memory entitlements in `App/Resources/WiniOS.entitlements` (`increased-memory-limit`,
   `extended-virtual-addressing`) may be dropped when signing with a free account, and free
   installs expire after 7 days.
4. On the device: Settings → Privacy & Security → Developer Mode → on (required for JIT).
5. Install a JIT enabler (e.g. StikDebug), pair it, and enable JIT for WiniOS each launch.
6. Open WiniOS → tap the JIT row → **Run JIT self-test**.

Report back: device model, iOS version, the code-sign flags shown, page size, and the
self-test result. That's the M0 exit check in `ROADMAP.md`.
