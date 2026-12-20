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

print("\napp-flow: \(passed) checks passed, \(failed) failed")
for s in skippedGroups { print("SKIPPED: \(s)") }
exit(failed == 0 ? 0 : 1)
