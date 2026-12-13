#!/usr/bin/env python3
"""Diagnostics of the final schedules of Experiment 1, computed from the saved schedules (sNN.sol.gz).

    python3 scripts/diagnose_schedules.py [--bin build/gcalns] [--results results] [--draws 200]

For every run: `gcalns windows` on its final schedule (gaps as maximal idle stretches per person, day and
calendar week, and how many of them have a fixed class immediately before or after them; days whose classes
are all fixed).  For every GC-ALNS run in addition: `gcalns closure-coverage` at the ruin sizes the run drew
(k uniform in [lnsMin, round(lnsSqrt sqrt(movable))]), i.e. how often the one-day and two-day closure
selectors removed all of the person's own classes and the whole set of Propositions 3 and 4, over all draws
and over the draws whose focal person has an idle bell on the source day (the selectors draw a class from a
bucket with an idle period and then one of its persons, who need not have one), and how often the two-day
selector found no other occupied day and reused the source day.  These are probes of final schedules, not
of the live search.

Writes <results>/E1-schedule-diagnostics.csv (one line per run), which analyse.py reads.  Deterministic:
the coverage draws use fixed seeds.  Standard library only."""
import argparse
import csv
import glob
import gzip
import json
import os
import subprocess
import tempfile

COLS = ["instance", "config", "seed", "kind", "buckets", "gaps", "gaps_next_to_fixed", "anchored_buckets",
        "all_fixed_buckets", "idle_bells_both_weeks", "idle_bells_one_week"]
COV = ["instance", "config", "seed", "selector", "kmin", "kmax", "draws", "with_gap", "own_full", "all_full",
       "own_full_with_gap", "all_full_with_gap", "same_day", "mean_victims", "mean_closure_set"]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", default="build/gcalns")
    ap.add_argument("--results", default="results")
    ap.add_argument("--draws", type=int, default=200)
    a = ap.parse_args()
    rows, cov = [], []
    recs = sorted(glob.glob(os.path.join(a.results, "runs", "E1-compare", "*", "*", "s*.json")))
    with tempfile.TemporaryDirectory() as tmp:
        for p in recs:
            r = json.load(open(p))
            # a fresh run writes sNN.sol; the published archive keeps it gzipped (sNN.sol.gz)
            sol = p[:-5] + ".sol"
            if os.path.exists(sol + ".gz"):
                plain = os.path.join(tmp, "s.sol")
                with gzip.open(sol + ".gz", "rb") as f, open(plain, "wb") as g:
                    g.write(f.read())
            elif os.path.exists(sol):
                plain = sol
            else:
                raise SystemExit("missing schedule %s(.gz)" % sol)
            inst, cfg = p.split(os.sep)[-3], p.split(os.sep)[-2]
            w = json.loads(subprocess.run([a.bin, "windows", r["instance"], plain], capture_output=True, text=True,
                                          check=True).stdout)["windows"]
            for kind in ("lecturers", "groups"):
                rows.append([inst, cfg, r["seed"], kind] + [w[kind][c] for c in COLS[4:]])
            if cfg == "gc-alns":
                kmin = r["params"].get("lnsMin", "3")
                c = r["params"].get("lnsSqrt", "0.55")
                out = json.loads(subprocess.run([a.bin, "closure-coverage", r["instance"], plain, "--kmin", kmin,
                                                 "--ksqrt", c, "--draws", str(a.draws), "--seed", str(r["seed"])],
                                                capture_output=True, text=True, check=True).stdout)
                for sel in ("one_day", "two_day"):
                    o = out[sel]
                    cov.append([inst, cfg, r["seed"], sel, out["kmin"], out["kmax"], o["draws"], o["with_gap"],
                                o["own_full"], o["all_full"], o["own_full_with_gap"], o["all_full_with_gap"],
                                o["same_day"], "%.3f" % o["mean_victims"], "%.3f" % o["mean_closure_set"]])
    with open(os.path.join(a.results, "E1-schedule-diagnostics.csv"), "w", newline="") as f:
        csv.writer(f).writerows([COLS] + rows)
    with open(os.path.join(a.results, "E1-closure-coverage.csv"), "w", newline="") as f:
        csv.writer(f).writerows([COV] + cov)
    print("diagnostics of %d schedules; closure coverage of %d GC-ALNS schedules" % (len(recs), len(cov) // 2))


if __name__ == "__main__":
    main()
