#!/usr/bin/env python3
"""Lists and licence texts for the crates in libidevice_ffi.a (scripts/bootstrap-idevice.sh).

usage: idevice-notices.py metadata.json linked.txt used.txt <idevice source> <out dir>

Writes idevice-crates.txt and idevice-licenses.txt, and prints the packages that run code
while building. Fails if a crate has no known licence, or one that isn't on the list below.
"""
import json
import pathlib
import sys

ALLOWED = {"MIT", "Apache-2.0", "ISC", "BSD-2-Clause", "BSD-3-Clause", "Unicode-3.0", "Zlib", "Unlicense", "0BSD",
           "BSL-1.0", "MPL-2.0", "CC0-1.0", "MIT-0", "CDLA-Permissive-2.0", "LGPL-2.1-or-later",
           "Apache-2.0 WITH LLVM-exception"}

meta_path, linked_path, used_path, src, out = sys.argv[1:6]
meta = json.load(open(meta_path))
src, out = pathlib.Path(src).resolve(), pathlib.Path(out)


def names(path):
    got = set()
    for line in open(path):
        part = line.split()
        if len(part) >= 2:
            got.add((part[0], part[1].lstrip("v")))
    return got


linked, used = names(linked_path), names(used_path)
packages = {(p["name"], p["version"]): p for p in meta["packages"]}
bad, rows, texts, active = [], [], {}, []
for key in sorted(used):
    p = packages[key]
    kinds = {k for t in p["targets"] for k in t["kind"]}
    if kinds & {"custom-build", "proc-macro"}:
        active.append(f"{key[0]} {key[1]}: {', '.join(sorted(kinds & {'custom-build', 'proc-macro'}))}  {pathlib.Path(p['manifest_path']).parent}")
    if key not in linked or "proc-macro" in kinds:
        continue
    folder = pathlib.Path(p["manifest_path"]).parent
    licence = p.get("license") or ("MIT" if folder.is_relative_to(src) else None)
    alternatives = [a.strip(" ()") for a in (licence or "?").replace("/", " OR ").split(" OR ")]
    if not any(all(x.strip(" ()") in ALLOWED for x in a.split(" AND ")) for a in alternatives):
        bad.append(f"{key[0]} {key[1]}: {licence}")
    rows.append(f"{key[0]} {key[1]}  {licence}  {p.get('repository') or ''}".rstrip())
    files = sorted(f for f in folder.iterdir() if f.is_file()
                   and f.name.upper().startswith(("LICENSE", "LICENCE", "COPYING", "NOTICE", "COPYRIGHT", "UNLICENSE")))
    if folder.is_relative_to(src):
        files = [src / "LICENSE.txt"]
    body = [f.read_text("utf-8", "replace").strip() for f in files]
    if not body:
        body = [f"(The crate has no licence file; its manifest says {licence}. Authors: {', '.join(p.get('authors') or []) or 'see the repository'})"]
    for text in body:
        # Many crates have the same text with other line breaks.
        same = " ".join(text.split())
        texts.setdefault(same, (text, []))[1].append(f"{key[0]} {key[1]}")

(out / "idevice-crates.txt").write_text("\n".join(rows) + "\n")
with open(out / "idevice-licenses.txt", "w") as f:
    f.write("The JIT helper contains idevice and these Rust crates:\n\n" + "\n".join(rows) + "\n")
    f.write("\nIt also contains the Rust standard library (MIT or Apache-2.0, https://github.com/rust-lang/rust).\n")
    for text, users in texts.values():
        f.write("\n" + "=" * 78 + "\n" + ", ".join(users) + "\n" + "-" * 78 + "\n" + text + "\n")
print(f"{len(rows)} crates in the library. Packages that run code while building:")
print("\n".join("  " + a for a in active))
if bad:
    sys.exit("error: licences to check by hand:\n  " + "\n  ".join(bad))
