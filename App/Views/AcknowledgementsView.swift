import SwiftUI

/// About + the licences of what the app is built from and ships.
struct AboutView: View {
    @Environment(\.dismiss) private var dismiss

    private var version: String {
        let info = Bundle.main.infoDictionary
        return "\(info?["CFBundleShortVersionString"] as? String ?? "?") (\(info?["CFBundleVersion"] as? String ?? "?"))"
    }

    var body: some View {
        List {
            Section {
                LabeledContent("Diorama", value: version)
                LabeledContent("Wine runtime", value: Runtime.isInstalled ? "Wine 12.0-rc3 (iOS port)" : "Not bundled in this build")
                LabeledContent("Runs without JIT", value: Runtime.hasSignedCode ? "Yes (signed code, x64 interpreter)" : "No")
            } footer: {
                Text("Diorama runs Windows programs with Wine and translates x86-64 code with Box64. It is not affiliated with Microsoft, CodeWeavers or the Wine project.\n\nDiorama is free software: you can redistribute it and/or modify it under the terms of the GNU General Public License, version 3 or (at your option) any later version. It comes with ABSOLUTELY NO WARRANTY; see the licence under Acknowledgements.")
            }
            Section {
                ForEach(Acknowledgement.components) { item in
                    NavigationLink { LicenseView(item: item) } label: {
                        VStack(alignment: .leading, spacing: 2) {
                            Text(item.name)
                            Text(item.license).font(.caption).foregroundStyle(.secondary)
                        }
                    }
                }
            } header: {
                Text("Acknowledgements")
            } footer: {
                Text("Wine is free software under the GNU Lesser General Public License. This app loads Wine as separate libraries (the wine folder and Frameworks/libwineserver_inproc.dylib inside the app), which you may replace with your own build. The Wine source this build uses is Wine 12.0-rc3 plus the patch series in the Diorama source repository (patches/wine); the Box64 changes are in patches/box64.")
            }
            let bundled = Acknowledgement.bundledLicenseFiles
            if !bundled.isEmpty {
                Section("Fonts and libraries in the Wine runtime") {
                    ForEach(bundled, id: \.self) { url in
                        NavigationLink(url.deletingPathExtension().lastPathComponent) {
                            LicenseTextView(title: url.deletingPathExtension().lastPathComponent, urls: [url])
                        }
                    }
                }
            }
        }
        .navigationTitle("About")
        .navigationBarTitleDisplayMode(.inline)
        .toolbar { ToolbarItem(placement: .confirmationAction) { Button("Done") { dismiss() } } }
    }
}

struct Acknowledgement: Identifiable {
    var id: String { name }
    var name: String
    var license: String
    var about: String
    /// Text files in the app bundle (App/Resources/Licenses, or wine/share/licenses from the
    /// staged runtime).
    var files: [String] = []

    static let components: [Acknowledgement] = [
        Acknowledgement(
            name: "Diorama",
            license: "GNU GPL 3.0 or later",
            about: "Copyright (c) 2026 the Diorama contributors. The app, its runtime and scripts. The Wine changes (patches/wine) are LGPL 2.1 or later like Wine, the Box64 changes (patches/box64) MIT like Box64. This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.",
            files: ["WiniOS-GPL-3.0"]),
        Acknowledgement(
            name: "Wine",
            license: "GNU LGPL 2.1 or later",
            about: "Wine 12.0-rc3, ported to iOS: ntdll, the in-process wineserver, win32u, the Windows DLLs and the UIKit display driver. Copyright (c) 1993-2026 the Wine project authors. Wine includes third-party libraries under their own licences (zlib, libpng, libjpeg, libtiff, lcms2, libxml2, libxslt, FAudio, mpg123, vkd3d and others: see libs/ in the Wine source).",
            files: ["Wine-LICENSE", "Wine-LGPL-2.1"]),
        Acknowledgement(
            name: "Box64",
            license: "MIT License",
            about: "The x86-64 emulator (interpreter and dynamic recompiler), built as an ARM64EC emulator DLL for Wine. Copyright (c) 2020 ptitSeb and contributors.",
            files: ["Box64-MIT"]),
        Acknowledgement(
            name: "idevice",
            license: "MIT License; its Rust crates: MIT, Apache 2.0, ISC, BSD, CDLA-Permissive 2.0 and others",
            about: "The connection to the device's own debugger, in the JIT helper (PlugIns/DioramaJITHelper.appex). By Jackson Coxson and contributors, https://github.com/jkcoxson/idevice. Built from the pinned commit in scripts/bootstrap-idevice.sh.",
            files: ["idevice-licenses"]),
        Acknowledgement(
            name: "StikJIT",
            license: "Mozilla Public License 2.0",
            about: "The JIT helper's App/JITHelper/DeviceServices.swift comes from StikJIT (https://github.com/StikDebug/StikJIT) and stays under the MPL; its source is in the Diorama repository.",
            files: ["MPL-2.0"]),
        Acknowledgement(
            name: "Porthole, Madeira, Playport",
            license: "GNU GPL 3.0 or later",
            about: "Parts of the built-in JIT: pairing with the device itself is from Porthole (copyright (C) 2026 the Porthole authors, https://github.com/tylerkaska112/Porthole), starting the helper and pairing in the background from Madeira (https://github.com/willfaust/madeira), connecting LocalDevVPN from Playport (https://github.com/playportdev/playport). All changed for Diorama; the changes are named in each file.",
            files: ["WiniOS-GPL-3.0"]),
        Acknowledgement(
            name: "FreeType",
            license: "FreeType License (FTL)",
            about: "Font rasteriser used by Wine's win32u. Portions of this software are copyright (c) The FreeType Project (www.freetype.org). All rights reserved.",
            files: ["FreeType-FTL"]),
        Acknowledgement(
            name: "Liberation fonts",
            license: "SIL Open Font License 1.1",
            about: "Liberation Sans, Serif and Mono: metric-compatible stand-ins for Arial, Times New Roman and Courier New.",
            files: ["Liberation-OFL-1.1", "Liberation-AUTHORS"]),
        Acknowledgement(
            name: "DejaVu fonts",
            license: "Bitstream Vera / DejaVu licence",
            about: "DejaVu font family, based on Bitstream Vera.",
            files: ["DejaVu-LICENSE"]),
        Acknowledgement(
            name: "Selawik",
            license: "SIL Open Font License 1.1",
            about: "Microsoft's open stand-in for Segoe UI.",
            files: ["Selawik-OFL-1.1"]),
        Acknowledgement(
            name: "Wine fonts",
            license: "GNU LGPL 2.1 or later",
            about: "Tahoma, Marlett, Symbol, Wingdings and the bitmap system fonts made by the Wine project.",
            files: ["Wine-fonts-LGPL-2.1"]),
        Acknowledgement(
            name: "LLVM and mingw-w64 runtime",
            license: "Apache 2.0 with LLVM exceptions; ZPL 2.1 and public domain",
            about: "The Windows-side code is compiled with llvm-mingw. Pieces of LLVM's compiler-rt and of the mingw-w64 runtime are linked into those DLLs."),
        Acknowledgement(
            name: "MoltenVK",
            license: "Apache License 2.0",
            about: "Vulkan on Apple's Metal, used for Vulkan and Direct3D. Copyright (c) The Brenwill Workshop Ltd. and contributors.",
            files: ["MoltenVK-Apache-2.0"]),
        Acknowledgement(
            name: "GnuTLS, Nettle, GMP, libtasn1",
            license: "GNU LGPL 2.1 or later (GnuTLS, libtasn1); LGPL 3 or later / GPL 2 or later (Nettle, GMP)",
            about: "TLS for Windows programs' HTTPS (schannel), in Frameworks/GnuTLS.framework when the build includes it. GnuTLS: copyright the Free Software Foundation and the GnuTLS authors. Nettle: copyright Niels Möller and others. GMP: copyright the Free Software Foundation. libtasn1: copyright the Free Software Foundation.",
            files: ["Wine-LGPL-2.1", "LGPL-3.0", "WiniOS-GPL-3.0"]),
        Acknowledgement(
            name: "OpenAL Soft",
            license: "GNU LGPL 2 or later",
            about: "OpenAL for Windows games (openal32.dll), when the build includes it. Copyright (c) Chris Robinson and contributors.",
            files: ["OpenAL-Soft-COPYING"]),
        Acknowledgement(
            name: "Wine Mono",
            license: "MIT, LGPL and others (see the Wine Mono source)",
            about: "The .NET runtime for Windows programs, when the build includes it. Based on Mono and Microsoft's .NET reference source; each part keeps its own licence: https://github.com/wine-mono/wine-mono"),
        Acknowledgement(
            name: "Mozilla root certificates",
            license: "Mozilla Public License 2.0",
            about: "The list of trusted certificate authorities given to every bottle (wine/share/wine/ca-certificates.crt), from Mozilla's NSS via curl's mk-ca-bundle. Licence: https://mozilla.org/MPL/2.0/"),
    ]

    /// Finds a licence text by base name in the two places they can be.
    static func url(forFile name: String) -> URL? {
        if let url = Bundle.main.url(forResource: name, withExtension: "txt") { return url }
        let staged = licensesFolder.appendingPathComponent(name + ".txt")
        return FileManager.default.fileExists(atPath: staged.path) ? staged : nil
    }

    static var licensesFolder: URL {
        Bundle.main.bundleURL.appendingPathComponent("wine/share/licenses", isDirectory: true)
    }

    /// Whatever the staging scripts put into wine/share/licenses, so a newly staged
    /// component shows up without a change here.
    static var bundledLicenseFiles: [URL] {
        ((try? FileManager.default.contentsOfDirectory(at: licensesFolder, includingPropertiesForKeys: nil)) ?? [])
            .filter { $0.pathExtension == "txt" }
            .sorted { $0.lastPathComponent < $1.lastPathComponent }
    }
}

private struct LicenseView: View {
    let item: Acknowledgement

    var body: some View {
        LicenseTextView(title: item.name, header: item.about + "\n\nLicence: " + item.license,
                        urls: item.files.compactMap(Acknowledgement.url(forFile:)),
                        missing: item.files.filter { Acknowledgement.url(forFile: $0) == nil })
    }
}

struct LicenseTextView: View {
    let title: String
    var header: String?
    let urls: [URL]
    var missing: [String] = []
    @State private var pieces: [String] = []

    var body: some View {
        ScrollView {
            LazyVStack(alignment: .leading, spacing: 16) {
                if let header { Text(header) }
                // In pieces: one Text can't show the several thousand lines of the longest file.
                ForEach(pieces.indices, id: \.self) { i in
                    Text(pieces[i])
                        .font(.system(size: 10, design: .monospaced))
                        .textSelection(.enabled)
                }
                if !missing.isEmpty {
                    Text("Not in this build: " + missing.map { $0 + ".txt" }.joined(separator: ", ")
                         + " (the Wine runtime isn't staged).")
                        .font(.footnote).foregroundStyle(.secondary)
                }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding()
        }
        .navigationTitle(title)
        .navigationBarTitleDisplayMode(.inline)
        .onAppear { if pieces.isEmpty { pieces = urls.flatMap(Self.pieces(of:)) } }
    }

    /// The file's text, about 100 lines at a time, cut at empty lines.
    private static func pieces(of url: URL) -> [String] {
        let text = (try? String(contentsOf: url, encoding: .utf8)) ?? (try? String(contentsOf: url, encoding: .isoLatin1)) ?? ""
        var pieces: [String] = [], piece: [Substring] = []
        for line in text.split(separator: "\n", omittingEmptySubsequences: false) {
            if line.allSatisfy(\.isWhitespace), piece.count >= 100 {
                pieces.append(piece.joined(separator: "\n"))
                piece = []
            } else { piece.append(line) }
        }
        return pieces + [piece.joined(separator: "\n")]
    }
}
