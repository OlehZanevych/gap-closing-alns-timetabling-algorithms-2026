#!/usr/bin/env python3
"""Compare a rerun with the published records.

    python3 scripts/compare_results.py results results-rerun

Records are matched by their path under runs/.  Two kinds of comparison:

* Experiment 4 (I_m) stops on a candidate budget or on reaching f = 0, never on the clock (its time limit is a
  safety net that no published run reached), so its runs are deterministic: the objective, the number of
  candidates and the number of operator draws must be equal, run for run.  Any difference is an error.
* Every other experiment stops on a wall-clock budget, and the annealing temperature follows the elapsed
  fraction of the budget, so a run depends on the speed of the machine and cannot be reproduced exactly.
  For each cell (experiment, instance, configuration) the script reports the published and rerun medians of
  the objective and the share of rerun runs inside the published range; it flags cells whose rerun median
  lies outside the published range.  Flags are reported, not treated as errors.

Every record of the published directory must have a counterpart in the rerun and the other way round; a
record present on one side only is listed and makes the comparison fail.  For a partial rerun (--quick,
--only, --skip-itc), pass --partial: records absent from the rerun are then counted, not treated as errors,
and the comparison covers the common records only.  Standard library only.
"""
import collections
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ttstats import key, median_key  # noqa: E402


def records(root):
    out = {}
    base = os.path.join(root, "runs")
    for d, _, fs in os.walk(base):
        for f in fs:
            if f.endswith(".json"):
                p = os.path.join(d, f)
                out[os.path.relpath(p, base)] = json.load(open(p))
    return out


def main():
    args = [x for x in sys.argv[1:] if x != "--partial"]
    partial = "--partial" in sys.argv[1:]
    if len(args) != 2:
        sys.exit(__doc__)
    a, b = records(args[0]), records(args[1])
    common = sorted(set(a) & set(b))
    only_a, only_b = sorted(set(a) - set(b)), sorted(set(b) - set(a))
    print("%d published records, %d rerun records, %d in both" % (len(a), len(b), len(common)))
    errors = 0
    if only_b:
        print("%d rerun records have no published counterpart, e.g. %s" % (len(only_b), only_b[0]))
        errors += len(only_b)
    if only_a:
        print("%d published records are missing from the rerun, e.g. %s%s" %
              (len(only_a), only_a[0], " (allowed: --partial)" if partial else ""))
        if not partial:
            errors += len(only_a)
    cells = collections.defaultdict(lambda: ([], []))
    for rel in common:
        ra, rb = a[rel], b[rel]
        if rel.startswith("E4-holes/"):
            fields = [("objective", lambda r: r["score"]["objective"]), ("candidates", lambda r: r["evaluations"]),
                      ("draws", lambda r: r["stats"]["draws"])]
            for name, get in fields:
                if get(ra) != get(rb):
                    print("DIFFERS %s: %s %s -> %s" % (rel, name, get(ra), get(rb)))
                    errors += 1
            continue
        cell = os.path.dirname(rel)
        cells[cell][0].append(key(ra))
        cells[cell][1].append(key(rb))
    flagged = 0
    for cell in sorted(cells):
        pa, pb = cells[cell]
        lo, hi = min(pa), max(pa)
        inside = sum(1 for k in pb if lo <= k <= hi)
        mb = median_key(pb)
        flag = not (lo <= mb <= hi)
        flagged += flag
        print("%-60s published median %-28s rerun median %-28s %d/%d inside%s" %
              (cell, median_key(pa), mb, inside, len(pb), "  FLAG" if flag else ""))
    e4 = sum(1 for r in common if r.startswith("E4-holes/"))
    print("Experiment 4: %d runs compared exactly; other experiments: %d cells, %d flagged; %d errors" %
          (e4, len(cells), flagged, errors))
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
