// Host test of PerformanceProfiles (App/Models/PerformanceProfile.swift): built-in lookup by
// program name, parsing of a program's own settings, and their order. Run: tests/games/profiles/run.sh
import Foundation

var failures = 0
func check(_ ok: Bool, _ what: String, line: Int = #line) {
    if !ok { failures += 1; print("FAIL line \(line): \(what)") }
}

// built-in profile, by file name, any case, either slash
let doom = PerformanceProfiles.builtin(forProgram: #"C:\Programs\doom\Crispy-Doom.EXE"#)
check(doom["BOX64_DYNAREC_SAFEFLAGS"] == "0", "crispy-doom.exe gets its profile: \(doom)")
check(PerformanceProfiles.builtin(forProgram: "Programs/doom/crispy-doom.exe") == doom, "relative Unix-style path")
check(PerformanceProfiles.builtin(forProgram: #"C:\Programs\npp\notepad++.exe"#) == PerformanceProfiles.defaults, "others: defaults only")
check(PerformanceProfiles.fileName(#"C:\a\b\C.exe"#) == "c.exe" && PerformanceProfiles.fileName("") == "", "fileName")

// every built-in value is a known setting in range
for (program, settings) in PerformanceProfiles.programs {
    for (k, v) in settings {
        check(PerformanceProfiles.known[k].map { r in Int(v).map(r.contains) ?? false } ?? false, "\(program): \(k)=\(v) known and in range")
    }
}

// parsing: separators, BOX64_ / BOX64_DYNAREC_ prefixes optional, case
var p = PerformanceProfiles.parse("BOX64_DYNAREC_BIGBLOCK=3, strongmem=1;MAXCPU=4\nDYNAREC_SAFEFLAGS=2")
check(p.settings == ["BOX64_DYNAREC_BIGBLOCK": "3", "BOX64_DYNAREC_STRONGMEM": "1", "BOX64_MAXCPU": "4",
                     "BOX64_DYNAREC_SAFEFLAGS": "2"], "parse: \(p.settings)")
check(p.notes.isEmpty, "parse notes: \(p.notes)")
p = PerformanceProfiles.parse("  ")
check(p.settings.isEmpty && p.notes.isEmpty, "blank")
// rejected: unknown, out of range, not a number, no value, unsupported by box64ec
p = PerformanceProfiles.parse("BOX64_FOO=1 BIGBLOCK=7 STRONGMEM=x CALLRET X87DOUBLE=2 CALLRET=3 LD_PRELOAD=/x")
check(p.settings.isEmpty, "all rejected: \(p.settings)")
check(p.notes.count == 7, "one note each: \(p.notes)")
// leading zeros / signs are normalised
p = PerformanceProfiles.parse("BIGBLOCK=03")
check(p.settings == ["BOX64_DYNAREC_BIGBLOCK": "3"], "normalised: \(p.settings)")

// order: program's own settings over the built-in profile
var s = PerformanceProfiles.settings(forProgram: #"C:\doom\crispy-doom.exe"#, own: "SAFEFLAGS=1 STRONGMEM=1 junk")
check(s.settings["BOX64_DYNAREC_SAFEFLAGS"] == "1" && s.settings["BOX64_DYNAREC_STRONGMEM"] == "1", "own wins: \(s.settings)")
check(s.notes.count == 1, "junk noted: \(s.notes)")
s = PerformanceProfiles.settings(forProgram: #"C:\doom\crispy-doom.exe"#, own: nil)
check(s.settings == doom && s.notes.isEmpty, "no own settings")
check(PerformanceProfiles.describe(["B": "1", "A": "2"]) == "A=2 B=1" && PerformanceProfiles.describe([:]) == "none", "describe")

// programs that another one starts (WINIOS_APP_ENV)
let t = PerformanceProfiles.childTable(own: [(#"Programs\Steam\My Game.exe"#, "STRONGMEM=1 FASTNAN=0"), ("a/plain.exe", nil),
                                             ("a/jit.exe", "BOX64_DYNAREC=1"), ("a/Crispy-Doom.exe", "SAFEFLAGS=2")],
                                       fixed: ["BOX64_DYNAREC_FASTNAN"])
check(t.contains("my game.exe|BOX64_DYNAREC_STRONGMEM=1|") || t.hasSuffix("my game.exe|BOX64_DYNAREC_STRONGMEM=1"), "own settings, fixed name left out: \(t)")
check(t.contains("crispy-doom.exe|BOX64_DYNAREC_SAFEFLAGS=2") && !t.contains("plain.exe") && !t.contains("jit.exe"), "own over built-in; none left out: \(t)")

// Box64's own ranges (vendor/box64/src/include/env.h), if the source is there: every known
// name must exist and be readable by box64ec (the "wine" column), with the same maximum.
let envh = URL(fileURLWithPath: CommandLine.arguments.count > 1 ? CommandLine.arguments[1] : "")
if let text = try? String(contentsOf: envh, encoding: .utf8) {
    for (name, range) in PerformanceProfiles.known {
        let int = try! NSRegularExpression(pattern: #"INTEGER\(\#(name), \w+, [^,]+, (\d+), (\d+), (\d)"#)
        let bool = try! NSRegularExpression(pattern: #"BOOLEAN\(\#(name), \w+, [^,]+, (\d)"#)
        let ns = text as NSString, all = NSRange(location: 0, length: ns.length)
        if let m = int.firstMatch(in: text, range: all) {
            let maxValue = Int(ns.substring(with: m.range(at: 2)))!, wine = ns.substring(with: m.range(at: 3))
            check(wine == "1", "\(name) is read by box64ec")
            check(range.lowerBound == Int(ns.substring(with: m.range(at: 1)))! && range.upperBound <= maxValue, "\(name) range \(range) vs env.h max \(maxValue)")
        } else if let m = bool.firstMatch(in: text, range: all) {
            check(ns.substring(with: m.range(at: 1)) == "1", "\(name) is read by box64ec")
            check(range == 0...1, "\(name) is a boolean")
        } else {
            check(false, "\(name) not in env.h")
        }
    }
    print("checked \(PerformanceProfiles.known.count) names against \(envh.path)")
} else {
    print("note: no env.h given, names not checked against Box64")
}

print(failures == 0 ? "ok: PerformanceProfiles" : "\(failures) FAILED")
exit(failures == 0 ? 0 : 1)
