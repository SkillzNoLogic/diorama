import Foundation

/// What the installed build really contains, found by looking at the bundled Wine runtime
/// (not at what the code could do): the Settings screen shows a feature as available only
/// when its files are there, and says in one line why not otherwise.
struct Capability: Identifiable, Equatable {
    let id: String
    let title: String
    let available: Bool
    /// One line: what it is when available, why not otherwise.
    let detail: String
}

enum Capabilities {
    /// The bundle's Wine tree (wine/lib/wine/...); nil in a build without a staged runtime.
    static var wineLib: URL? {
        let url = Bundle.main.bundleURL.appendingPathComponent("wine/lib/wine")
        return FileManager.default.fileExists(atPath: url.path) ? url : nil
    }

    private static func exists(_ relative: String, in base: URL?) -> Bool {
        guard let base else { return false }
        return FileManager.default.fileExists(atPath: base.appendingPathComponent(relative).path)
    }

    /// The file contains the ASCII string (a symbol or a marker); reads at most 32 MB.
    static func file(_ url: URL, contains marker: String) -> Bool {
        guard let handle = try? FileHandle(forReadingFrom: url) else { return false }
        defer { try? handle.close() }
        guard let data = try? handle.read(upToCount: 32 << 20) else { return false }
        return data.range(of: Data(marker.utf8)) != nil
    }

    static func detect() -> [String: [Capability]] {
        let lib = wineLib
        let unix = lib?.appendingPathComponent("aarch64-unix")
        let pe = lib?.appendingPathComponent("aarch64-windows")
        let frameworks = Bundle.main.bundleURL.appendingPathComponent("Frameworks")
        let noRuntime = "No Wine runtime in this build (scripts/stage-all.sh)."
        var out: [String: [Capability]] = [:]

        // input
        let uikit = unix?.appendingPathComponent("wineuikit.so")
        let mouse = uikit.map { file($0, contains: "__wine_uikit_mouse_event") } ?? false
        let xinputDLL = pe?.appendingPathComponent("xinput1_4.dll")
        let xinput = xinputDLL.map { file($0, contains: "WINIOS_GAMEPAD_BLOCK") } ?? false
        let xinputPresent = xinputDLL.map { FileManager.default.fileExists(atPath: $0.path) } ?? false
        out["input"] = [
            Capability(id: "relative-mouse", title: "Mouse capture (relative motion)", available: mouse,
                       detail: lib == nil ? noRuntime : mouse ? "Games that hide or confine the cursor get raw mouse motion."
                       : "The display driver of this build has no relative mouse input (Wine branch winios/input)."),
            Capability(id: "xinput", title: "Controllers as XInput", available: xinput,
                       detail: lib == nil ? noRuntime : xinput ? "Up to 4 controllers reach Windows programs as Xbox controllers."
                       : xinputPresent ? "This build's XInput DLLs have no iOS backend (Wine branch winios/input)."
                       : "No XInput DLLs are staged in this build."),
            Capability(id: "dinput", title: "Controllers through DirectInput", available: false,
                       detail: "Not yet: DirectInput finds controllers through Wine's HID stack, which doesn't run in the app."),
        ]

        // graphics
        let moltenVK = FileManager.default.fileExists(atPath: frameworks.appendingPathComponent("MoltenVK.framework/MoltenVK").path)
        let winevulkan = exists("winevulkan.dll", in: pe)
        let wined3d = exists("wined3d.dll", in: pe)
        out["graphics"] = [
            Capability(id: "gdi", title: "Windows desktop (GDI)", available: uikit.map { FileManager.default.fileExists(atPath: $0.path) } ?? false,
                       detail: lib == nil ? noRuntime : "Windows are drawn by the CPU into the desktop image."),
            Capability(id: "vulkan", title: "Vulkan (MoltenVK)", available: moltenVK && winevulkan,
                       detail: moltenVK && winevulkan ? "Vulkan programs draw on the GPU through Metal."
                       : !moltenVK ? "MoltenVK is not in this build." : "winevulkan is not staged in this build."),
            Capability(id: "d3d", title: "Direct3D 9-11 on the GPU", available: moltenVK && wined3d && winevulkan,
                       detail: moltenVK && wined3d && winevulkan ? "wined3d renders Direct3D through Vulkan."
                       : "Needs wined3d with Vulkan and MoltenVK in the build (in progress)."),
        ]

        // audio
        let coreaudio = exists("winecoreaudio.so", in: unix)
        let mmdevapi = exists("mmdevapi.dll", in: pe)
        out["audio"] = [
            Capability(id: "audio", title: "Sound (WASAPI, waveOut, DirectSound, XAudio2)", available: coreaudio && mmdevapi,
                       detail: coreaudio && mmdevapi ? "Windows sound plays through iOS audio."
                       : !coreaudio ? "This build has no iOS audio driver yet (winecoreaudio)." : "mmdevapi is not staged."),
        ]

        // 32-bit
        let i386 = exists("i386-windows", in: lib)
        let wowbox = exists("i386-windows/wowbox64.dll", in: lib) || exists("aarch64-windows/wowbox64.dll", in: lib)
        out["32bit"] = [
            Capability(id: "32bit", title: "32-bit Windows programs", available: i386 && wowbox,
                       detail: i386 && wowbox ? "32-bit x86 programs run through WoW64 and Box64."
                       : "Not available: iOS maps nothing below 4 GB, where 32-bit programs must live (research in progress)."),
        ]

        // .NET
        let monoBase = Bundle.main.bundleURL.appendingPathComponent("wine/share/wine/mono")
        let mono = (try? FileManager.default.contentsOfDirectory(atPath: monoBase.path))?.contains { $0.hasPrefix("wine-mono") } ?? false
        let mscoree = exists("mscoree.dll", in: pe)
        out["dotnet"] = [
            Capability(id: "dotnet", title: ".NET Framework programs (Wine Mono)", available: mono && mscoree,
                       detail: mono && mscoree ? "Wine Mono is shared by every bottle."
                       : !mono ? "Wine Mono is not in this build." : "mscoree is not staged."),
        ]
        return out
    }
}
