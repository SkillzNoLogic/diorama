// Host test for the app's import / zip / run-record logic. Built and run by run.sh:
//   app-flow-test <work dir with zips/> <repo root>
import Foundation

let work = URL(fileURLWithPath: CommandLine.arguments[1], isDirectory: true)
let repo = URL(fileURLWithPath: CommandLine.arguments[2], isDirectory: true)
let zips = work.appendingPathComponent("zips")
let fm = FileManager.default

var passed = 0
var failed = 0
var skippedGroups: [String] = []

func check(_ ok: Bool, _ what: String, file: StaticString = #file, line: UInt = #line) {
    if ok { passed += 1 } else { failed += 1; print("FAIL line \(line): \(what)") }
}

func group(_ name: String, _ body: () throws -> Void) {
    do { try body() } catch { failed += 1; print("FAIL [\(name)] threw: \(error.localizedDescription)") }
}

/// A fresh bottle folder with an empty drive_c.
func makeLayout(_ name: String) -> BottleLayout {
    let folder = work.appendingPathComponent("bottles/\(name)-\(UUID().uuidString.prefix(6))", isDirectory: true)
    let layout = BottleLayout(folder: folder)
    try! fm.createDirectory(at: layout.driveC, withIntermediateDirectories: true)
    return layout
}

/// Relative path -> size for every regular file under `root`; folders end in "/".
func tree(_ root: URL) -> [String: Int] {
    var out: [String: Int] = [:]
    for rel in (try? fm.subpathsOfDirectory(atPath: root.path)) ?? [] {
        let attributes = try? fm.attributesOfItem(atPath: root.appendingPathComponent(rel).path)
        if attributes?[.type] as? FileAttributeType == .typeDirectory { out[rel + "/"] = 0 }
        else { out[rel] = (attributes?[.size] as? NSNumber)?.intValue ?? -1 }
    }
    return out
}

func sameContents(_ a: URL, _ b: URL) -> [String] {
    let ta = tree(a), tb = tree(b)
    var problems: [String] = []
    for key in Set(ta.keys).union(tb.keys).sorted() {
        if key == ".DS_Store" || key.hasSuffix("/.DS_Store") { continue }
        guard let sa = ta[key] else { problems.append("missing in first: \(key)"); continue }
        guard let sb = tb[key] else { problems.append("missing in second: \(key)"); continue }
        if key.hasSuffix("/") { continue }
        if sa != sb { problems.append("size differs: \(key) \(sa) vs \(sb)"); continue }
        if !fm.contentsEqual(atPath: a.appendingPathComponent(key).path, andPath: b.appendingPathComponent(key).path) {
            problems.append("bytes differ: \(key)")
        }
    }
    return problems
}

func text(_ url: URL) -> String? { try? String(contentsOf: url, encoding: .utf8) }

func stagingIsClean(_ layout: BottleLayout) -> Bool { !fm.fileExists(atPath: layout.importStaging.path) }

// MARK: paths, arguments, screen modes

group("paths") {
    check(WindowsPath.relative(from: "C:\\Programs\\npp\\notepad++.exe") == "Programs/npp/notepad++.exe", "C:\\ path")
    check(WindowsPath.relative(from: "c:/Programs/npp/notepad++.exe") == "Programs/npp/notepad++.exe", "c:/ path")
    check(WindowsPath.relative(from: "Programs\\npp\\notepad++.exe") == "Programs/npp/notepad++.exe", "relative backslash")
    check(WindowsPath.relative(from: "\\Programs/npp//notepad++.exe") == "Programs/npp/notepad++.exe", "leading slash, doubled")
    check(WindowsPath.relative(from: "D:\\x.exe") == nil, "other drive refused")
    check(WindowsPath.relative(from: "Programs\\..\\..\\x.exe") == nil, ".. refused")
    check(WindowsPath.relative(from: "  ") == nil, "empty refused")
    check(WindowsPath.windows(fromRelative: "Programs/npp/notepad++.exe") == "C:\\Programs\\npp\\notepad++.exe", "to Windows")
    check(WindowsPath.folder(ofRelative: "Programs/npp/notepad++.exe") == "Programs/npp", "folder of")
    check(WindowsPath.folder(ofRelative: "hello.exe") == "", "folder of root file")
    check(WindowsPath.sanitize(component: "a<b>:c") == "a_b__c", "invalid characters")
    check(WindowsPath.sanitize(component: "name. ") == "name", "trailing dot and space")
    check(WindowsPath.sanitize(component: "con") == "_con", "device name")
    check(WindowsPath.sanitize(component: "COM1.txt") == "_COM1.txt", "device name with extension")
    check(WindowsPath.sanitize(component: "...") == "Program", "only dots")
    check(WindowsPath.sanitize(component: "Notepad++ 8.7") == "Notepad++ 8.7", "ordinary name kept")
    let layout = BottleLayout(folder: URL(fileURLWithPath: "/b"))
    check(layout.unixPath(forRelative: "Programs/npp/notepad++.exe").path == "/b/prefix/drive_c/Programs/npp/notepad++.exe", "unix path")

    check(ArgumentSplitter.split("") == [], "no arguments")
    check(ArgumentSplitter.split("  a  b ") == ["a", "b"], "blanks")
    check(ArgumentSplitter.split("-multiInst \"C:\\My Docs\\a b.txt\" x") == ["-multiInst", "C:\\My Docs\\a b.txt", "x"], "quotes keep blanks and backslashes")
    check(ArgumentSplitter.split("\"\" \"say \\\"hi\\\"\"") == ["", "say \"hi\""], "empty argument and escaped quotes")

    check(ScreenMode(text: "1024x768") == .fixed(width: 1024, height: 768), "screen size")
    check(ScreenMode(text: "FIT") == .fit && ScreenMode(text: "fit-landscape") == .fitLandscape, "fit modes")
    check(ScreenMode(text: "10x10") == nil && ScreenMode(text: "1024") == nil && ScreenMode(text: "axb") == nil, "bad sizes refused")
    check(ScreenMode.fixed(width: 1280, height: 720).orientation == .landscape, "wide = landscape")
    check(ScreenMode.fixed(width: 600, height: 800).orientation == .portrait && ScreenMode.fit.orientation == nil, "tall = portrait, fit = as is")
    let d = ScreenMode.fit.desktopSize(viewWidth: 402, viewHeight: 778, scale: 1)
    check(d.width == 402 && d.height == 778, "fit = view size")
    let f = ScreenMode.fixed(width: 1024, height: 768).desktopSize(viewWidth: 402, viewHeight: 778, scale: 2)
    check(f.width == 1024 && f.height == 768, "fixed ignores the view")
}

// MARK: bottle.json compatibility

group("bottle json") {
    let old = """
    {"createdAt":"2026-12-19T10:00:00Z","id":"0E3C3E9B-6B8B-4D4E-9C55-3D5E6F1A2B3C","name":"Old","programs":[
      {"id":"1E3C3E9B-6B8B-4D4E-9C55-3D5E6F1A2B3C","name":"hello","relativePath":"Program Files/hello/hello.exe",
       "pe":{"isDotNet":false,"machine":"x64","subsystem":"gui"}}],"windowsVersion":"win10"}
    """
    let dec = JSONDecoder()
    dec.dateDecodingStrategy = .iso8601
    let bottle = try dec.decode(Bottle.self, from: Data(old.utf8))
    check(bottle.name == "Old" && bottle.screen == .fit && bottle.programs.count == 1, "old bottle.json loads")
    check(bottle.programs[0].arguments == nil && bottle.programs[0].pe?.isDLL == false, "new fields default")
    check(bottle.programs[0].windowsPath == "C:\\Program Files\\hello\\hello.exe", "program path")

    var changed = bottle
    changed.screen = .fixed(width: 1024, height: 768)
    changed.programs[0].arguments = "-x"
    let enc = JSONEncoder()
    enc.dateEncodingStrategy = .iso8601
    let again = try dec.decode(Bottle.self, from: try enc.encode(changed))
    check(again == changed, "round trip with screen and arguments")
    check(String(decoding: try enc.encode(changed), as: UTF8.self).contains("\"screen\":\"1024x768\""), "screen stored as text")
}

// MARK: zip reader

group("zip: plain") {
    let layout = makeLayout("plain")
    let r = try ProgramImporter.importItem(from: zips.appendingPathComponent("plain.zip"), into: layout)
    let root = layout.programs.appendingPathComponent("plain")
    check(r.name == "plain" && r.folderRelativePath == "Programs/plain", "name from the zip")
    check(r.fileCount == 5, "5 files, got \(r.fileCount)")
    check(text(root.appendingPathComponent("readme.txt")) == "hello\r\n", "stored entry")
    let big = try Data(contentsOf: root.appendingPathComponent("data/big.bin"))
    check(big.count == 256 * 4096 && big[1000] == UInt8(1000 % 256), "deflated entry bytes")
    check((try Data(contentsOf: root.appendingPathComponent("data/zeros.bin"))).count == 3 << 20, "3 MB of zeros (ratio 1000:1)")
    check((try Data(contentsOf: root.appendingPathComponent("empty.txt"))).isEmpty, "empty file")
    var isDir: ObjCBool = false
    check(fm.fileExists(atPath: root.appendingPathComponent("emptydir").path, isDirectory: &isDir) && isDir.boolValue, "empty folder kept")
    check(text(root.appendingPathComponent("café/日本.txt")) == "unicode", "UTF-8 names")
    check(stagingIsClean(layout), "staging removed")
    check(r.executables.isEmpty, "no programs in it")
}

group("zip: single top-level folder is dropped") {
    let layout = makeLayout("top")
    let r = try ProgramImporter.importItem(from: zips.appendingPathComponent("toplevel.zip"), into: layout)
    let root = layout.programs.appendingPathComponent("toplevel")
    check(r.fileCount == 2, "2 files")
    check(text(root.appendingPathComponent("app.txt")) == "app" && text(root.appendingPathComponent("sub/more.txt")) == "more", "contents one level up")
    check(!fm.fileExists(atPath: root.appendingPathComponent("app-1.0").path), "no app-1.0 folder")
}

group("zip: hostile names") {
    let layout = makeLayout("hostile")
    let r = try ProgramImporter.importItem(from: zips.appendingPathComponent("hostile.zip"), into: layout)
    let root = layout.programs.appendingPathComponent("hostile")
    let names = Set(tree(root).keys)
    check(names.contains("good.txt"), "good file extracted")
    check(names.contains("dir/back/slash.txt"), "backslashes are separators")
    check(names.contains("bad_name_.txt"), "invalid characters replaced: \(names.sorted())")
    check(names.contains("trail/x.txt"), "trailing dot removed from folder")
    check(names.contains("_CON.txt"), "device name defused")
    check(names.contains("absolute.txt"), "leading slash dropped, file kept inside")
    check(!names.contains { $0.contains("escape") } && !names.contains("drive.txt") && !names.contains("link"), "escapes, drive paths and links left out")
    // Nothing anywhere outside the imported folder.
    let outside = tree(layout.folder).keys.filter { !$0.hasPrefix("prefix/drive_c/Programs/hostile") && !$0.hasSuffix("/") }
    check(outside.isEmpty, "nothing written outside: \(outside)")
    check(!fm.fileExists(atPath: work.appendingPathComponent("bottles/escape.txt").path), "no escape next to the bottle")
    check(r.skipped.count == 4, "4 entries reported as skipped: \(r.skipped)")
}

group("zip: zip64, data descriptors, comment, empty") {
    var layout = makeLayout("zip64")
    _ = try ProgramImporter.importItem(from: zips.appendingPathComponent("zip64.zip"), into: layout)
    check(text(layout.programs.appendingPathComponent("zip64/first.txt")) == "zip64 one", "zip64 entry")
    check((try Data(contentsOf: layout.programs.appendingPathComponent("zip64/dir/second.bin"))).count == 150000, "zip64 second entry")

    layout = makeLayout("streamed")
    _ = try ProgramImporter.importItem(from: zips.appendingPathComponent("streamed.zip"), into: layout)
    check(text(layout.programs.appendingPathComponent("streamed/two.txt")) == "streamed two", "data descriptor entry")
    check(text(layout.programs.appendingPathComponent("streamed/s/one.txt"))?.count == 13000, "data descriptor entry 2")

    let z = try ZipReader(url: zips.appendingPathComponent("comment.zip"))
    check(z.entries.count == 1 && z.entries[0].name == "c.txt", "archive comment skipped")

    layout = makeLayout("empty")
    do {
        _ = try ProgramImporter.importItem(from: zips.appendingPathComponent("empty.zip"), into: layout)
        check(false, "empty archive should fail")
    } catch { check(error as? ImportError == .empty, "empty archive: \(error.localizedDescription)") }
    check(!fm.fileExists(atPath: layout.programs.path) && stagingIsClean(layout), "empty archive leaves nothing")
}

group("zip: bad archives fail cleanly") {
    for (name, expect) in [("badcrc.zip", "checksum"), ("truncated.zip", "zip"), ("liar.zip", "larger than"),
                           ("encrypted.zip", "password")] {
        let layout = makeLayout("bad")
        do {
            _ = try ProgramImporter.importItem(from: zips.appendingPathComponent(name), into: layout)
            check(false, "\(name) should fail")
        } catch {
            check(error.localizedDescription.localizedCaseInsensitiveContains(expect), "\(name): \(error.localizedDescription)")
        }
        check(!fm.fileExists(atPath: layout.programs.path), "\(name): C:\\Programs untouched")
        check(stagingIsClean(layout), "\(name): staging removed")
    }
    // A text file named .zip is not a zip, a folder or a program.
    let layout = makeLayout("notzip")
    do {
        _ = try ProgramImporter.importItem(from: zips.appendingPathComponent("notzip.zip"), into: layout)
        check(false, "notzip should fail")
    } catch { check(error as? ImportError == .unsupported("notzip.zip"), "not a zip: \(error.localizedDescription)") }
    do { _ = try ZipReader(url: zips.appendingPathComponent("notzip.zip")); check(false, "reader accepts text") }
    catch { check(error as? ZipReader.ZipError == .notZip, "reader says not a zip") }
    do {
        _ = try ProgramImporter.importItem(from: zips.appendingPathComponent("does-not-exist.zip"), into: layout)
        check(false, "missing source should fail")
    } catch { check(true, "missing source") }
}

// MARK: Notepad++ (the real target)

let nppZip = repo.appendingPathComponent("build/apps/npp-dl/npp.zip")
let nppTree = repo.appendingPathComponent("build/apps/npp")
if fm.fileExists(atPath: nppZip.path), fm.fileExists(atPath: nppTree.appendingPathComponent("notepad++.exe").path) {
    group("npp: zip import equals the unpacked tree") {
        let layout = makeLayout("npp-zip")
        let progress = ImportProgress()
        let start = Date()
        let r = try ProgramImporter.importItem(from: nppZip, into: layout, progress: progress)
        let seconds = Date().timeIntervalSince(start)
        let problems = sameContents(layout.programs.appendingPathComponent("npp"), nppTree)
        check(problems.isEmpty, "zip extraction differs from build/apps/npp: \(problems.prefix(8))")
        let s = progress.snapshot()
        check(s.filesDone == r.fileCount && s.bytesDone == r.byteCount && s.fraction == 1, "progress reached the end")
        print(String(format: "  npp.zip: %d files, %.1f MB in %.2f s", r.fileCount, Double(r.byteCount) / 1e6, seconds))

        check(r.executables.first?.relativePath == "Programs/npp/notepad++.exe", "notepad++.exe listed first: \(r.executables.map(\.relativePath))")
        check(r.executables.first?.suggested == true, "notepad++.exe suggested")
        check(r.executables.first?.pe == PEInfo(machine: .x64, subsystem: .gui, isDotNet: false), "x64 windowed")
        let gup = r.executables.first { $0.name == "GUP" }
        check(gup != nil && gup?.suggested == false && gup?.depth == 1, "updater found, not suggested")
        check(r.executables.allSatisfy { !$0.pe.isDLL }, "no DLLs in the list")
    }

    group("npp: folder import, collisions, replace") {
        let layout = makeLayout("npp-folder")
        let r1 = try ProgramImporter.importItem(from: nppTree, into: layout)
        check(r1.name == "npp", "folder name")
        check(sameContents(layout.programs.appendingPathComponent("npp"), nppTree).isEmpty, "folder copy equals the source")

        // The program writes into its folder; then the same folder is imported again.
        let marker = layout.programs.appendingPathComponent("npp/config.xml")
        try Data("user settings".utf8).write(to: marker)

        do {
            _ = try ProgramImporter.importItem(from: nppTree, into: layout, collision: .fail)
            check(false, "collision .fail should throw")
        } catch { check(error as? ImportError == .exists("npp"), "exists error: \(error.localizedDescription)") }
        check(text(marker) == "user settings", "existing folder untouched after a refused import")

        let r2 = try ProgramImporter.importItem(from: nppTree, into: layout, collision: .keepBoth)
        check(r2.name == "npp 2" && r2.executables.first?.relativePath == "Programs/npp 2/notepad++.exe", "keep both -> npp 2")
        check(text(marker) == "user settings", "first copy untouched")

        // Case-insensitive, as Windows sees it.
        let r3 = try ProgramImporter.importItem(from: nppTree, into: layout, name: "NPP", collision: .keepBoth)
        check(r3.name == "NPP 3", "NPP collides with npp and npp 2 -> got \(r3.name)")

        let r4 = try ProgramImporter.importItem(from: nppTree, into: layout, name: "npp", collision: .replace)
        check(r4.name == "npp" && !fm.fileExists(atPath: marker.path), "replace swaps the folder")
        check(sameContents(layout.programs.appendingPathComponent("npp"), nppTree).isEmpty, "replaced copy is complete")
        check(ProgramImporter.importedFolders(layout) == ["npp", "npp 2", "NPP 3"], "folders listed: \(ProgramImporter.importedFolders(layout))")
        check(stagingIsClean(layout), "staging removed")
    }

    group("npp: single exe import") {
        let layout = makeLayout("npp-exe")
        let r = try ProgramImporter.importItem(from: nppTree.appendingPathComponent("notepad++.exe"), into: layout)
        check(r.name == "notepad++" && r.fileCount == 1, "folder named after the exe")
        check(r.executables.map(\.relativePath) == ["Programs/notepad++/notepad++.exe"], "exe listed")
        check(r.executables[0].pe.runnability(jitAttached: true, signedCode: true) == .ready("Runs through Box64 with JIT."), "x64 + JIT: ready")
        check(r.executables[0].pe.runnability(jitAttached: false, signedCode: true).canRun, "x64 without JIT: runs (interpreter)")
        check(!r.executables[0].pe.runnability(jitAttached: false, signedCode: false).canRun, "x64 without JIT or signed code: blocked")
        // A DLL picked as if it were a program is refused before anything is copied.
        let dll = nppTree.appendingPathComponent("plugins/NppExport/NppExport.dll")
        let again = try ProgramImporter.importItem(from: dll, into: layout)
        check(again.executables.isEmpty, "a DLL has no programs to list")
    }

    group("npp: cancelled import leaves nothing") {
        let layout = makeLayout("npp-cancel")
        let progress = ImportProgress()
        progress.cancel()
        do {
            _ = try ProgramImporter.importItem(from: nppZip, into: layout, progress: progress)
            check(false, "cancelled zip import should throw")
        } catch { check(error as? ImportError == .cancelled, "zip: \(error.localizedDescription)") }
        do {
            _ = try ProgramImporter.importItem(from: nppTree, into: layout, progress: progress)
            check(false, "cancelled folder import should throw")
        } catch { check(error as? ImportError == .cancelled, "folder: \(error.localizedDescription)") }
        check(!fm.fileExists(atPath: layout.programs.path) && stagingIsClean(layout), "nothing left behind")

        // Cancel half way through the copy, from another thread.
        let p2 = ImportProgress()
        let watcher = Thread { while p2.snapshot().filesDone < 40 { usleep(200) }; p2.cancel() }
        watcher.start()
        do {
            _ = try ProgramImporter.importItem(from: nppTree, into: layout, progress: p2)
            check(false, "mid-way cancel should throw (copy finished before the cancel?)")
        } catch { check(error as? ImportError == .cancelled, "mid-way: \(error.localizedDescription)") }
        check(!fm.fileExists(atPath: layout.programs.path) && stagingIsClean(layout), "nothing left behind after a mid-way cancel")
    }
} else {
    skippedGroups.append("Notepad++ checks (build/apps/npp-dl/npp.zip or build/apps/npp missing)")
}

group("folder: links are left out, a leftover staging folder is cleaned") {
    let src = work.appendingPathComponent("src-folder/My App", isDirectory: true)
    try fm.createDirectory(at: src.appendingPathComponent("sub/empty"), withIntermediateDirectories: true)
    try Data("a".utf8).write(to: src.appendingPathComponent("a.txt"))
    try Data("b".utf8).write(to: src.appendingPathComponent("sub/b.txt"))
    try Data("x".utf8).write(to: src.appendingPathComponent(".DS_Store"))
    try fm.createSymbolicLink(at: src.appendingPathComponent("etc-link"), withDestinationURL: URL(fileURLWithPath: "/etc"))
    let layout = makeLayout("folder")
    // What an import that died with the app leaves.
    try fm.createDirectory(at: layout.importStaging.appendingPathComponent("dead/payload"), withIntermediateDirectories: true)
    ProgramImporter.cleanStaging(layout)
    check(stagingIsClean(layout), "cleanStaging")

    let r = try ProgramImporter.importItem(from: src, into: layout)
    let names = tree(layout.programs.appendingPathComponent("My App"))
    check(r.name == "My App" && r.fileCount == 2, "2 files copied")
    check(Set(names.keys) == ["a.txt", "sub/", "sub/b.txt", "sub/empty/"], "tree: \(names.keys.sorted())")
    check(r.skipped == ["etc-link (link)"], "link reported: \(r.skipped)")
}

// MARK: PE headers of the bundled test programs

let testExes = repo.appendingPathComponent("build/wine-runtime/tests")
if fm.fileExists(atPath: testExes.appendingPathComponent("hello-x86_64.exe").path) {
    group("pe") {
        let x64 = try PEInfo.read(from: testExes.appendingPathComponent("hello-x86_64.exe"))
        check(x64.machine == .x64 && x64.subsystem == .console && !x64.isDLL, "hello-x86_64: \(x64.summary)")
        let gui = try PEInfo.read(from: testExes.appendingPathComponent("wingui-x86_64.exe"))
        check(gui.machine == .x64 && gui.subsystem == .gui, "wingui-x86_64: \(gui.summary)")
        let arm = try PEInfo.read(from: testExes.appendingPathComponent("hello-aarch64.exe"))
        check(arm.machine == .arm64, "hello-aarch64: \(arm.summary)")
        check(!arm.runnability(jitAttached: false, signedCode: true).canRun, "ARM64 without JIT: blocked")
        check(arm.runnability(jitAttached: true, signedCode: true).canRun, "ARM64 with JIT: allowed")
        let ec = try PEInfo.read(from: testExes.appendingPathComponent("hello-arm64ec.exe"))
        check(ec.machine == .arm64ec || ec.machine == .x64, "hello-arm64ec: \(ec.summary)")
    }
    group("pe: system DLL") {
        let dll = repo.appendingPathComponent("build/wine-runtime/wine/lib/wine/aarch64-windows/kernel32.dll")
        if fm.fileExists(atPath: dll.path) {
            let pe = try PEInfo.read(from: dll)
            check(pe.isDLL && !pe.runnability(jitAttached: true, signedCode: true).canRun, "kernel32.dll is a DLL")
        }
    }
} else {
    skippedGroups.append("PE checks (build/wine-runtime/tests missing)")
}
group("pe: synthetic") {
    check((try? PEInfo.parse(Data("MZ".utf8))) == nil, "MZ alone is not a PE")
    var x86 = Data(count: 0x200)
    x86[0] = 0x4D; x86[1] = 0x5A; x86[0x3C] = 0x80
    x86[0x80] = 0x50; x86[0x81] = 0x45                       // PE\0\0
    x86[0x84] = 0x4C; x86[0x85] = 0x01                       // i386
    x86[0x98] = 0x0B; x86[0x99] = 0x01                       // PE32
    x86[0x98 + 68] = 2                                       // GUI
    let pe = try PEInfo.parse(x86)
    check(pe.machine == .x86 && pe.subsystem == .gui, "32-bit header")
    check(!pe.runnability(jitAttached: true, signedCode: true).canRun, "32-bit: blocked")
}

// .NET programs (docs/m4/dotnet.md): AnyCPU runs as x64 through Wine Mono, x86-only is refused.
group("pe: .NET synthetic") {
    // PE32, i386, one section .text at RVA 0x2000 / file 0x200, CLR header at RVA 0x2008
    func dotnet(flags: UInt32, magic64: Bool = false, machine: UInt16 = 0x014C) throws -> PEInfo {
        var d = Data(count: 0x400)
        func put16(_ o: Int, _ v: UInt16) { d[o] = UInt8(v & 0xff); d[o + 1] = UInt8(v >> 8) }
        func put32(_ o: Int, _ v: UInt32) { put16(o, UInt16(v & 0xffff)); put16(o + 2, UInt16(v >> 16)) }
        put16(0, 0x5A4D); put32(0x3C, 0x80); put32(0x80, 0x4550)
        let coff = 0x84, opt = 0x98
        put16(coff, machine); put16(coff + 2, 1)
        let optSize = magic64 ? 240 : 224
        put16(coff + 16, UInt16(optSize))
        put16(opt, magic64 ? 0x20B : 0x10B); put16(opt + 68, 3)
        put32(opt + (magic64 ? 108 : 92), 16)
        put32((opt + (magic64 ? 112 : 96)) + 14 * 8, 0x2008); put32((opt + (magic64 ? 112 : 96)) + 14 * 8 + 4, 72)
        let sec = opt + optSize
        put32(sec + 8, 0x1000); put32(sec + 12, 0x2000); put32(sec + 16, 0x200); put32(sec + 20, 0x200)
        put32(0x208, 72); put32(0x208 + 16, flags)
        return try PEInfo.parse(d)
    }
    let any = try dotnet(flags: 0x1)
    check(any.isDotNet && any.corFlags == 1 && any.dotNetTarget == .anyCPU && any.processMachine == .x64,
          "AnyCPU: \(any.summary)")
    check(any.runnability(jitAttached: true, signedCode: true, dotNet: true).isReady, "AnyCPU + Mono + JIT: ready")
    check(any.runnability(jitAttached: false, signedCode: true, dotNet: true).canRun, "AnyCPU + Mono, no JIT: runs (interpreter)")
    check(!any.runnability(jitAttached: true, signedCode: true, dotNet: false).canRun, "AnyCPU without Mono in the bundle: blocked")
    check(!any.runnability(jitAttached: false, signedCode: false, dotNet: true).canRun, "AnyCPU, no JIT, no signed code: blocked")
    let pref = try dotnet(flags: 0x2_0003)      // what csc writes for /platform:anycpu32bitpreferred
    check(pref.dotNetTarget == .prefers32Bit && pref.processMachine == .x86, "prefer 32-bit: a 32-bit process, as in Wine")
    check(!pref.runnability(jitAttached: true, signedCode: true, dotNet: true).canRun
          && pref.runnability(jitAttached: true, signedCode: true, dotNet: true).note.contains("prefer 32-bit"), "prefer 32-bit: blocked, says why")
    let x86 = try dotnet(flags: 0x3)
    check(x86.dotNetTarget == .x86Only && !x86.runnability(jitAttached: true, signedCode: true, dotNet: true).canRun,
          "32-bit required: blocked")
    check(x86.runnability(jitAttached: true, signedCode: true, dotNet: true).note.contains("32-bit .NET"), "32-bit .NET: says why")
    let mixed = try dotnet(flags: 0x0)
    check(mixed.dotNetTarget == .x86Only, "PE32 .NET with native code (not IL only): treated as 32-bit")
    let x64 = try dotnet(flags: 0x1, magic64: true, machine: 0x8664)
    check(x64.dotNetTarget == .native && x64.processMachine == .x64
          && x64.runnability(jitAttached: true, signedCode: true, dotNet: true).isReady, "x64 .NET + Mono + JIT: ready")
    let arm = try dotnet(flags: 0x1, magic64: true, machine: 0xAA64)
    check(!arm.runnability(jitAttached: true, signedCode: true, dotNet: true).canRun, "ARM64 .NET: blocked (Mono is x64)")
    // records saved by an older WiniOS have no corFlags
    let old = try JSONDecoder().decode(PEInfo.self, from: Data(#"{"machine":"x86","subsystem":"console","isDotNet":true}"#.utf8))
    check(old.corFlags == nil && old.dotNetTarget == .unknown32 && !old.runnability(jitAttached: true, signedCode: true, dotNet: true).canRun,
          "old record of a 32-bit .NET program: blocked, asks to add it again")
    let round = try JSONDecoder().decode(PEInfo.self, from: try JSONEncoder().encode(any))
    check(round == any, "corFlags survive the bottle file")
    let native = PEInfo(machine: .x64, subsystem: .gui, isDotNet: false)
    check(native.runnability(jitAttached: true, signedCode: true, dotNet: false) == native.runnability(jitAttached: true, signedCode: true),
          "the .NET rule changes nothing for other programs")
}
let dotnetExes = repo.appendingPathComponent("tests/pe-dotnet/build")
if fm.fileExists(atPath: dotnetExes.appendingPathComponent("dnhello-anycpu.exe").path) {
    group("pe: .NET test programs") {
        func pe(_ n: String) throws -> PEInfo { try PEInfo.read(from: dotnetExes.appendingPathComponent(n)) }
        let x64 = try pe("dnhello-x64.exe"), any = try pe("dnhello-anycpu.exe"), arm = try pe("dnhello-arm64.exe")
        check(x64.machine == .x64 && x64.dotNetTarget == .native, "dnhello-x64: \(x64.summary)")
        check(any.machine == .x86 && any.dotNetTarget == .anyCPU, "dnhello-anycpu: \(any.summary)")
        check(arm.machine == .arm64 && !arm.runnability(jitAttached: true, signedCode: true, dotNet: true).canRun, "dnhello-arm64: \(arm.summary)")
        if fm.fileExists(atPath: dotnetExes.appendingPathComponent("dnhello-x86.exe").path) {
            let x86 = try pe("dnhello-x86.exe"), pref = try pe("dnhello-anycpu32.exe")
            check(x86.dotNetTarget == .x86Only, "dnhello-x86: \(x86.summary)")
            check(pref.dotNetTarget == .prefers32Bit && !pref.runnability(jitAttached: true, signedCode: true, dotNet: true).canRun,
                  "dnhello-anycpu32: \(pref.summary)")
        }
        let gui = try pe("dnforms-anycpu.exe")
        check(gui.subsystem == .gui && gui.processMachine == .x64, "dnforms-anycpu: \(gui.summary)")
    }
} else {
    skippedGroups.append(".NET test programs (tests/pe-dotnet/build.sh not run)")
}

// MARK: run records

group("run record") {
    let t0 = Date(timeIntervalSince1970: 1_800_000_000)
    let base = RunRecord(bottleID: UUID(), bottleName: "Test", programName: "notepad++",
                         programPath: "C:\\Programs\\npp\\notepad++.exe", startedAt: t0, logFile: "run-1.log")
    func ev(_ name: RunEvent.Name, _ dt: Double, _ text: String = "") -> RunEvent {
        RunEvent(name: name, time: t0.addingTimeInterval(dt), text: text)
    }
    func outcome(_ events: [RunEvent], log: String = "") -> RunRecord { RunResolver.resolve(base, events: events, logTail: log) }

    var r = outcome([ev(.start, 0), ev(.launched, 1.5), ev(.alive, 6), ev(.alive, 11), ev(.exit, 12.5)])
    check(r.outcome == .exited && r.duration == 12.5 && r.succeeded, "exit -> ended normally after 12.5 s")

    r = outcome([ev(.start, 0), ev(.launched, 1), ev(.exit, 2)],
                log: "0024:err:module:import_dll Library MSVCP140.dll (which is needed by L\"C:\\\\x.exe\") not found\n[winios   2.000s] exit() called\n")
    check(r.outcome == .exitedWithError && r.detail?.contains("MSVCP140.dll") == true, "exit after a loader error")

    r = outcome([ev(.start, 0), ev(.alive, 5), ev(.userEnd, 7), ev(.exit, 7.1)], log: "wine: Unhandled page fault\n")
    check(r.outcome == .endedByUser && r.detail == nil, "user ended (wins over the log)")

    r = outcome([ev(.start, 0), ev(.alive, 5), ev(.userEnd, 7)])
    check(r.outcome == .endedByUser && r.duration == 7, "user ended, exit handler never ran")

    r = outcome([ev(.start, 0), ev(.alive, 5), ev(.background, 8), ev(.terminate, 9)])
    check(r.outcome == .appClosed, "terminate notice")

    r = outcome([ev(.start, 0), ev(.alive, 5), ev(.background, 8)])
    check(r.outcome == .killedInBackground && r.duration == 8, "gone in the background")

    r = outcome([ev(.start, 0), ev(.background, 3), ev(.foreground, 20), ev(.alive, 25), ev(.memoryWarning, 40), ev(.alive, 45)])
    check(r.outcome == .stopped && r.detail?.contains("low memory") == true && r.duration == 45, "gone in front after a memory warning")

    r = outcome([ev(.start, 0), ev(.alive, 5)], log: "wine: Unhandled page fault on read access to 0000000000000000 at address 00006FFFFF4C1234\n")
    check(r.outcome == .stopped && r.detail?.contains("Unhandled page fault") == true, "gone in front, log explains")

    r = outcome([])
    check(r.outcome == .stopped && r.duration == 0, "no events at all")

    r = outcome([ev(.start, 0), ev(.launchFailed, 0.4, "the Wine runtime is not bundled")])
    check(r.outcome == .launchFailed && r.detail == "the Wine runtime is not bundled", "launch failure keeps its message")

    var done = base
    done.outcome = .exited
    done.endedAt = t0.addingTimeInterval(3)
    check(RunResolver.resolve(done, events: [ev(.userEnd, 9)], logTail: "") == done, "a resolved record is not changed")

    // Events file: whole lines only, unknown names ignored.
    let fileText = ev(.start, 0).line + ev(.launchFailed, 1, "two words\nsecond line").line + "bogus 12\nalive 18000"
        + "\nexit 1800000012.250\nalive"
    let parsed = RunEvent.parse(fileText)
    check(parsed.map(\.name) == [.start, .launchFailed, .alive, .exit], "parsed: \(parsed.map(\.name))")
    check(parsed[1].text == "two words second line", "text survives, newlines flattened")
    check(abs(parsed[3].time.timeIntervalSince(t0) - 12.25) < 0.001, "times in milliseconds")

    // JSON round trip.
    let url = work.appendingPathComponent("last-run.json")
    var full = outcome([ev(.start, 0), ev(.exit, 61)])
    full.arguments = ["-multiInst", "a b"]
    try full.save(to: url)
    check(RunRecord.load(from: url) == full, "record round trip")
    check(RunRecord.load(from: work.appendingPathComponent("missing.json")) == nil, "missing record")
    try Data("{not json".utf8).write(to: url)
    check(RunRecord.load(from: url) == nil, "damaged record is ignored")

    check(RunResolver.formatDuration(12.4) == "12 s" && RunResolver.formatDuration(125) == "2 min 5 s"
        && RunResolver.formatDuration(3725) == "1 h 2 min", "durations")

    // Log tail: whole lines, from the end.
    let log = work.appendingPathComponent("tail.log")
    try Data((1...5000).map { "line \($0)" }.joined(separator: "\n").utf8).write(to: log)
    let tail = RunResolver.tail(of: log, maxBytes: 200)
    check(tail.hasSuffix("line 5000") && tail.hasPrefix("line 49") && !tail.contains("ine 49\nl") || tail.split(separator: "\n").allSatisfy { $0.hasPrefix("line ") }, "tail is whole lines")
    check(RunResolver.lastLines(tail, count: 3).split(separator: "\n").count <= 4, "last lines")
    check(RunResolver.tail(of: work.appendingPathComponent("nope.log")).isEmpty, "missing log")
}

group("end screen: policy and record") {
    check(EndScreenPolicy.staysUp(requested: true, launchArguments: ["WiniOS"]), "a run from the UI stays up")
    check(!EndScreenPolicy.staysUp(requested: false, launchArguments: ["WiniOS", "-selftest", "-run-bottle=npp"]), "a scripted run ends with the program")
    check(EndScreenPolicy.staysUp(requested: false, launchArguments: ["WiniOS", "-run-bottle=npp", "-run-stay"]), "-run-stay")
    check(!EndScreenPolicy.staysUp(requested: false, launchArguments: ["WiniOS", "-run-stay=1", "-run-stays", "run-stay"]), "only the exact argument")
    check(EndScreenPolicy.title(programName: "notepad++") == "notepad++ closed", "title with the program's name")
    check(EndScreenPolicy.title(programName: nil) == "The Windows program closed" && EndScreenPolicy.title(programName: "  ") == "The Windows program closed", "title without a name")

    // What the app writes down while the end screen is up, and what the next start makes of
    // it if the record was not completed in time (RunTracker.programEnded does the same
    // resolution at once).
    let start = Date(timeIntervalSince1970: 1_800_000_000)
    let record = RunRecord(bottleID: UUID(), bottleName: "npp", programName: "notepad++", programPath: "C:\\Programs\\npp\\notepad++.exe")
    func event(_ name: RunEvent.Name, _ t: Double, _ text: String = "") -> RunEvent { RunEvent(name: name, time: start.addingTimeInterval(t), text: text) }
    func outcome(_ events: [RunEvent], log: String = "") -> RunRecord.Outcome? {
        var r = record
        r.startedAt = start
        return RunResolver.resolve(r, events: events, logTail: log).outcome
    }
    let ran = [event(.start, 0), event(.launched, 2), event(.alive, 5), event(.alive, 10), event(.exit, 12)]
    check(outcome(ran) == .exited, "closed: finished")
    check(outcome(ran + [event(.terminate, 40)]) == .exited, "swiped away from the end screen: still finished")
    check(outcome(ran + [event(.background, 20)]) == .exited, "killed in the background on the end screen: still finished")
    check(outcome(ran + [event(.background, 20), event(.foreground, 90), event(.memoryWarning, 95)]) == .exited, "back from the background: still finished")
    check(outcome(ran, log: "0024:err:seh:NtRaiseException Unhandled exception code c0000005") == .exitedWithError, "ended with an error in the log")
    check(outcome([event(.start, 0), event(.launched, 2), event(.alive, 5)]) == .stopped, "no exit noted: stopped unexpectedly, as before")
    check(outcome([event(.start, 0), event(.launched, 2), event(.userEnd, 9), event(.exit, 9)]) == .endedByUser, "End Session is still the user's doing")
    var r = record
    r.startedAt = start
    let resolved = RunResolver.resolve(r, events: ran + [event(.terminate, 40)], logTail: "")
    check(resolved.outcome == .exited && resolved.endedAt != nil, "resolved with an end time")
    // Completed at once: the end is the exit, not what came later.
    let atOnce = RunResolver.resolve(r, events: ran, logTail: "")
    check(atOnce.duration.map { Int($0.rounded()) } == 12, "duration up to the exit when completed at once")
    check(RunResolver.resolve(atOnce, events: ran + [event(.terminate, 400)], logTail: "").duration == atOnce.duration, "a completed record is not resolved again")
}

group("end screen: crash") {
    check(EndScreenPolicy.title(programName: "crash-x86_64", crashed: true) == "crash-x86_64 stopped"
        && EndScreenPolicy.title(programName: nil, crashed: true) == "The Windows program stopped"
        && EndScreenPolicy.title(programName: "notepad++", crashed: false) == "notepad++ closed", "titles")
    check(ProgramCrash.code(0xC0000005) == "0xc0000005" && ProgramCrash.code(3) == "0x00000003", "status as text")
    check(ProgramCrash.reason(status: 0xC0000005) == "It tried to use memory it does not own (access violation).", "access violation")
    check(ProgramCrash.reason(status: 0xC00000FD).contains("stack overflow") && ProgramCrash.reason(status: 0xC0000094).contains("divided by zero")
        && ProgramCrash.reason(status: 0xC000001D).contains("illegal instruction")
        && ProgramCrash.reason(status: 0xC0000409) == "The program ended itself after detecting a fault.", "other known statuses")
    check(ProgramCrash.reason(status: 0x40000015) == "The program called abort." && ProgramCrash.reason(status: 3) == "The program called abort.", "abort")
    check(ProgramCrash.reason(status: 0xC0000135) == "Windows error 0xc0000135." && ProgramCrash.reason(status: 1) == "Windows error 0x00000001.", "anything else by its code")
    check(ProgramCrash.detail(status: 0xC0000005, logErrorLine: nil) == "It tried to use memory it does not own (access violation). (0xc0000005)", "detail has the code")
    check(ProgramCrash.detail(status: 0xC0000135, logErrorLine: nil) == "Windows error 0xc0000135.", "the code is not said twice")
    check(ProgramCrash.detail(status: 0xC0000005, logErrorLine: "0024:err:seh:x Unhandled exception").hasSuffix("(0xc0000005)\n0024:err:seh:x Unhandled exception"), "detail keeps Wine's line")
    for status in [0xC0000005, 0xC00000FD, 3, 0x40000015, 0xFFFFFFFF, 0] as [UInt32] {
        check(ProgramCrash.status(fromEventText: ProgramCrash.eventText(status: status)) == status, "event text round trip \(ProgramCrash.code(status))")
    }
    check(ProgramCrash.status(fromEventText: "") == nil && ProgramCrash.status(fromEventText: "abnormal") == nil
        && ProgramCrash.status(fromEventText: "abnormal c0000005") == nil && ProgramCrash.status(fromEventText: "abnormal 0xzz") == nil
        && ProgramCrash.status(fromEventText: "normal 0x5") == nil, "other event texts are not crashes")

    let start = Date(timeIntervalSince1970: 1_800_000_000)
    var record = RunRecord(bottleID: UUID(), bottleName: "Debug", programName: "crash-x86_64", programPath: "C:\\crash-x86_64.exe")
    record.startedAt = start
    func event(_ name: RunEvent.Name, _ t: Double, _ text: String = "") -> RunEvent { RunEvent(name: name, time: start.addingTimeInterval(t), text: text) }
    let crash = event(.exit, 7, ProgramCrash.eventText(status: 0xC0000005))
    // The line survives the events file.
    check(RunEvent.parse(crash.line).first?.text == "abnormal 0xc0000005", "the status survives the events file")
    let ran = [event(.start, 0), event(.launched, 2), event(.alive, 5)]
    var r = RunResolver.resolve(record, events: ran + [crash], logTail: "")
    check(r.outcome == .crashed && r.detail == "It tried to use memory it does not own (access violation). (0xc0000005)"
        && r.duration.map { Int($0.rounded()) } == 7, "a crash that was seen: outcome, reason, duration")
    check(r.outcomeTitle == "Crashed" && !r.succeeded, "the bottle page says Crashed")
    r = RunResolver.resolve(record, events: ran + [crash, event(.terminate, 30)], logTail: "")
    check(r.outcome == .crashed, "swiped away from the end screen: still crashed")
    r = RunResolver.resolve(record, events: ran + [crash, event(.exit, 7.1)], logTail: "")
    check(r.outcome == .crashed, "a plain exit note after it doesn't hide the crash")
    r = RunResolver.resolve(record, events: ran + [crash], logTail: "a\n0024:err:seh:NtRaiseException Unhandled exception code c0000005 flags 0\nb")
    check(r.outcome == .crashed && (r.detail ?? "").contains("(0xc0000005)\n0024:err:seh") , "with Wine's line from the log")
    r = RunResolver.resolve(record, events: ran + [event(.exit, 7)], logTail: "")
    check(r.outcome == .exited, "a normal exit is still a normal exit")
    r = RunResolver.resolve(record, events: ran, logTail: "")
    check(r.outcome == .stopped, "no note at all: stopped unexpectedly, as before")
    r = RunResolver.resolve(record, events: ran + [event(.userEnd, 6), crash], logTail: "")
    check(r.outcome == .endedByUser, "End Session wins")
    // The record with the new outcome is stored and read back.
    var saved = RunResolver.resolve(record, events: ran + [crash], logTail: "")
    saved.seen = true
    let url = work.appendingPathComponent("crashed-run.json")
    try saved.save(to: url)
    check(RunRecord.load(from: url) == saved, "a crashed record is saved and loaded")
}

group("included programs") {
    let bundle: Set<String> = ["notepad.exe", "winemine.exe", "clock.exe", "kernel32.dll", "winver.exe", "cmd.exe"]
    func has(_ file: String) -> Bool { bundle.contains(file) }

    // The rule: in C:\windows\system32, and the bundle has a module of that name.
    check(IncludedProgram.isWineOwn(relativePath: "windows/system32/winemine.exe", bundleHas: has), "an accessory")
    check(IncludedProgram.isWineOwn(relativePath: "Windows/System32/WineMine.EXE", bundleHas: has)
        && IncludedProgram.isWineOwn(relativePath: "windows\\system32\\notepad.exe", bundleHas: has), "any case, either slash")
    check(IncludedProgram.isWineOwn(relativePath: "windows/system32/winver.exe", bundleHas: has)
        && IncludedProgram.isWineOwn(relativePath: "windows/system32/cmd.exe", bundleHas: has), "also one that is not in the table")
    check(!IncludedProgram.isWineOwn(relativePath: "windows/system32/wordpad.exe", bundleHas: has), "not in this bundle")
    check(!IncludedProgram.isWineOwn(relativePath: "Programs/npp/notepad.exe", bundleHas: has)
        && !IncludedProgram.isWineOwn(relativePath: "windows/notepad.exe", bundleHas: has)
        && !IncludedProgram.isWineOwn(relativePath: "windows/system32/sub/notepad.exe", bundleHas: has)
        && !IncludedProgram.isWineOwn(relativePath: "windows/syswow64/notepad.exe", bundleHas: has)
        && !IncludedProgram.isWineOwn(relativePath: "notepad.exe", bundleHas: has)
        && !IncludedProgram.isWineOwn(relativePath: "windows/system32", bundleHas: has)
        && !IncludedProgram.isWineOwn(relativePath: "", bundleHas: has), "an imported program of the same name is not Wine's own")
    var asked: [String] = []
    _ = IncludedProgram.isWineOwn(relativePath: "WINDOWS/SYSTEM32/Clock.Exe", bundleHas: { asked.append($0); return true })
    check(asked == ["clock.exe"], "the bundle is asked with the lowercased file name")
    // A path as -run-exe gives it.
    check(WindowsPath.relative(from: "C:\\windows\\system32\\winemine.exe").map { IncludedProgram.isWineOwn(relativePath: $0, bundleHas: has) } == true, "from a Windows path")

    // What that does to "can it run": ARM64 without JIT.
    func arm64(_ wineOwn: Bool, jit: Bool, signed: Bool) -> Runnability {
        let pe = PEInfo(machine: .arm64, subsystem: .gui, isDotNet: false)
        return pe.runnability(jitAttached: jit, signedCode: signed, wineOwn: wineOwn)
    }
    check(arm64(true, jit: false, signed: true).isReady && arm64(true, jit: true, signed: true).isReady && arm64(true, jit: true, signed: false).isReady, "Wine's own ARM64: runs without JIT")
    check(!arm64(true, jit: false, signed: false).canRun, "but not without signed code and without JIT")
    check(!arm64(false, jit: false, signed: true).canRun && arm64(false, jit: false, signed: true).note.contains("need JIT"), "an imported ARM64 program still needs JIT")
    check(arm64(false, jit: true, signed: true).canRun && !arm64(false, jit: true, signed: true).isReady, "and keeps its caveat with JIT")
    let x64 = PEInfo(machine: .x64, subsystem: .gui, isDotNet: false)
    check(x64.runnability(jitAttached: false, signedCode: true, wineOwn: true) == x64.runnability(jitAttached: false, signedCode: true), "the rule changes nothing for x64")

    // The table.
    let files = IncludedProgram.all.map(\.file)
    check(files == ["notepad.exe", "wordpad.exe", "winemine.exe", "winefile.exe", "regedit.exe", "taskmgr.exe", "winecfg.exe", "clock.exe", "control.exe"], "the nine programs, in order")
    check(!files.contains("winver.exe") && Set(files).count == files.count && files.allSatisfy { $0 == $0.lowercased() && $0.hasSuffix(".exe") }, "no winver, lowercase names")
    check(IncludedProgram.all.allSatisfy { !$0.name.isEmpty && !$0.summary.isEmpty && !$0.summary.contains("\n") }, "names and one-line descriptions")
    check(IncludedProgram.entry(forRelativePath: "windows/system32/winemine.exe")?.name == "Minesweeper"
        && IncludedProgram.entry(forRelativePath: "Windows\\System32\\NOTEPAD.EXE")?.name == "Notepad"
        && IncludedProgram.entry(forRelativePath: "windows/system32/winver.exe") == nil
        && IncludedProgram.entry(forRelativePath: "Programs/winemine.exe") == nil, "entry by path")
    check(IncludedProgram.all.first { $0.file == "winemine.exe" }?.relativePath == "windows/system32/winemine.exe"
        && WindowsPath.windows(fromRelative: "windows/system32/winemine.exe") == "C:\\windows\\system32\\winemine.exe", "paths")
    check(IncludedProgram.available(bundleHas: has).map(\.name) == ["Notepad", "Minesweeper", "Clock"], "only what the bundle has, in the table's order")
    check(IncludedProgram.available(bundleHas: { _ in false }).isEmpty, "a bundle without them: no section")

    // Display: Minesweeper one Windows pixel per point at 96 DPI, the others automatic.
    func display(_ path: String, _ scale: Double = 0, _ dpi: Int = 0) -> String {
        let d = IncludedProgram.display(forRelativePath: path, scale: scale, dpi: dpi)
        return "\(d.scale) \(d.dpi)"
    }
    check(display("windows/system32/winemine.exe") == "1.0 96", "Minesweeper's own display")
    check(display("windows/system32/notepad.exe") == "0.0 0" && display("Programs/npp/notepad++.exe") == "0.0 0", "automatic for the others")
    check(display("windows/system32/winemine.exe", 2) == "2.0 0" && display("windows/system32/winemine.exe", 0, 144) == "0.0 144"
        && display("windows/system32/winemine.exe", 3, 192) == "3.0 192", "-wine-scale / -wine-dpi win")
    check(IncludedProgram.all.filter { $0.scale != 0 || $0.dpi != 0 }.map(\.file) == ["winemine.exe"], "only Minesweeper has an override")
}

group("Windows version in user.reg") {
    check(WindowsVersion.win11.wineName == "win11" && WindowsVersion.win10.wineName == nil && WindowsVersion.win7.wineName == "win7"
        && WindowsVersion.winxp.wineName == "winxp64", "Wine's names (64-bit XP, no value for the default)")

    let head = "WINE REGISTRY Version 2\n;; All keys relative to REGISTRY\\\\User\\\\S-1-5-21-0-0-0-1000\n\n#arch=win64\n\n"
    let before = "[Software\\\\Wine\\\\DllOverrides] 1797752452\n#time=1dc8a1b2c3d4e5f\n\"version\"=\"native\"\n\"*d3d9\"=\"builtin\"\n\n"
    let after = "[Software\\\\Wine\\\\Fonts] 1797752455\n\"Version\"=\"look-alike\"\n\n[Volatile Environment] 1797752454\n\"USERPROFILE\"=\"C:\\\\users\\\\winios\"\n\n"
    func set(_ text: String, _ version: String?) -> WineRegistryText.Change { WineRegistryText.setWineVersion(in: text, to: version, now: 1_800_000_000) }
    func text(_ change: WineRegistryText.Change) -> String? {
        switch change {
        case .unchanged: nil
        case .written(let t), .removed(let t): t
        }
    }
    func isWritten(_ c: WineRegistryText.Change) -> Bool { if case .written = c { return true }; return false }
    func isRemoved(_ c: WineRegistryText.Change) -> Bool { if case .removed = c { return true }; return false }

    // The key is missing (as in the bundled template): appended at the end, a blank line before it.
    let missing = head + before + after
    var c = set(missing, "win7")
    check(isWritten(c) && text(c) == missing + "[Software\\\\Wine] 1800000000\n\"Version\"=\"win7\"\n\n", "missing key: appended with header time and blank lines")
    check(text(c)?.hasPrefix(missing) == true, "everything before it is untouched, look-alike keys included")
    check(set(text(c)!, "win7") == .unchanged, "a second run changes nothing")
    check(set(missing, nil) == .unchanged, "missing key and the default: nothing to do")
    check(text(set(head + "[A] 1\n\"x\"=\"y\"", "win11")) == head + "[A] 1\n\"x\"=\"y\"\n\n[Software\\\\Wine] 1800000000\n\"Version\"=\"win11\"\n\n", "a file without a final line end")
    check(text(set(head + "[A] 1\n\"x\"=\"y\"\n\n\n\n", "win11")) == head + "[A] 1\n\"x\"=\"y\"\n\n[Software\\\\Wine] 1800000000\n\"Version\"=\"win11\"\n\n", "extra blank lines at the end become one")

    // The key is there without the value.
    let key = "[Software\\\\Wine] 1797752454\n#time=1dc8a1b2c3d4e5f\n\"Other\"=\"1\"\n\n"
    c = set(head + before + key + after, "win7")
    check(text(c) == head + before + "[Software\\\\Wine] 1797752454\n#time=1dc8a1b2c3d4e5f\n\"Version\"=\"win7\"\n\"Other\"=\"1\"\n\n" + after, "key without the value: inserted after the #time line")
    check(set(head + before + key + after, nil) == .unchanged, "key without the value and the default: nothing to do")
    check(text(set(head + "[Software\\\\Wine] 5\n\n" + after, "win7")) == head + "[Software\\\\Wine] 5\n\"Version\"=\"win7\"\n\n" + after, "an empty key")

    // The value is there with another version.
    let with10 = head + before + "[Software\\\\Wine] 1797752454\n#time=1dc8a1b2c3d4e5f\n\"Other\"=\"1\"\n\"Version\"=\"win81\"\n\"Zed\"=dword:00000001\n\n" + after
    c = set(with10, "winxp64")
    check(isWritten(c) && text(c) == with10.replacingOccurrences(of: "\"Version\"=\"win81\"", with: "\"Version\"=\"winxp64\""), "another version: only that line changes")
    check(set(text(c)!, "winxp64") == .unchanged, "then it is already set")
    // Different case of the key and of the value name.
    let odd = head + before + "[SOFTWARE\\\\wine] 1797752454\n\"VERSION\"=\"win81\"\n\n" + after
    c = set(odd, "win7")
    check(text(c) == head + before + "[SOFTWARE\\\\wine] 1797752454\n\"Version\"=\"win7\"\n\n" + after, "key and value name in another case")
    check(set(head + "[software\\\\WINE] 1\n\"version\"=\"win7\"\n\n", "win7") == .unchanged, "same value under another case: already set")

    // Windows 10 is the default: the value goes.
    c = set(with10, nil)
    check(isRemoved(c) && text(c) == with10.replacingOccurrences(of: "\"Version\"=\"win81\"\n", with: ""), "win10: the value is removed, the rest stays")
    check(set(text(c)!, nil) == .unchanged, "and then nothing is left to do")

    // The key is the last section, without a blank line (or any line end) after it.
    check(text(set(head + before + "[Software\\\\Wine] 7\n\"Version\"=\"win10\"", "win7")) == head + before + "[Software\\\\Wine] 7\n\"Version\"=\"win7\"", "last section, value on the last line")
    check(text(set(head + before + "[Software\\\\Wine] 7", "win7")) == head + before + "[Software\\\\Wine] 7\n\"Version\"=\"win7\"\n", "last section is only its header, no line end")
    check(text(set(head + before + "[Software\\\\Wine] 7\n\"A\"=\"1\"\n", "win7")) == head + before + "[Software\\\\Wine] 7\n\"Version\"=\"win7\"\n\"A\"=\"1\"\n", "last section without a blank line")
    check(text(set(head + before + "[Software\\\\Wine] 7\n\"Version\"=\"win7\"", nil)) == head + before + "[Software\\\\Wine] 7", "removal on the last line")

    // Look-alike keys before and after are different keys.
    let lookalikes = head + before + "[Software\\\\Wine] 3\n\n" + after + "[Software\\\\Wineish] 1\n\"Version\"=\"x\"\n\n[Software\\\\Win] 1\n\"Version\"=\"y\"\n\n"
    c = set(lookalikes, "win7")
    check(text(c) == lookalikes.replacingOccurrences(of: "[Software\\\\Wine] 3\n", with: "[Software\\\\Wine] 3\n\"Version\"=\"win7\"\n"), "subkeys and similar names keep their own Version values")
    check(set(head + before + after + "[Software\\\\Wineish] 1\n\"Version\"=\"x\"\n\n", nil) == .unchanged, "the default never touches them either")

    // Other bytes: CRLF lines stay CRLF, escaped and odd characters stay.
    let crlf = "[Software\\\\Wine] 1\r\n\"Version\"=\"win81\"\r\n\"N\"=\"caf\\xe9 \u{e9}\u{ff}\"\r\n\r\n"
    check(text(set(crlf, "win7")) == crlf.replacingOccurrences(of: "win81", with: "win7"), "a CRLF file keeps its line ends and its other bytes")
    // A value twice (not written by Wine): one line is left.
    check(text(set("[Software\\\\Wine] 1\n\"Version\"=\"a\"\n\"version\"=\"b\"\n\n", "win7")) == "[Software\\\\Wine] 1\n\"Version\"=\"win7\"\n\n", "a doubled value becomes one")

    // Latin-1 as the carrier: any bytes go through unchanged (what WindowsVersionSetting does).
    let bytes = Data((0...255).map { UInt8($0) }.filter { $0 != 10 && $0 != 13 }) + Data("\n[Software\\\\Wine] 1\n\"Version\"=\"a\"\n\n".utf8)
    let carried = String(data: bytes, encoding: .isoLatin1)!
    let edited = text(set(carried, "win7"))!.data(using: .isoLatin1)!
    check(edited.prefix(254) == bytes.prefix(254) && edited.count == bytes.count + 3, "every byte outside the line survives")

    // The bundled template, when it has been staged.
    let template = repo.appendingPathComponent("build/wine-runtime/prefix-template/user.reg")
    if let data = try? Data(contentsOf: template), let original = String(data: data, encoding: .isoLatin1) {
        let c = set(original, "win7")
        check(isWritten(c) && text(c)!.hasPrefix(original.trimmingCharacters(in: .newlines)) && text(c)!.hasSuffix("\n\"Version\"=\"win7\"\n\n"), "the real template: appended")
        check(set(text(c)!, "win7") == .unchanged && isRemoved(set(text(c)!, nil)), "the real template: stable, and removable")
    } else {
        skippedGroups.append("Windows version on the bundled template (no build/wine-runtime)")
    }
}

// MARK: on-screen keyboard (Models/KeyboardInput.swift)

group("keyboard: US layout") {
    func key(_ c: Character) -> String {
        guard let k = USKeyboard.key(for: c) else { return "none" }
        return String(format: "%02x%@", k.scan, k.shift ? "+shift" : "")
    }
    check(key("a") == "1e" && key("s") == "1f" && key("z") == "2c" && key("q") == "10" && key("m") == "32", "letters")
    check(key("A") == "1e+shift" && key("S") == "1f+shift" && key("P") == "19+shift", "capitals need Shift")
    check(key("1") == "02" && key("0") == "0b" && key("9") == "0a", "digits")
    check(key("!") == "02+shift" && key("@") == "03+shift" && key(")") == "0b+shift" && key("(") == "0a+shift", "shifted digits")
    check(key("-") == "0c" && key("_") == "0c+shift" && key("=") == "0d" && key("+") == "0d+shift", "minus, equals")
    check(key("[") == "1a" && key("{") == "1a+shift" && key("]") == "1b" && key("}") == "1b+shift", "brackets")
    check(key(";") == "27" && key(":") == "27+shift" && key("'") == "28" && key("\"") == "28+shift", "semicolon, quote")
    check(key("`") == "29" && key("~") == "29+shift" && key("\\") == "2b" && key("|") == "2b+shift", "backtick, backslash")
    check(key(",") == "33" && key("<") == "33+shift" && key(".") == "34" && key(">") == "34+shift"
        && key("/") == "35" && key("?") == "35+shift", "comma, period, slash")
    check(key(" ") == "39", "space is not shifted")
    check(key("é") == "none" && key("€") == "none" && key("\n") == "none", "not on a US keyboard")
    // Every printable ASCII character has a key, and no two unshifted characters share one.
    let ascii = (0x20...0x7E).map { Character(Unicode.Scalar($0)!) }
    check(ascii.allSatisfy { USKeyboard.key(for: $0) != nil }, "all of printable ASCII")
    let plain = ascii.compactMap { c in USKeyboard.key(for: c).flatMap { $0.shift ? nil : $0.scan } }
    check(Set(plain).count == plain.count && plain.count == 48, "48 distinct unshifted keys (\(plain.count))")
    // The same scan codes as the hardware-keyboard table in DesktopView.swift for a few keys.
    check(SpecialKey.enter.scan == (0x1C, false) && SpecialKey.backspace.scan == (0x0E, false)
        && SpecialKey.esc.scan == (0x01, false) && SpecialKey.tab.scan == (0x0F, false), "Return, Backspace, Esc, Tab")
    check(SpecialKey.left.scan == (0x4B, true) && SpecialKey.right.scan == (0x4D, true) && SpecialKey.up.scan == (0x48, true)
        && SpecialKey.down.scan == (0x50, true) && SpecialKey.home.scan == (0x47, true) && SpecialKey.end.scan == (0x4F, true)
        && SpecialKey.pageUp.scan == (0x49, true) && SpecialKey.pageDown.scan == (0x51, true)
        && SpecialKey.delete.scan == (0x53, true) && SpecialKey.insert.scan == (0x52, true), "navigation keys are extended")
    check(SpecialKey.f1.scan == (0x3B, false) && SpecialKey.f4.scan == (0x3E, false) && SpecialKey.f10.scan == (0x44, false)
        && SpecialKey.f11.scan == (0x57, false) && SpecialKey.f12.scan == (0x58, false), "F keys")
    check(KeyStroke.up == 1 && KeyStroke.extended == 2 && KeyStroke.unicode == 4, "flag values of winios_display.h")
    if let header = text(URL(fileURLWithPath: CommandLine.arguments[2]).appendingPathComponent("App/Runtime/winios_display.h")) {
        check(header.contains("#define WINIOS_KEY_UP              0x0001") && header.contains("#define WINIOS_KEY_EXTENDED        0x0002")
            && header.contains("#define WINIOS_KEY_UNICODE         0x0004"), "the header still has those values")
    }
}

group("keyboard: translator") {
    func show(_ strokes: [KeyStroke]) -> String {
        strokes.map { s in
            (s.isUnicode ? "u" : "") + String(s.code, radix: 16) + (s.flags & KeyStroke.extended != 0 ? "e" : "") + (s.isUp ? "^" : "")
        }.joined(separator: " ")
    }
    var t = KeyboardTranslator()
    check(show(t.insert("a")) == "1e 1e^", "a letter is its key")
    check(show(t.insert("Hi!")) == "2a 23 23^ 2a^ 17 17^ 2a 2 2^ 2a^", "capitals and shifted symbols hold Shift")
    check(show(t.insert("é")) == "ue9 ue9^" && show(t.insert("€")) == "u20ac u20ac^", "non-ASCII text")
    check(show(t.insert("😀")) == "ud83d ud83d^ ude00 ude00^", "surrogate pair: two units in order")
    check(show(t.insert("\n")) == "1c 1c^" && show(t.insert("\t")) == "f f^", "Return and Tab are keys")
    check(show(t.insert("a\nb")) == "1e 1e^ 1c 1c^ 30 30^", "pasted lines")
    check(show(t.deleteBackward()) == "e e^", "Backspace")
    check(show(t.special(.left)) == "4be 4be^" && show(t.special(.f5)) == "3f 3f^" && show(t.special(.esc)) == "1 1^", "bar keys")

    // Ctrl+S: modifier down, key down, key up, modifier up; then the latch is empty.
    t.toggle(.ctrl)
    check(t.latch.isArmed(.ctrl) && !t.latch.isArmed(.alt), "Ctrl armed")
    check(show(t.insert("s")) == "1d 1f 1f^ 1d^", "Ctrl+S as key presses")
    check(t.latch.isEmpty && show(t.insert("s")) == "1f 1f^", "the next letter is a plain key again")
    t.toggle(.alt)
    check(show(t.insert("f")) == "38 21 21^ 38^" && t.latch.isEmpty, "Alt+F")
    t.toggle(.ctrl); t.toggle(.ctrl)
    check(t.latch.isEmpty && show(t.insert("z")) == "2c 2c^", "a second tap disarms")
    t.toggle(.shift); t.toggle(.ctrl)
    check(show(t.insert("s")) == "1d 2a 1f 1f^ 2a^ 1d^", "Ctrl+Shift+S: pressed in a fixed order, released in reverse")
    t.toggle(.ctrl)
    check(show(t.insert("S")) == "1d 2a 1f 1f^ 2a^ 1d^", "Ctrl with a capital adds Shift")
    t.toggle(.ctrl)
    check(show(t.insert("1")) == "1d 2 2^ 1d^", "Ctrl+1")
    t.toggle(.ctrl)
    check(show(t.insert("+")) == "1d 2a d d^ 2a^ 1d^", "Ctrl with + is Ctrl+Shift+=")
    t.toggle(.ctrl); t.toggle(.alt); t.toggle(.shift)
    check(show(t.special(.delete)) == "1d 38 2a 53e 53e^ 2a^ 38^ 1d^" && t.latch.isEmpty, "Ctrl+Alt+Shift+Del")
    t.toggle(.shift)
    check(show(t.special(.tab)) == "2a f f^ 2a^", "Shift+Tab")
    t.toggle(.shift)
    check(show(t.insert("a")) == "2a 1e 1e^ 2a^", "Shift alone also presses the key")
    t.toggle(.alt)
    check(show(t.special(.f4)) == "38 3e 3e^ 38^", "Alt+F4")
    t.toggle(.ctrl)
    check(show(t.insert("ab")) == "1d 1e 1e^ 1d^ 30 30^", "modifiers apply to the first character only")
    t.toggle(.ctrl)
    check(show(t.insert("\n")) == "1d 1c 1c^ 1d^" && t.latch.isEmpty, "Ctrl+Return")
    t.toggle(.ctrl)
    check(show(t.deleteBackward()) == "1d e e^ 1d^", "Ctrl+Backspace")
    t.toggle(.ctrl)
    check(show(t.insert("é")) == "ue9 ue9^" && t.latch.isEmpty, "no key for é: text, and the modifier is used up")
    t.toggle(.shift)
    check(show(t.insert("é")) == "uc9 uc9^", "Shift still capitalises it")
    check(show(t.insert("")) == "", "nothing typed, nothing sent")

    var latch = ModifierLatch()
    check(latch.toggle(.alt) && latch.toggle(.ctrl) && latch.take() == [.ctrl, .alt] && latch.isEmpty && latch.take().isEmpty, "latch order and reset")
    check(latch.toggle(.shift) && !latch.toggle(.shift) && latch.isEmpty, "toggle reports the new state")
    // Every down has its up, in every sequence above's shape.
    let strokes = KeyboardTranslator.press(scan: 0x1F, modifiers: [.ctrl, .alt, .shift])
    check(strokes.filter { !$0.isUp }.count == 4 && strokes.filter(\.isUp).count == 4 && strokes.first?.code == 0x1D && strokes.last?.code == 0x1D, "balanced")
}

group("keyboard: slide") {
    func slide(_ viewHeight: Double, _ overlap: Double, _ y: Double?) -> Double {
        KeyboardSlide.amount(viewHeight: viewHeight, overlap: overlap, interestY: y)
    }
    // The phone in portrait: a 778 pt view, the keyboard and its bar cover the lower 313 pt
    // (its top is at 465).
    check(slide(778, 313, nil) == 0, "nothing touched yet: the top stays")
    check(slide(778, 313, 100) == 0 && slide(778, 313, 425) == 0, "a point already 40 pt above the keyboard: no slide")
    check(slide(778, 313, 426) == 1 && slide(778, 313, 465) == 40, "inside the margin: just enough")
    check(slide(778, 313, 600) == 175, "a covered point ends 40 pt above the keyboard (600 - 175 = 425)")
    check(slide(778, 313, 738) == 313 && slide(778, 313, 778) == 313 && slide(778, 313, 5000) == 313, "never further than the keyboard covers")
    check(slide(778, 0, 700) == 0 && slide(778, -20, 700) == 0, "keyboard down: no slide")
    check(slide(778, 313, -50) == 0, "a point above the view")
    check(slide(778, 2000, 400) == 440 && slide(778, 2000, 0) == 40 && slide(778, 2000, 778) == 778, "an overlap larger than the view counts as the whole view")
    check(slide(0, 313, 10) == 0, "no view")
    check(slide(778, 313.4, 600.3) == 176 && slide(778, 313, 600.4) == 175, "whole points")
    check(KeyboardSlide.amount(viewHeight: 778, overlap: 313, interestY: 600, margin: 0) == 135, "margin 0: the point sits on the keyboard's top")
    // Landscape: 393 high, 250 covered.
    check(slide(393, 250, 300) == 197 && slide(393, 250, 90) == 0 && slide(393, 250, 380) == 250, "landscape")
    // The result is always within 0 ... overlap, and the point is visible with the margin
    // unless the limit was hit.
    var ok = true
    for h in stride(from: 100.0, through: 900, by: 133) {
        for o in stride(from: 0.0, through: h, by: 47) {
            for y in stride(from: 0.0, through: h, by: 13) {
                let s = slide(h, o, y)
                if s < 0 || s > o.rounded() + 0.5 { ok = false }
                if s < o.rounded() - 0.5, y - s > h - o - KeyboardSlide.margin + 0.5 { ok = false }
                if s > 0, y - s < h - o - KeyboardSlide.margin - 0.5 { ok = false }      // not more than needed
            }
        }
    }
    check(ok, "bounds hold over a sweep of sizes")
}

group("keyboard: -wine-type and -wine-chord") {
    check(TypeCommand.parse("hello@5") == [TypeCommand(time: 5, items: [.text("hello")])], "plain text")
    check(TypeCommand.parse("Hello, World!\\n@6.5") == [TypeCommand(time: 6.5, items: [.text("Hello, World!\n")])], "Return")
    check(TypeCommand.parse("abc\\b\\bd@3") == [TypeCommand(time: 3, items: [.text("abc"), .backspace, .backspace, .text("d")])], "Backspace")
    check(TypeCommand.parse("a@3;b\\tc@4.25") == [TypeCommand(time: 3, items: [.text("a")]), TypeCommand(time: 4.25, items: [.text("b\tc")])], "two entries")
    check(TypeCommand.parse("me@example.org@7") == [TypeCommand(time: 7, items: [.text("me@example.org")])], "the last @ gives the time")
    check(TypeCommand.parse("a\\x3bb\\\\n\\x40@1") == [TypeCommand(time: 1, items: [.text("a;b\\n@")])], "hex and backslash escapes")
    check(TypeCommand.parse("C:\\dir\\qq@2") == [TypeCommand(time: 2, items: [.text("C:\\dir\\qq")])], "an unknown escape stays as typed")
    check(TypeCommand.parse("tail\\@2") == [TypeCommand(time: 2, items: [.text("tail\\")])], "a backslash at the end")
    check(TypeCommand.parse("nothing").isEmpty && TypeCommand.parse("x@soon").isEmpty && TypeCommand.parse("@4").isEmpty
        && TypeCommand.parse("").isEmpty, "bad entries are dropped")
    check(TypeCommand.parse("x@1;bad;y@2").map(\.time) == [1, 2], "a bad entry doesn't take the others with it")

    func chord(_ s: String) -> String {
        guard let c = ChordCommand.parse(chord: s) else { return "nil" }
        let key: String
        switch c.key {
        case .character(let ch): key = "'\(ch)'"
        case .special(let k): key = k.rawValue
        }
        return (c.modifiers.map(\.rawValue) + [key]).joined(separator: " ")
    }
    check(chord("ctrl+s") == "ctrl 's'" && chord("alt+f") == "alt 'f'" && chord("Ctrl+Shift+S") == "ctrl shift 'S'", "letters")
    check(chord("alt+f4") == "alt f4" && chord("ctrl+home") == "ctrl home" && chord("shift+tab") == "shift tab"
        && chord("ctrl+alt+del") == "ctrl alt delete" && chord("f5") == "f5" && chord("esc") == "esc"
        && chord("ctrl+pgdn") == "ctrl pageDown" && chord("ctrl+PageUp") == "ctrl pageUp" && chord("enter") == "enter", "named keys")
    check(chord("ctrl++") == "ctrl '+'" && chord("+") == "'+'" && chord("ctrl+-") == "ctrl '-'" && chord("x") == "'x'", "the plus key")
    check(chord("ctrl+ctrl+s") == "ctrl 's'", "a modifier named twice")
    check(chord("") == "nil" && chord("ctrl+") == "nil" && chord("hyper+s") == "nil" && chord("ctrl+nokey") == "nil" && chord("s+ctrl") == "nil", "bad chords")
    let parsed = ChordCommand.parse("ctrl+s@9;alt+f@9.5;oops@1;f5")
    check(parsed.count == 2 && parsed[0] == ChordCommand(time: 9, modifiers: [.ctrl], key: .character("s"))
        && parsed[1] == ChordCommand(time: 9.5, modifiers: [.alt], key: .character("f")), "entries with times")

    // What the app does with a chord (DesktopKeyboard.perform): arm, then type or press.
    func perform(_ s: String) -> String {
        guard let c = ChordCommand.parse(chord: s) else { return "nil" }
        var t = KeyboardTranslator()
        for m in c.modifiers { t.toggle(m) }
        let strokes: [KeyStroke]
        switch c.key {
        case .character(let ch): strokes = t.insert(String(ch))
        case .special(let k): strokes = t.special(k)
        }
        return strokes.map { String($0.code, radix: 16) + ($0.isUp ? "^" : "") }.joined(separator: " ")
    }
    check(perform("ctrl+s") == "1d 1f 1f^ 1d^" && perform("alt+f") == "38 21 21^ 38^" && perform("alt+f4") == "38 3e 3e^ 38^"
        && perform("ctrl+z") == "1d 2c 2c^ 1d^" && perform("ctrl+shift+s") == "1d 2a 1f 1f^ 2a^ 1d^", "chords end as the right key presses")
}

print("\napp-flow: \(passed) checks passed, \(failed) failed")
for s in skippedGroups { print("SKIPPED: \(s)") }
exit(failed == 0 ? 0 : 1)
