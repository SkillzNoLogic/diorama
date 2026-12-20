#!/usr/bin/env python3
"""Make a freshly wineboot'ed prefix's registry machine-neutral (WiniOS bottle template).

Usage: fix-registry.py <prefix> <user> <computername> <forbidden-string>...

Edits system.reg / user.reg as text, with the wineserver stopped. Every change is listed in
docs/m2/prefix-template.md §3. Exits non-zero if any forbidden string (host name, $HOME,
build paths) is still present afterwards, or if a window metric is implausible.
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


def hex_span(block, name):
    """(start, end) of the text of a hex value (all its continuation lines), or None."""
    m = re.search(r'^"%s"=hex(?:\([0-9a-f]+\))?:(?:.*\\\n)*.*$' % re.escape(esc(name)), block, re.M)
    return m.span() if m else None


def get_hex(blocks, key, name):
    i = find(blocks, key)
    span = hex_span(blocks[i], name) if i >= 0 else None
    if not span:
        return None
    text = blocks[i][span[0]:span[1]].split(":", 1)[1]
    return bytes(int(t, 16) for t in re.findall(r"\b[0-9a-f]{2}\b", text))


def patch_hex_int32(blocks, key, name, offset, value, why):
    """Overwrites a little-endian int32 inside a hex value, keeping the line layout."""
    i = find(blocks, key)
    span = hex_span(blocks[i], name) if i >= 0 else None
    if not span:
        return
    text = blocks[i][span[0]:span[1]]
    head_len = text.index(":") + 1
    toks = [(m.start() + head_len, m.group()) for m in re.finditer(r"\b[0-9a-f]{2}\b", text[head_len:])]
    old = int.from_bytes(bytes(int(t, 16) for _, t in toks[offset:offset + 4]), "little", signed=True)
    if old == value:
        return
    chars = list(text)
    for (pos, _), b in zip(toks[offset:offset + 4], value.to_bytes(4, "little", signed=True)):
        chars[pos:pos + 2] = f"{b:02x}"
    blocks[i] = blocks[i][:span[0]] + "".join(chars) + blocks[i][span[1]:]
    changes.append(f"set   [{key}] {name} +{offset}: {old} -> {value}   ({why})")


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
# Caption and menu heights. The host Wine that runs wineboot is built without FreeType, so
# no font can be selected, NtGdiGetTextMetricsW fails and win32u's normalize_nonclientmetrics()
# takes max(stored height, 2 + tmHeight) with tmHeight read from an uninitialised TEXTMETRICW.
# uxtheme reads the metrics that way while it activates the theme and writes them back, which
# bakes the garbage (147 in one run, 114 in another) into the registry in two places. win32u
# only ever raises the stored height, so every title bar and menu bar would be that tall.
# Put back what the same wineboot writes when fonts work (checked with the font-enabled
# host, build/wine-host-fonts): the theme's sizes (dlls/aero.msstyles: CaptionBarHeight = 25,
# SMCaptionBarHeight = 17) and win32u's default menu height (-270 twips = 18 px).
WM = "Control Panel\\\\Desktop\\\\WindowMetrics"
FONTLESS = "garbage from the font-less host Wine; value of a wineboot with fonts"
if find(blocks, WM) >= 0:
    for n, v in (("CaptionHeight", 25), ("SmCaptionHeight", 17), ("MenuHeight", 18)):
        set_value(blocks, WM, n, sz(str(v)), FONTLESS)
# uxtheme's backup of the metrics from before the theme (restored when theming is turned
# off): a NONCLIENTMETRICSW with the same three fields, here the win32u defaults.
TM = "Software\\\\Microsoft\\\\Windows\\\\CurrentVersion\\\\ThemeManager"
NCM_SIZE, NCM_CAPTION_HEIGHT, NCM_SMCAPTION_HEIGHT, NCM_MENU_HEIGHT = 504, 20, 120, 220
ncm = get_hex(blocks, TM, "NonClientMetrics")
if ncm is not None:
    if len(ncm) != NCM_SIZE or int.from_bytes(ncm[:4], "little") != NCM_SIZE:
        print(f"error: ThemeManager NonClientMetrics is not a NONCLIENTMETRICSW ({len(ncm)} bytes)", file=sys.stderr)
        sys.exit(1)
    for off, v in ((NCM_CAPTION_HEIGHT, 18), (NCM_SMCAPTION_HEIGHT, 15), (NCM_MENU_HEIGHT, 18)):
        patch_hex_int32(blocks, TM, "NonClientMetrics", off, v, FONTLESS)

# Nothing else in WindowMetrics depends on fonts (same values with and without them), but
# check the whole key so that the next host-side surprise fails the build instead of
# reaching a phone: sizes are pixels (positive) or twips (negative), fonts are LOGFONTWs
# with a height in points.
metric_errors = []
i = find(blocks, WM)
if i >= 0:
    for l in blocks[i].split("\n"):
        m = re.match(r'"(\w+)"="(-?\d+)"$', l)
        if not m:
            continue
        n, v = m.group(1), int(m.group(2))
        limit = (-1500, 0) if "Spacing" in n else (-600, 40)
        if n != "IconTitleWrap" and not limit[0] <= v <= limit[1]:
            metric_errors.append(f"{n} = {v}")
    for n in ("CaptionFont", "SmCaptionFont", "MenuFont", "StatusFont", "MessageFont", "IconFont"):
        lf = get_hex(blocks, WM, n)
        if lf is None:
            continue
        height = int.from_bytes(lf[:4], "little", signed=True) if len(lf) == 92 else 0
        weight = int.from_bytes(lf[16:20], "little") if len(lf) == 92 else 0
        face = lf[28:92].decode("utf-16-le").split("\0")[0] if len(lf) == 92 else ""
        if not (len(lf) == 92 and 6 <= abs(height) <= 24 and 100 <= weight <= 900 and face):
            metric_errors.append(f"{n} = LOGFONT height {height} weight {weight} face {face!r} ({len(lf)} bytes)")
ncm = get_hex(blocks, TM, "NonClientMetrics")
if ncm is not None:
    for n, off in (("iBorderWidth", 4), ("iScrollWidth", 8), ("iScrollHeight", 12), ("iCaptionWidth", 16),
                   ("iCaptionHeight", 20), ("iSmCaptionWidth", 116), ("iSmCaptionHeight", 120),
                   ("iMenuWidth", 216), ("iMenuHeight", 220)):
        v = int.from_bytes(ncm[off:off + 4], "little", signed=True)
        if not 1 <= v <= 40:
            metric_errors.append(f"ThemeManager NonClientMetrics {n} = {v}")

set_value(blocks, VE, "LOGONSERVER", sz("\\\\" + computer), "was the Mac's host name")
set_value(blocks, VE, "USERDOMAIN", sz(computer), "was the Mac's host name")
save("user.reg", head, blocks)

for c in changes:
    print(c)

bad = 0
for e in metric_errors:
    print(f"error: user.reg has an implausible window metric: {e}", file=sys.stderr)
    bad += 1
for name in ("system.reg", "user.reg", "userdef.reg"):
    with open(f"{prefix}/{name}", encoding="utf-8") as f:
        text = f.read()
    for s in forbidden:
        for variant in {s, s.replace("/", "\\\\"), s.upper(), s.lower()}:
            if variant and variant in text:
                print(f"error: {name} still contains {variant!r}", file=sys.stderr)
                bad += 1
sys.exit(1 if bad else 0)
