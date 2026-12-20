#!/usr/bin/env python3
"""Side-by-side table of perf / perfgui results.

    tests/perf/compare.py [--md] [--abs] [label=]FILE [label=]FILE ...

Each FILE is anything that contains the programs' "[perf] <name> <value> <unit>" lines: the
output of tests/perf/host-run.sh, or a device log (build/wine.log pulled by
scripts/device-jit-test.sh; copy it somewhere after each run, the next run overwrites it).
The first file is the reference: its values are printed, the others as a percentage of it
(--abs prints their values instead). The last row is the geometric mean of the percentages.
--md prints a Markdown table. Lines "[perf] # ..." (comments, checksum mismatches) are
counted and reported below the table. Docs: docs/perf/benchmarks.md
"""
import math
import os
import re
import sys

LINE = re.compile(r'\[perf\] ([A-Za-z_][A-Za-z_0-9]*) ([0-9]+(?:\.[0-9]+)?) (\S+)')
SKIP = {'total', 'arch', 'gui'}


def load(path):
    values, order, notes, done = {}, [], [], False
    with open(path, errors='replace') as f:
        for line in f:
            if '[perf] #' in line:
                if 'MISMATCH' in line or 'skipped' in line:
                    notes.append(line[line.index('[perf] #'):].strip())
                continue
            if '[perf] done' in line:
                done = True
            m = LINE.search(line)
            if m and m.group(1) not in SKIP and m.group(1) not in values:
                values[m.group(1)] = (float(m.group(2)), m.group(3))
                order.append(m.group(1))
    return values, order, notes, done


def fmt(v):
    if v >= 1e6:
        return '%.2f M' % (v / 1e6)
    if v >= 1e4:
        return '%.1f k' % (v / 1e3)
    return '%.1f' % v


def main(argv):
    md = '--md' in argv
    absolute = '--abs' in argv
    args = [a for a in argv if not a.startswith('--')]
    if not args:
        sys.stderr.write(__doc__)
        return 2
    runs = []
    for a in args:
        label, _, path = a.rpartition('=') if '=' in a and not os.path.exists(a) else ('', '', a)
        label = label or os.path.splitext(os.path.basename(path))[0]
        runs.append((label, ) + load(path))
    ref_label, ref, order, _, _ = runs[0]
    for _, values, o, _, _ in runs[1:]:        # tests the reference run does not have
        order += [n for n in o if n not in order]
    head = ['test', 'unit', ref_label] + [r[0] for r in runs[1:]]
    rows, logs = [], [[] for _ in runs[1:]]
    for name in order:
        unit = next((r[1][name][1] for r in runs if name in r[1]), '')
        row = [name, unit, fmt(ref[name][0]) if name in ref else '-']
        for i, (_, values, _, _, _) in enumerate(runs[1:]):
            if name not in values:
                row.append('-')
            elif absolute or name not in ref or ref[name][0] <= 0:
                row.append(fmt(values[name][0]))
            else:
                ratio = values[name][0] / ref[name][0]
                row.append('%.1f%%' % (100 * ratio) if ratio < 0.1 else '%.0f%%' % (100 * ratio))
                if ratio > 0:
                    logs[i].append(math.log(ratio))
        rows.append(row)
    if not absolute:
        rows.append(['geometric mean', '', '100%'] +
                    ['%.0f%%' % (100 * math.exp(sum(l) / len(l))) if l else '-' for l in logs])
    if md:
        print('| ' + ' | '.join(head) + ' |')
        print('|' + '|'.join(['---', '---'] + ['---:'] * (len(head) - 2)) + '|')
        for row in rows:
            print('| ' + ' | '.join(row) + ' |')
    else:
        widths = [max(len(str(r[i])) for r in [head] + rows) for i in range(len(head))]
        for row in [head] + rows:
            print('  '.join(str(c).ljust(w) if i < 2 else str(c).rjust(w)
                            for i, (c, w) in enumerate(zip(row, widths))))
    for label, values, _, notes, done in runs:
        if not done:
            print('note: %s has no "[perf] done" line (%d tests): the run was cut off' % (label, len(values)))
        for n in notes:
            print('note: %s: %s' % (label, n))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
