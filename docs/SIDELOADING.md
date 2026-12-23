# Installing Diorama with Sideloadly

You need an iPhone or iPad with **iOS / iPadOS 27 or later**, a computer with
[Sideloadly](https://sideloadly.io), and an Apple ID.

1. Download `Diorama-<version>.ipa` from the
   [Releases page](https://github.com/SkillzNoLogic/diorama/releases), or build it on a Mac with
   `scripts/package-ipa.sh` (→ `build/Diorama.ipa`).
2. Open Sideloadly, connect the device by cable, and drag in the IPA.
3. Enter your Apple ID and press **Start**. Sideloadly signs it for you. Don't use its "Remove Extensions"
   option: the built-in JIT is an app extension. It normally takes a second App ID (a free account gets 10 in 7 days).
4. On the device: **Settings → General → VPN & Device Management** → trust your Apple ID.
5. **Settings → Privacy & Security → Developer Mode** → on, then restart.
6. For fast x64 programs, install **StikDebug**, pair it by its own guide, then in Diorama tap the
   **JIT** banner → **Enable JIT via StikDebug**. Do this every time you open Diorama. Without it,
   programs still run, but slower.

   **Or, experimental and not yet tested on a device: built-in JIT, without StikDebug.** Install
   **LocalDevVPN** (free, App Store). On the JIT screen choose **Built-in**, tap **Pair with this device**, then go to
   **Settings → Privacy & Security → Developer Mode → Pair with Diorama** and type the code from the
   notification (Wi-Fi on, once only). From then on: **Enable JIT**. It doesn't work over cellular data.
7. **Setup check** on the main screen shows what this copy can do: debugger, memory limit, days left.

| Account | What to expect |
|---|---|
| Free Apple ID | The app stops opening after **7 days**: sign it again with Sideloadly. Keep the app installed and your bottles stay |
| Paid developer account | Lasts a year |

**Not tested yet:** this route itself. The same build was tested on an iPhone 18 Pro, but signed by
Xcode with a free account. If Sideloadly drops the `increased-memory-limit` entitlement, large
programs such as Steam may run out of memory.
