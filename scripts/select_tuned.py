#!/usr/bin/env python3
"""Experiment 0, the selection: ALNS* is the configuration of the plain arm (no gap-closing component)
with the lowest mean rank over the development cells (instance x seed), ranks taken among the twenty
configurations of the arm by the lexicographic key (unplaced classes, hard cost H, objective f), ties
sharing their mean rank, a tie in the mean rank broken by the lower index.  The rule was fixed before
any run of Experiment 0 (PLAN.md).

    python3 scripts/select_tuned.py [--results results] [--bin build/gcalns]

Writes <results>/E0-tune/selected.tsv: a line "alns-star<TAB>parameters" (read by `gcalns plan`), a line
"config<TAB>cNN", and the mean rank of every configuration in both arms.  Refuses to select while a cell
is missing."""
import argparse
import glob
import json
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ttstats import key, mean_ranks  # noqa: E402

INSTANCES = ["fpmi-3", "flf-3", "ekf-3", "bf-3", "multi4-3"]
SEEDS = [201, 202, 203]
N = 20


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--results", default="results")
    ap.add_argument("--bin", default="build/gcalns")
    ap.add_argument("--quick", action="store_true", help="the reduced design of run_all.sh --quick (3 configurations, 1 seed)")
    a = ap.parse_args()
    n_cfg, seeds = (3, [201]) if a.quick else (N, SEEDS)
    base = os.path.join(a.results, "runs", "E0-tune")
    configs = {}
    for line in subprocess.run([a.bin, "configs", "--results", a.results], capture_output=True, text=True,
                               check=True).stdout.splitlines():
        k, _, v = line.partition("\t")
        if k.startswith("c") and k[1:].isdigit():
            configs[int(k[1:])] = v
    assert sorted(configs) == list(range(N)), sorted(configs)
    configs = {c: configs[c] for c in range(n_cfg)}
    out = {}
    for arm in ("plain", "gc"):
        cells = []
        for inst in INSTANCES:
            for s in seeds:
                row = []
                for c in range(n_cfg):
                    p = os.path.join(base, inst, arm, "c%02d" % c, "s%d.json" % s)
                    if not os.path.exists(p):
                        sys.exit("missing %s: Experiment 0 is not complete" % p)
                    row.append(key(json.load(open(p))))
                cells.append(row)
        out[arm] = mean_ranks(cells)
    best = min(range(n_cfg), key=lambda c: (out["plain"][c], c))
    path = os.path.join(a.results, "E0-tune", "selected.tsv")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write("alns-star\t%s\n" % configs[best])
        f.write("config\tc%02d\n" % best)
        f.write("# mean rank over %d cells (%d instances x %d seeds) within each arm\n" %
                (len(INSTANCES) * len(seeds), len(INSTANCES), len(seeds)))
        f.write("# config\tplain\tgc\tparameters\n")
        for c in range(n_cfg):
            f.write("c%02d\t%.3f\t%.3f\t%s\n" % (c, out["plain"][c], out["gc"][c], configs[c]))
    print("ALNS* = c%02d (mean rank %.2f): %s" % (best, out["plain"][best], configs[best]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
