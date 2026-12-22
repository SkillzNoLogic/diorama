import Foundation
import os

/// Launch arguments that do, from the Mac, what a person does in the bottle UI: import a
/// program into a bottle and run it. Everything goes through the same code as the UI
/// (ProgramImporter, BottleStore, RunStarter, WineSession), so a run started this way has
/// the bottle's own prefix, the per-bottle log and a last-run record.
///
///   -run-bottle=<name or id>     the bottle; a missing name is created (default "Debug")
///   -run-fresh                   delete that bottle first (its C: drive too) and recreate it
///   -import-from-documents=<p>   import Documents/<p> (an .exe, a folder or a .zip, e.g.
///                                pushed with `devicectl device copy to`) into the bottle as
///                                C:\Programs\<name>\, replacing a folder of that name
///   -import-name=<name>          folder name under C:\Programs (default: the source's name)
///   -import-keep                 skip the import if C:\Programs\<name> exists already
///   -run-exe=<path>              program to run: `C:\Programs\npp\notepad++.exe`, or relative
///                                to C: with either slash (`Programs/npp/notepad++.exe`).
///                                Without it: the one program the import suggests, if any
///   -run-args=<text>             arguments, split like a command line ("double quotes" keep blanks)
///   -run-screen=<mode>           fit | fit-landscape | <W>x<H> (e.g. 1024x768) for this run;
///                                default: the bottle's setting
///   -run-none                    stop after the import (no program is started)
///   -run-winver=<version>        set the bottle's Windows version first: win11, win10, win7 or
///                                winxp (it is written to the prefix's registry before Wine starts)
///   -run-box64=<settings>        save the program's own Box64 settings first and use them, e.g.
///                                "BOX64_DYNAREC_BIGBLOCK=3 BOX64_DYNAREC_STRONGMEM=1"; empty clears
///                                them (PerformanceProfiles; -wine-env= still wins for one run)
///   -run-then=<path>             (repeatable) when the program has ended, start this one in the same
///                                app run: needs a build with several slots (WINE_SLOTS=<n>
///                                scripts/stage-all.sh). Same options, no arguments. One
///                                "RESULT run: program <i> of <n> …" line each (slot, how it ended,
///                                what was unloaded), then "RESULT run: sequence …", then the app ends
///   -run-then-args=<text>        arguments for the programs of -run-then
///   -wine-slots=<n>              use at most n slots; 1 = one program per app run, as without slots
///   -run-stay                    when the program closes, stay up and show the end screen as a
///                                run from the UI does (default: the app ends with the program,
///                                which is what the scripts wait for). Also for -wine-hello.
///
/// Composes with the diagnostics arguments (WiniOSApp.swift): needs -selftest (or starts it
/// itself), waits for a debugger unless -no-wait, and honours -winedebug=, -wine-env=K=V,
/// -wine-jit=, -wine-jit-mb=, -wine-server-debug=, -wine-scale= (default: automatic, see
/// WineSession.displayPlan), -wine-dpi=, -wine-timeout=, and the
/// desktop's -wine-tap= / -wine-rtap= / -wine-key= / -wine-shot=. Progress and "RESULT run: …"
/// lines go to Documents/selftest.txt; the run's log is the bottle's (logs/run-*.log) and
/// also Documents/wine.log (the same file under a second name), where the Mac scripts look.
/// -wine-hello wins if both are given.
/// Input (App/Input/InputSystem.swift, docs/m4/input.md): -input-profile=<name>, -input-log,
/// -input-script=<action>@<s>[;…], -input-capture=auto|on|off, -input-touch-controls=off; read
/// when the run starts (WineSession.begin), for this path and -wine-hello alike.
enum RunHook {
    static func isRequested(_ args: [String]) -> Bool {
        args.contains { $0.hasPrefix("-run-bottle=") || $0.hasPrefix("-import-from-documents=") }
    }

    private static func log(_ s: String) { DiagnosticReport.log(s) }

    /// What iOS counts against the app's memory limit (phys_footprint), in MB.
    private static func footprintMB() -> Double {
        var info = task_vm_info_data_t()
        var count = mach_msg_type_number_t(MemoryLayout<task_vm_info_data_t>.size / MemoryLayout<integer_t>.size)
        let kr = withUnsafeMutablePointer(to: &info) {
            $0.withMemoryRebound(to: integer_t.self, capacity: Int(count)) {
                task_info(mach_task_self_, task_flavor_t(TASK_VM_INFO), $0, &count)
            }
        }
        return kr == KERN_SUCCESS ? Double(info.phys_footprint) / 1_048_576 : 0
    }

    /// CPU time the whole app has used so far (user + system, all threads): two "still running"
    /// lines give the load of a program that sits idle.
    private static func cpuSeconds() -> Double {
        var usage = rusage()
        guard getrusage(RUSAGE_SELF, &usage) == 0 else { return 0 }
        func seconds(_ t: timeval) -> Double { Double(t.tv_sec) + Double(t.tv_usec) / 1_000_000 }
        return seconds(usage.ru_utime) + seconds(usage.ru_stime)
    }

    private static func onMain<T: Sendable>(_ body: @MainActor () -> T) -> T {
        DispatchQueue.main.sync { MainActor.assumeIsolated { body() } }
    }

    /// Runs on the diagnostics thread. Returns when the program could not be started, or
    /// after -wine-timeout seconds (the program's own exit ends the app before that).
    static func run(_ args: [String]) {
        func arg(_ name: String) -> String? {
            args.first(where: { $0.hasPrefix("-\(name)=") }).map { String($0.dropFirst(name.count + 2)) }
        }
        let documents = DiagnosticReport.documents
        // Never let a previous run's log be mistaken for this run's.
        try? FileManager.default.removeItem(at: DiagnosticReport.wineLog)

        // 1. The bottle.
        let bottleName = arg("run-bottle") ?? "Debug"
        let fresh = args.contains("-run-fresh")
        let found: Bottle? = onMain {
            let store = BottleStore.shared
            if fresh, let old = store.bottle(matching: bottleName) { store.delete(old) }
            if let existing = store.bottle(matching: bottleName) { return existing }
            guard UUID(uuidString: bottleName) == nil else { return nil }
            return store.create(name: bottleName, version: .win10)
        }
        guard let bottle = found else { log("RESULT run: no bottle with id \(bottleName)"); return }
        let layout = onMain { BottleStore.shared.layout(for: bottle) }
        log("run: bottle \"\(bottle.name)\" \(bottle.id.uuidString)\(fresh ? " (fresh)" : "")")

        // 2. Import. The bottle's Windows files first, as the import sheet does (this also
        // waits for the template copy that creating the bottle started).
        var imported: ImportResult?
        if let relative = arg("import-from-documents") {
            let source = documents.appendingPathComponent(relative)
            let prepareStart = Date()
            if let error = PrefixPreparer.prepare(prefix: layout.prefix.path) {
                log("RESULT run: bottle setup failed: \(error)")
                return
            }
            log(String(format: "run: bottle prefix ready (%.2f s)", Date().timeIntervalSince(prepareStart)))
            do {
                let kind = try ProgramImporter.detectKind(of: source)
                let name = WindowsPath.sanitize(component: arg("import-name") ?? ProgramImporter.suggestedName(for: source, kind: kind))
                if args.contains("-import-keep"), let existing = ProgramImporter.existingName(name, in: layout.programs) {
                    log("run: import skipped, C:\\\(WindowsPath.programsFolder)\\\(existing) exists (-import-keep)")
                    let folder = WindowsPath.programsFolder + "/" + existing
                    imported = ImportResult(name: existing, folderRelativePath: folder,
                                            executables: ProgramImporter.scanExecutables(inRelativeFolder: folder, layout: layout),
                                            fileCount: 0, byteCount: 0, skipped: [])
                } else {
                    let start = Date()
                    let result = try ProgramImporter.importItem(from: source, into: layout, name: name, collision: .replace)
                    log(String(format: "run: imported Documents/%@ (%@) as C:\\%@\\%@: %d files, %.1f MB in %.2f s, %d skipped",
                               relative, kind.rawValue, WindowsPath.programsFolder, result.name, result.fileCount,
                               Double(result.byteCount) / 1e6, Date().timeIntervalSince(start), result.skipped.count))
                    imported = result
                }
            } catch {
                log("RESULT run: import of Documents/\(relative) failed: \(error.localizedDescription)")
                return
            }
            if let result = imported {
                for exe in result.executables.prefix(20) {
                    log("run:   \(exe.suggested ? "*" : " ") \(WindowsPath.windows(fromRelative: exe.relativePath)) (\(exe.pe.summary))")
                }
                // What the import sheet does with its default selection.
                let chosen = result.executables.filter(\.suggested)
                onMain { BottleStore.shared.addPrograms(chosen, toBottle: bottle.id) }
            }
        }
        if args.contains("-run-none") { log("RESULT run: import only (-run-none)"); return }

        // 3. The program.
        let relativeExe: String
        if let spec = arg("run-exe") {
            guard let r = WindowsPath.relative(from: spec) else { log("RESULT run: -run-exe=\(spec) is not a path on C:"); return }
            relativeExe = r
        } else {
            let suggested = imported?.executables.filter(\.suggested) ?? []
            guard suggested.count == 1 else {
                log("RESULT run: no -run-exe, and the import suggests \(suggested.count) programs (need exactly 1)")
                return
            }
            relativeExe = suggested[0].relativePath
        }
        // One of the included programs (C:\windows\system32\winemine.exe ...) is taken from the
        // table, as the bottle page does; anything else has to be a program file in the bottle.
        guard let program = Runtime.includedProgram(atRelativePath: relativeExe)
                ?? onMain({ BottleStore.shared.program(atRelativePath: relativeExe, inBottle: bottle.id) }) else {
            log("RESULT run: \(WindowsPath.windows(fromRelative: relativeExe)) is not in the bottle, or not a Windows program")
            return
        }

        // 4. Options: the UI's defaults unless an argument says otherwise.
        var options = RunOptions()
        if let text = arg("run-args") { options.arguments = ArgumentSplitter.split(text) }
        if let text = arg("run-screen") {
            guard let mode = ScreenMode(text: text) else {
                log("RESULT run: -run-screen=\(text) is not fit, fit-landscape or <W>x<H> (\(ScreenMode.sizeLimits.lowerBound) to \(ScreenMode.sizeLimits.upperBound))")
                return
            }
            options.screen = mode
        }
        options.winedebug = arg("winedebug")
        let jit = arg("wine-jit") ?? (wi_jit_debugger_attached() ? "attached" : "none")
        options.jitMode = jit == "attached" ? WI_WINE_JIT_ATTACHED : jit == "detach" ? WI_WINE_JIT_DETACH : WI_WINE_JIT_NONE
        if let mb = arg("wine-jit-mb").flatMap(Int.init) { options.jitReserveMB = mb }
        options.serverDebug = Int32(arg("wine-server-debug").flatMap(Int.init) ?? 0)
        options.scale = Double(arg("wine-scale") ?? "") ?? 0
        options.dpi = Int(arg("wine-dpi") ?? "") ?? 0
        options.mirrorLogTo = DiagnosticReport.wineLog
        // Programs to start one after the other in this app run.
        let followers = args.filter { $0.hasPrefix("-run-then=") }.map { String($0.dropFirst("-run-then=".count)) }
        if !followers.isEmpty, wi_wine_slot_count() < 2 {
            log("RESULT run: -run-then needs a build with 2 or more slots (this one has \(wi_wine_slot_count())): WINE_SLOTS=3 scripts/stage-all.sh")
            return
        }
        // The scripts wait for the process to end with the program; -run-stay (read by
        // WineSession) asks for the UI's end screen instead.
        options.stayAfterEnd = !followers.isEmpty
        if let text = arg("run-box64") {
            onMain { BottleStore.shared.setBox64Settings(text, for: program, in: bottle) }
            options.box64Settings = text
            log("run: program's Box64 settings set to \"\(text)\" (-run-box64)")
        }
        // -run-winver: the bottle's Windows version, changed as the picker on its page does.
        if let text = arg("run-winver") {
            guard let version = WindowsVersion(rawValue: text.lowercased()) else {
                log("RESULT run: -run-winver=\(text) is not one of \(WindowsVersion.allCases.map(\.rawValue).joined(separator: ", "))")
                return
            }
            onMain { BottleStore.shared.setWindowsVersion(version, for: bottle) }
            log("run: bottle's Windows version set to \(version.label)")
        }
        // Unix env is inherited by the Windows process environment (and read by box64ec).
        for kv in args where kv.hasPrefix("-wine-env=") {
            let pair = kv.dropFirst("-wine-env=".count)
            guard let eq = pair.firstIndex(of: "=") else { continue }
            setenv(String(pair[..<eq]), String(pair[pair.index(after: eq)...]), 1)
            log("run: env \(pair)")
        }

        // 5. Start, exactly as the Run button does.
        let screen = options.screen ?? onMain { BottleStore.shared.bottle(withID: bottle.id)?.screen ?? .fit }
        let arguments = options.arguments ?? ArgumentSplitter.split(program.arguments ?? "")
        if let obstacle = onMain({ RunStarter.start(program, in: bottle, options: options) }) {
            log("RESULT run: can't start: \(obstacle)")
            return
        }
        let display = IncludedProgram.display(forRelativePath: program.relativePath, scale: options.scale, dpi: options.dpi)
        if display.scale != options.scale || display.dpi != options.dpi {
            log("run: \(program.name) has its own display: scale \(display.scale), \(display.dpi) DPI (-wine-scale= / -wine-dpi= override it)")
        }
        log("run: started \(program.windowsPath) \(arguments) in \"\(bottle.name)\" (jit \(jit), screen \(screen.text), "
            + "WINEDEBUG=\(options.winedebug ?? RunStarter.defaultWinedebug)); log Documents/wine.log")

        let timeout = Double(arg("wine-timeout") ?? "") ?? 90
        if !followers.isEmpty {
            var next = options
            next.arguments = arg("run-then-args").map(ArgumentSplitter.split) ?? []
            runSequence(first: program.windowsPath, then: followers, in: bottle, options: next, timeout: timeout)
            return
        }
        let start = Date()
        var announced = false
        while Date().timeIntervalSince(start) < timeout {
            sleep(announced ? 5 : 1)
            let state = onMain { WineSession.shared.state }
            if case .failed(let message) = state { log("RESULT run: launch failed: \(message)"); return }
            if state == .ended {
                let seconds = String(format: "%.0f", Date().timeIntervalSince(start))
                if let status = onMain({ WineSession.shared.endCrashStatus }) {
                    log("RESULT run: the program crashed after \(seconds) s (\(ProgramCrash.code(status))); the end screen is up (-run-stay)")
                } else {
                    log("RESULT run: the program ended after \(seconds) s; the end screen is up (-run-stay)")
                }
                return
            }
            if state == .running, !announced {
                announced = true
                let size = onMain { WineSession.shared.desktopSize }
                log(String(format: "run: Wine is running, desktop %dx%d, %.1f s after the start", Int(size.width), Int(size.height),
                           Date().timeIntervalSince(start)))
            } else if announced {
                log(String(format: "run: still running after %.0f s, cpu %.2f s, memory %.0f MB (%.0f MB more before iOS ends the app)",
                           Date().timeIntervalSince(start), Self.cpuSeconds(), Self.footprintMB(),
                           Double(os_proc_available_memory()) / 1_048_576))
            }
        }
        log("RESULT run: still running after \(Int(timeout)) s (-wine-timeout); the hook stops watching")
    }

    /// -run-then: waits for the program that was just started, then starts the others one by one.
    /// Ends the app when all are done; returns only if one doesn't end or can't start.
    private static func runSequence(first: String, then followers: [String], in bottle: Bottle, options: RunOptions, timeout: Double) {
        let total = followers.count + 1
        var name = first
        var crashed = 0
        for index in 1...total {
            if index > 1 {
                let spec = followers[index - 2]
                guard let relative = WindowsPath.relative(from: spec),
                      let program = Runtime.includedProgram(atRelativePath: relative)
                        ?? onMain({ BottleStore.shared.program(atRelativePath: relative, inBottle: bottle.id) }) else {
                    log("RESULT run: program \(index) of \(total): \(spec) is not in the bottle, or not a Windows program")
                    return
                }
                name = program.windowsPath
                if let obstacle = onMain({ RunStarter.start(program, in: bottle, options: options) }) {
                    log("RESULT run: program \(index) of \(total) can't start: \(obstacle)")
                    return
                }
                log("run: program \(index) of \(total) started in the same app run (pid \(getpid())): \(name)")
            }
            let run = onMain { WineSession.shared.currentRun }
            let start = Date()
            var result: WineSession.SessionResult?
            while result == nil {
                guard Date().timeIntervalSince(start) < timeout else {
                    log("RESULT run: program \(index) of \(total) still running after \(Int(timeout)) s (-wine-timeout); the sequence stops")
                    return
                }
                usleep(200_000)
                let (state, finished) = onMain { (WineSession.shared.state, WineSession.shared.finished) }
                if case .failed(let message) = state {
                    log("RESULT run: program \(index) of \(total) launch failed: \(message)")
                    return
                }
                if let finished, finished.run == run { result = finished.result }
            }
            guard let result else { return }
            let how = result.crashStatus.map { "crashed (\(ProgramCrash.code($0)))" } ?? "ended with exit code \(result.exitCode)"
            if result.crashStatus != nil { crashed += 1 }
            log(String(format: "RESULT run: program %d of %d %@ after %.1f s: %@; %d process(es); %@; memory %.0f MB", index, total, how,
                       Date().timeIntervalSince(start), name, result.processes, result.detail, footprintMB()))
            guard result.canLaunch else {
                log("RESULT run: sequence stopped after program \(index) of \(total): not everything could be unloaded")
                return
            }
            onMain { WineSession.shared.returnToBottles() }     // the end screen of a crash or an error
            sleep(1)                                            // the desktop goes away, as for a person
        }
        log("RESULT run: sequence done, \(total) of \(total) programs ran in one app run (pid \(getpid())), \(crashed) crashed")
        onMain { EndOfProgram.disarm() }
        wi_wine_quit()
    }
}
