import Foundation

/// Box64 settings per program: environment variables that box64ec reads when an x86-64 process
/// starts (vendor/box64/src/include/env.h, the variables marked for Wine). Measured on the Mac
/// host with the Crispy Doom timed demo and tests/perf: docs/perf/game-bench.md.
///
/// For one run, lowest first: Box64's own defaults < `defaults` < the built-in profile for the
/// program's file name < the program's own settings (`WinProgram.box64Settings`, set with
/// -run-box64=) < -wine-env=K=V launch arguments (already in the environment, never replaced).
/// They are set in the app's environment before Wine starts, so every x86-64 process of the run
/// gets them; a program started by another one gets its own on top (`childTable`). They don't matter without JIT: the interpreter
/// (BOX64_DYNAREC=0) ignores the dynarec settings.
enum PerformanceProfiles {
    /// For every x86-64 program. Empty: no setting was better on all benchmarks
    /// (docs/perf/game-bench.md, "Recommended defaults").
    static let defaults: [String: String] = [:]

    /// Built-in settings by program file name (lowercased), like BuiltinProfiles.programs for
    /// touch controls.
    static let programs: [String: [String: String]] = [
        // Doom source ports (compiled C, no hand-written assembly that keeps flags across a
        // CALL/RET): SAFEFLAGS=0 was 10-14 % faster on all three Freedoom timed demos (Mac host,
        // docs/perf/game-bench.md). Unverified on the phone.
        "crispy-doom.exe": doomPort, "crispy-doom-truecolor.exe": doomPort, "chocolate-doom.exe": doomPort,
    ]
    private static let doomPort = ["BOX64_DYNAREC_SAFEFLAGS": "0"]

    /// The variables accepted in a program's own settings, with their valid range (env.h).
    /// Box64 checks the ranges too; this list keeps typos and unsupported values out of the
    /// bottle and says why.
    static let known: [String: ClosedRange<Int>] = [
        "BOX64_DYNAREC": 0...1,
        "BOX64_DYNAREC_BIGBLOCK": 0...3,
        "BOX64_DYNAREC_CALLRET": 0...2,          // 3 is not supported by box64ec (it uses 2)
        "BOX64_DYNAREC_STRONGMEM": 0...4,
        "BOX64_DYNAREC_SAFEFLAGS": 0...2,
        "BOX64_DYNAREC_FASTNAN": 0...1,
        "BOX64_DYNAREC_FASTROUND": 0...2,
        "BOX64_DYNAREC_NATIVEFLAGS": 0...1,
        "BOX64_DYNAREC_X87DOUBLE": 0...1,        // 2 is not supported by box64ec (it uses 1)
        "BOX64_DYNAREC_FORWARD": 0...1024,
        "BOX64_DYNAREC_PAUSE": 0...3,
        "BOX64_DYNAREC_WAIT": 0...1,
        "BOX64_DYNAREC_DF": 0...1,
        "BOX64_DYNAREC_DIV0": 0...1,
        "BOX64_DYNAREC_ALIGNED_ATOMICS": 0...1,
        "BOX64_DYNAREC_NOARCH": 0...2,
        "BOX64_MAXCPU": 0...100,
        "BOX64_AVX": 0...2,
        "BOX64_SSE42": 0...1,
        "BOX64_X87_NO80BITS": 0...1,
        "BOX64_SSE_FLUSHTO0": 0...1,
        "BOX64_LOG": 0...3,
    ]

    /// The file name of a Windows or Unix path, lowercased.
    static func fileName(_ path: String) -> String {
        path.split(whereSeparator: { $0 == "\\" || $0 == "/" }).last.map { $0.lowercased() } ?? ""
    }

    static func builtin(forProgram path: String) -> [String: String] {
        defaults.merging(programs[fileName(path)] ?? [:]) { _, program in program }
    }

    /// Parses a program's own settings: `NAME=value` pairs separated by blanks, commas,
    /// semicolons or new lines; the `BOX64_` prefix may be left out
    /// ("DYNAREC_BIGBLOCK=3 STRONGMEM=1"). Unknown names and values out of range are left out,
    /// each with a note.
    static func parse(_ text: String) -> (settings: [String: String], notes: [String]) {
        var settings: [String: String] = [:], notes: [String] = []
        let items = text.split(whereSeparator: { $0 == " " || $0 == "," || $0 == ";" || $0 == "\n" || $0 == "\t" })
        for item in items {
            guard let eq = item.firstIndex(of: "=") else { notes.append("\(item): no value (NAME=value)"); continue }
            var name = item[..<eq].uppercased()
            let value = String(item[item.index(after: eq)...])
            if !name.hasPrefix("BOX64_") {
                name = known["BOX64_" + name] != nil ? "BOX64_" + name : "BOX64_DYNAREC_" + name
            }
            guard let range = known[name] else { notes.append("\(item[..<eq]): not a Box64 setting Diorama knows"); continue }
            guard let n = Int(value), range.contains(n) else {
                notes.append("\(name)=\(value): must be a number from \(range.lowerBound) to \(range.upperBound)"); continue
            }
            settings[name] = String(n)
        }
        return (settings, notes)
    }

    /// The settings for one run of `path`: the built-in ones, then the program's own on top.
    static func settings(forProgram path: String, own: String?) -> (settings: [String: String], notes: [String]) {
        let parsed = own.map(parse) ?? (settings: [:], notes: [])
        return (builtin(forProgram: path).merging(parsed.settings) { _, own in own }, parsed.notes)
    }

    /// Settings for the programs that the started one may start itself (a game from Steam's
    /// library): the value of WINIOS_APP_ENV, which Wine's CreateProcess applies by file name
    /// (kernelbase, get_app_environment): "program.exe|NAME=value NAME=value|other.exe|...".
    /// `own` are the bottle's programs with settings of their own, `fixed` the names given with
    /// -wine-env=, which stay as they are. BOX64_DYNAREC=1 is Box64's default and is left out:
    /// it must not undo the 0 of a run without JIT.
    static func childTable(own: [(path: String, settings: String?)], fixed: Set<String> = []) -> String {
        var table = programs.mapValues { defaults.merging($0) { _, program in program } }
        for program in own {
            let name = fileName(program.path)
            guard let text = program.settings, !name.isEmpty, !name.contains("|") else { continue }
            table[name] = settings(forProgram: name, own: text).settings
        }
        return table.keys.sorted().compactMap { name -> String? in
            let settings = table[name]!.filter { !fixed.contains($0.key) && !($0.key == "BOX64_DYNAREC" && $0.value == "1") }
            return settings.isEmpty ? nil : name + "|" + describe(settings)
        }.joined(separator: "|")
    }

    /// One line for the run's diagnostic log.
    static func describe(_ settings: [String: String]) -> String {
        settings.isEmpty ? "none" : settings.keys.sorted().map { "\($0)=\(settings[$0]!)" }.joined(separator: " ")
    }
}
