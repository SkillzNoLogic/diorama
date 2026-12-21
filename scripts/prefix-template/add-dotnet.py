#!/usr/bin/env python3
"""The .NET Framework files and registry keys of a WiniOS bottle (docs/m4/dotnet.md).

Wine Mono itself is not copied into bottles: the app links C:\\windows\\mono\\mono-2.0 to the
copy in its bundle at every launch (App/Runtime/wi_wine.c refresh_mono). What a bottle needs
besides that is small: the registry keys and C:\\windows\\Microsoft.NET files that Wine Mono's
support MSI would install (programs and mscoree look for them), here without running the MSI.

  add-dotnet.py overlay <dir> [--mono DIR] [--wine-build DIR]
      writes <dir>/drive_c/windows/Microsoft.NET/Framework64/... and <dir>/system.reg.add: the
      64-bit half of support/winemono-support.cab, plus "Wine placeholder DLL" stubs for the
      fake DLLs of support/dotnetfakedlls.inf [FakeDlls64] (fusion.dll, ...), made from the
      builtins of the Wine build (scripts/prefix-template/mkplaceholder.py). The app bundles
      this as wine/share/wine/mono/prefix (scripts/stage-wine-mono.sh).
  add-dotnet.py apply <prefix> [--overlay DIR | --mono DIR --wine-build DIR]
      what the app does for a bottle that lacks the keys: copies the overlay's files that the
      prefix doesn't have and appends system.reg.add to <prefix>/system.reg, unless system.reg
      already has the NDP\\v4\\Full key. Used for the prefix template and the Mac tests.
"""
import argparse, glob, os, shutil, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
REG = os.path.join(HERE, "dotnet-system.reg")
MARKER = b"[Software\\\\Microsoft\\\\NET Framework Setup\\\\NDP\\\\v4\\\\Full]"
sys.path.insert(0, HERE)
import mkplaceholder  # noqa: E402


def default_mono():
    dirs = sorted(glob.glob(os.path.join(ROOT, "vendor", "wine-mono-*.*.[0-9]")))
    return dirs[-1] if dirs else None


def fake_dlls(inf):
    """[FakeDlls64] of dotnetfakedlls.inf: (dir relative to C:\\windows, file name)."""
    out, section = [], None
    for line in open(inf, encoding="utf-8", errors="replace"):
        line = line.strip()
        if line.startswith("["):
            section = line.strip("[]").lower()
        elif section == "fakedlls64" and line and not line.startswith(";"):
            dirid, sub, name = [p.strip() for p in line.split(",")]
            assert dirid == "10", line
            out.append((sub.replace("\\", "/"), name))
    return out


def builtin(wine_build, name):
    base = os.path.splitext(name)[0]
    for kind in ("dlls", "programs"):
        p = os.path.join(wine_build, kind, base, "aarch64-windows", name)
        if os.path.exists(p):
            return p
    return None


def make_overlay(out, mono, wine_build):
    support = os.path.join(mono, "support")
    win = os.path.join(out, "drive_c", "windows")
    os.makedirs(win, exist_ok=True)
    # the cab holds Microsoft.NET/Framework{,64}/...: only the 64-bit half (no 32-bit programs yet)
    subprocess.run(["tar", "-x", "-C", win, "-f", os.path.join(support, "winemono-support.cab"),
                    "Microsoft.NET/Framework64"], check=True)
    made, missing = [], []
    for sub, name in fake_dlls(os.path.join(support, "dotnetfakedlls.inf")):
        src = builtin(wine_build, name)
        if not src:
            missing.append(name)
            continue
        dst = os.path.join(win, sub, name)
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copyfile(src, dst)
        if mkplaceholder.convert(dst) is None:
            sys.exit("error: %s is not a Wine builtin" % src)
        made.append(sub + "/" + name)
    shutil.copyfile(REG, os.path.join(out, "system.reg.add"))
    for root, dirs, files in os.walk(out):   # deterministic times: copies compare equal
        for f in files:
            os.utime(os.path.join(root, f), (1797811200, 1797811200))
    return made, missing


def apply(prefix, overlay):
    copied = 0
    src_c = os.path.join(overlay, "drive_c")
    for root, dirs, files in os.walk(src_c):
        rel = os.path.relpath(root, src_c)
        dst_dir = os.path.join(prefix, "drive_c", rel)
        os.makedirs(dst_dir, exist_ok=True)
        for f in files:
            dst = os.path.join(dst_dir, f)
            if not os.path.lexists(dst):
                shutil.copy2(os.path.join(root, f), dst)
                copied += 1
    reg = os.path.join(prefix, "system.reg")
    data = open(reg, "rb").read()
    added = False
    if MARKER not in data:
        add = open(os.path.join(overlay, "system.reg.add"), "rb").read()
        with open(reg, "ab") as f:
            f.write((b"" if data.endswith(b"\n") else b"\n") + b"\n" + add)
        added = True
    return copied, added


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("mode", choices=["overlay", "apply"])
    ap.add_argument("target")
    ap.add_argument("--overlay")
    ap.add_argument("--mono", default=default_mono())
    ap.add_argument("--wine-build", default=os.path.join(ROOT, "build", "wine-ios"))
    a = ap.parse_args()
    if a.mode == "overlay" or not a.overlay:
        if not a.mono or not os.path.isdir(os.path.join(a.mono, "support")):
            sys.exit("error: no Wine Mono (scripts/bootstrap-wine-mono.sh), or give --mono")
        if not os.path.isdir(os.path.join(a.wine_build, "dlls")):
            sys.exit("error: no Wine build at %s (--wine-build)" % a.wine_build)
    if a.mode == "overlay":
        if os.path.exists(a.target):
            shutil.rmtree(a.target)
        made, missing = make_overlay(a.target, a.mono, a.wine_build)
        print("dotnet overlay: %d placeholder files (%s)%s" % (len(made), ", ".join(sorted(set(os.path.basename(m) for m in made))),
              ("; no builtin for " + ", ".join(missing)) if missing else ""))
        return
    tmp = None
    overlay = a.overlay
    if not overlay:
        tmp = tempfile.mkdtemp()
        overlay = os.path.join(tmp, "overlay")
        make_overlay(overlay, a.mono, a.wine_build)
    try:
        copied, added = apply(a.target, overlay)
    finally:
        if tmp:
            shutil.rmtree(tmp)
    print("dotnet: %d files copied, registry keys %s" % (copied, "added" if added else "already there"))


if __name__ == "__main__":
    main()
