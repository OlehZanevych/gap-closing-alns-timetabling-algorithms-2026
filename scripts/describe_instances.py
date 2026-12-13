#!/usr/bin/env python3
"""Instance statistics and the configuration list, as the analysis reads them (it never runs the binary).

    python3 scripts/describe_instances.py [--bin build/gcalns] [--data data] [--results results]

Writes <results>/instances.csv (one line per generated instance: `gcalns info`) and <results>/configs.tsv
(`gcalns configs`: every named configuration with its exact parameter list)."""
import argparse
import csv
import json
import os
import subprocess

ap = argparse.ArgumentParser()
ap.add_argument("--bin", default="build/gcalns")
ap.add_argument("--data", default="data")
ap.add_argument("--results", default="results")
a = ap.parse_args()
rows = []
for d in ("dev", "test", "holes"):
    for f in sorted(os.listdir(os.path.join(a.data, d))):
        if f.endswith(".tt"):
            info = json.loads(subprocess.run([a.bin, "info", os.path.join(a.data, d, f)], capture_output=True, text=True,
                                             check=True).stdout)
            info["role"] = d
            rows.append(info)
cols = ["role", "name", "classes", "movable", "fixed", "multi_group", "alternate_week_capable", "lecturers", "groups",
        "rooms", "days", "kmax_gc", "planted_hard", "planted_unplaced", "planted_objective", "planted_pi7", "planted_pi8"]
os.makedirs(a.results, exist_ok=True)
with open(os.path.join(a.results, "instances.csv"), "w", newline="") as f:
    w = csv.DictWriter(f, fieldnames=cols, extrasaction="ignore")
    w.writeheader()
    for r in rows:
        w.writerow(r)
open(os.path.join(a.results, "configs.tsv"), "w").write(
    subprocess.run([a.bin, "configs", "--results", a.results], capture_output=True, text=True, check=True).stdout)
print("instances.csv: %d instances; configs.tsv written" % len(rows))
