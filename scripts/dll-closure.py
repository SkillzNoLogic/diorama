#!/usr/bin/env python3
"""Print the Wine builtin modules a set of PE files needs (transitive imports).

Usage: dll-closure.py [--wine-build DIR] [--readobj PATH] [--seed a.dll,b.dll] [--why] root.exe [root.dll ...]

Follows normal imports, delay imports and export forwarders ("NTDLL.RtlFoo") of every module
found in the Wine build tree (<build>/dlls/<name>/aarch64-windows/<name>). api-ms-win-* / ext-ms-*
names are resolved by apisetschema at run time and are skipped here: their hosts are in the
closure through the real imports of the modules that implement them. Names with no builtin in
the build tree are reported on stderr as "missing".
Output: one module file name per line, lower case, sorted.
"""
import argparse, os, re, subprocess, sys

ap = argparse.ArgumentParser()
ap.add_argument("--wine-build", default=os.path.join(os.path.dirname(__file__), "..", "build", "wine-ios"))
ap.add_argument("--readobj", default=os.path.join(os.path.dirname(__file__), "..", "vendor", "llvm-mingw", "bin", "llvm-readobj"))
ap.add_argument("--seed", default="")
ap.add_argument("--why", action="store_true", help="print 'module <- first importer' instead of the bare name")
ap.add_argument("roots", nargs="*")
a = ap.parse_args()

def builtin(name):
    name = name.lower()
    p = os.path.join(a.wine_build, "dlls", name, "aarch64-windows", name)
    if os.path.exists(p): return p
    base = os.path.splitext(name)[0]
    p = os.path.join(a.wine_build, "dlls", base, "aarch64-windows", name)
    if os.path.exists(p): return p
    p = os.path.join(a.wine_build, "programs", base, "aarch64-windows", name)
    return p if os.path.exists(p) else None

def deps(path):
    out = subprocess.run([a.readobj, "--coff-imports", "--coff-exports", path],
                         capture_output=True, text=True, errors="replace").stdout
    names = set()
    for m in re.finditer(r"^\s*Name: (\S+\.(?:dll|drv|exe|ocx|cpl|sys|acm|ax))\s*$", out, re.M | re.I):
        names.add(m.group(1).lower())
    for m in re.finditer(r"^\s*ForwardedTo: ([^.\s]+)\.", out, re.M):
        names.add(m.group(1).lower() + ".dll")
    return names

seen, why, missing = {}, {}, {}
todo = []
for r in a.roots:
    for d in deps(r): todo.append((d, os.path.basename(r)))
for s in filter(None, a.seed.split(",")): todo.append((s.lower(), "seed"))
while todo:
    name, frm = todo.pop()
    if name in seen or name in missing: continue
    if name.startswith(("api-ms-", "ext-ms-")): continue
    p = builtin(name)
    if not p:
        missing[name] = frm; continue
    seen[name] = p; why[name] = frm
    for d in deps(p): todo.append((d, name))
for n in sorted(seen):
    print(f"{n} <- {why[n]}" if a.why else n)
for n in sorted(missing):
    print(f"missing: {n} (wanted by {missing[n]})", file=sys.stderr)
