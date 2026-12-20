#!/usr/bin/env python3
"""Maintenance helper: write the reference checksums into perf.c's test table.

  PERF_VERBOSE=1 PERF_MS=20 tests/perf/host-run.sh perf-aarch64.exe | python3 tests/perf/fill-expect.py

Reads "[perf] # <name> checksum <hex>" lines from stdin and sets the last field of every
PERF_CHECK row of tests/perf/perf.c. Only needed after a test's workload was changed; then
rebuild and check that every architecture still agrees (docs/perf/benchmarks.md).
"""
import os, re, sys
sums = dict(re.findall(r"^\[perf\] # (\S+) checksum ([0-9a-f]{16})", sys.stdin.read(), re.M))
path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "perf.c")
src = open(path).read()
def fix(m):
    name = m.group(2)
    if "PERF_CHECK" not in m.group(3): return m.group(0)
    if name not in sums: sys.exit(f"no checksum for {name} in the input")
    return f"{m.group(1)}{m.group(3)}0x{sums[name]}ull }},"
new, n = re.subn(r'^(    \{ "(\w+)",)(.*,\s*)(?:0|0x[0-9a-f]{16}ull) \},$', fix, src, flags=re.M)
open(path, "w").write(new)
print(f"{n} rows, {sum(1 for l in new.splitlines() if 'PERF_CHECK,' in l or 'PERF_CHECK |' in l or '| PERF_CHECK' in l)} with PERF_CHECK")
