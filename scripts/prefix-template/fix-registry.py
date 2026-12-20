#!/usr/bin/env python3
"""Make a freshly wineboot'ed prefix's registry machine-neutral (WiniOS bottle template).

Usage: fix-registry.py <prefix> <user> <computername> <forbidden-string>...

Edits system.reg / user.reg as text, with the wineserver stopped. Every change is listed in
docs/m2/prefix-template.md §3. Exits non-zero if any forbidden string (host name, $HOME,
build paths) is still present afterwards.
"""
import re
import sys
import time

prefix, user, computer = sys.argv[1:4]
forbidden = [f for f in sys.argv[4:] if f]
changes = []


def load(name):
    with open(f"{prefix}/{name}", encoding="utf-8") as f:
        text = f.read()
    head, _, body = text.partition("\n\n")
    blocks = body.split("\n\n") if body else []
    return head, blocks


def save(name, head, blocks):
    with open(f"{prefix}/{name}", "w", encoding="utf-8") as f:
        f.write(head + "\n\n" + "\n\n".join(b for b in blocks if b.strip()) + ("\n" if blocks else ""))


def key_of(block):
    m = re.match(r"\[(.*)\](?: \d+)?$", block.split("\n", 1)[0])
    return m.group(1) if m else None


def find(blocks, key):
    for i, b in enumerate(blocks):
        if key_of(b) == key:
            return i
    return -1


def esc(s):
    return s.replace("\\", "\\\\").replace('"', '\\"')


def set_value(blocks, key, name, data, why):
    """data: already formatted right-hand side, e.g. '"text"' or 'dword:00000003'."""
    lhs = "@" if name is None else f'"{esc(name)}"'
    line = f"{lhs}={data}"
    i = find(blocks, key)
    if i < 0:
        blocks.append(f"[{key}] {int(time.time())}\n{line}")
        changes.append(f"add   [{key}] {line}   ({why})")
        return
    lines = blocks[i].split("\n")
    for j, l in enumerate(lines):
        if l.startswith(lhs + "="):
            if l != line:
                changes.append(f"set   [{key}] {l} -> {data}   ({why})")
            lines[j] = line
            break
    else:
        lines.append(line)
        changes.append(f"add   [{key}] {line}   ({why})")
    blocks[i] = "\n".join(lines)


def delete_value(blocks, key, name, why):
    i = find(blocks, key)
    if i < 0:
        return
    lhs = f'"{esc(name)}"='
    lines = blocks[i].split("\n")
    keep = [l for l in lines if not l.startswith(lhs)]
    if len(keep) != len(lines):
        changes.append(f"del   [{key}] {name}   ({why})")
        blocks[i] = "\n".join(keep)


def sz(s):
    return f'"{esc(s)}"'


# ------------------------------------------------------------------ system.reg (HKLM)
head, blocks = load("system.reg")
CCS = "System\\\\ControlSet001"   # CurrentControlSet is a link to ControlSet001

set_value(blocks, "Software\\\\Microsoft\\\\Wow64\\\\amd64", None, sz("box64ec.dll"),
          "x64 emulator for ARM64EC processes; read by ntdll load_arm64ec_module()")

set_value(blocks, f"{CCS}\\\\Control\\\\ComputerName\\\\ComputerName", "ComputerName", sz(computer),
          "was the Mac's host name")
# Volatile in Windows/Wine, created by wineboot on every boot. Without it GetComputerName()
# fails and COMPUTERNAME is missing from the environment. Stored as a normal key here.
set_value(blocks, f"{CCS}\\\\Control\\\\ComputerName\\\\ActiveComputerName", "ComputerName", sz(computer),
          "wineboot's per-boot volatile key; never created on iOS")
set_value(blocks, f"{CCS}\\\\Services\\\\Tcpip\\\\Parameters", "Hostname", sz(computer.lower()),
          "was the Mac's host name")
set_value(blocks, f"{CCS}\\\\Services\\\\Tcpip\\\\Parameters", "Domain", sz(""),
          "was the Mac's DNS domain")
set_value(blocks, f"{CCS}\\\\Control\\\\TimeZoneInformation", "StandardName", sz("Coordinated Universal Time"),
          "was the Mac's zone; kernelbase rewrites it from the host zone at process start")
set_value(blocks, f"{CCS}\\\\Control\\\\TimeZoneInformation", "TimeZoneKeyName", sz("UTC"),
          "as above")

delete_value(blocks, "Software\\\\Microsoft\\\\Cryptography", "MachineGuid",
             "random per prefix; advapi32 recreates it on first use, so every bottle gets its own")
delete_value(blocks, "Software\\\\Microsoft\\\\SQMClient", "MachineId",
             "random per prefix (wineboot); the app may write a fresh GUID per bottle")
delete_value(blocks, "Software\\\\Microsoft\\\\Windows\\\\CurrentVersion\\\\RunServices", "winemenubuilder",
             "boot-time child process; desktop menu integration has no meaning on iOS")

# mountmgr gives every volume that happens to be mounted on the Mac during wineboot (disk
# images, the device-pairing image, USB sticks) a drive letter and records its type here;
# the dosdevices links are removed by build-prefix-template.sh, these values were left behind.
for letter in "defghijklmnopqrstuvwxyz":
    delete_value(blocks, "Software\\\\Wine\\\\Drives", f"{letter}:",
                 "drive for a volume mounted on the build Mac")

# Services that services.exe would start at boot. Each runs in a child process
# (winedevice.exe / svchost.exe / plugplay.exe). Make them demand-start.
for i, b in enumerate(blocks):
    k = key_of(b)
    if not k or not re.fullmatch(re.escape(CCS) + r"\\\\Services\\\\[^\\]+", k):
        continue
    m = re.search(r'^"Start"=dword:0000000([012])$', b, re.M)
    if m:
        img = re.search(r'^"ImagePath"=(?:str\(2\):)?"(.*)"$', b, re.M)
        blocks[i] = b.replace(m.group(0), '"Start"=dword:00000003')
        changes.append(f"set   [{k}] Start {m.group(1)} -> 3   (auto-start would spawn "
                       f"{img.group(1) if img else '?'})")

# HKLM\HARDWARE is volatile and rebuilt by wineboot on every boot from the real CPU / SMBIOS.
# Minimal, device-neutral stand-in so readers of CentralProcessor\0 find something.
HW = "HARDWARE\\\\Description\\\\System"
set_value(blocks, HW, "Identifier", sz("ARM processor family"), "wineboot per-boot key, neutral value")
set_value(blocks, f"{HW}\\\\CentralProcessor\\\\0", "Identifier", sz("ARMv8 (64-bit) Family 8 Model 0 Revision 0"),
          "wineboot per-boot key, neutral value")
set_value(blocks, f"{HW}\\\\CentralProcessor\\\\0", "ProcessorNameString", sz("Apple ARM64"),
          "wineboot per-boot key, neutral value")
set_value(blocks, f"{HW}\\\\CentralProcessor\\\\0", "VendorIdentifier", sz("Apple"),
          "wineboot per-boot key, neutral value")
set_value(blocks, f"{HW}\\\\CentralProcessor\\\\0", "FeatureSet", "dword:00000000",
          "wineboot per-boot key, neutral value")
save("system.reg", head, blocks)

# ------------------------------------------------------------------ user.reg (HKCU)
head, blocks = load("user.reg")
VE = "Volatile Environment"
if find(blocks, VE) < 0:
    profile = f"C:\\users\\{user}"
    for n, v in [("APPDATA", profile + "\\AppData\\Roaming"), ("CLIENTNAME", "Console"),
                 ("HOMEDRIVE", "C:"), ("HOMEPATH", f"\\users\\{user}"), ("HOMESHARE", ""),
                 ("LOCALAPPDATA", profile + "\\AppData\\Local"), ("SESSIONNAME", "Console"),
                 ("USERNAME", user), ("USERPROFILE", profile)]:
        set_value(blocks, VE, n, sz(v), "wineboot per-boot key; never created on iOS")
set_value(blocks, "Software\\\\Wine\\\\DllOverrides", "winemenubuilder.exe", sz(""),
          "disabled: shell32 spawns it whenever a shortcut / file association is written")
set_value(blocks, VE, "LOGONSERVER", sz("\\\\" + computer), "was the Mac's host name")
set_value(blocks, VE, "USERDOMAIN", sz(computer), "was the Mac's host name")
save("user.reg", head, blocks)

for c in changes:
    print(c)

bad = 0
for name in ("system.reg", "user.reg", "userdef.reg"):
    with open(f"{prefix}/{name}", encoding="utf-8") as f:
        text = f.read()
    for s in forbidden:
        for variant in {s, s.replace("/", "\\\\"), s.upper(), s.lower()}:
            if variant and variant in text:
                print(f"error: {name} still contains {variant!r}", file=sys.stderr)
                bad += 1
sys.exit(1 if bad else 0)
