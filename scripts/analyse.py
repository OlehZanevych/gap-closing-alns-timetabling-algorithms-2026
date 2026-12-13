#!/usr/bin/env python3
"""Tables, figure data and the numbers quoted in the text of the article, from the per-run records.

    python3 scripts/analyse.py [--results results] [--out DIR]

Reads <results>/runs/ (one JSON record per run, written by `gcalns run`), <results>/instances.csv and
<results>/configs.tsv, and writes into DIR/tables (LaTeX tables and tables/facts.tex, the numbers quoted in
the prose as macros) and DIR/figures (whitespace-separated data for pgfplots).  DIR defaults to the directory
above the repository when it holds the article's main.tex, and to the repository itself otherwise.  It also
writes <results>/summary.json, the hypotheses of PLAN.md with their outcomes, and one CSV per experiment
(<results>/E*.csv, one line per run) for readers who prefer a flat file.

Conventions (stated in the article):
* the quality of a run is its lexicographic key (unplaced classes, hard cost H, objective f), every value
  re-scored by the independent validator; medians of keys are lower medians, i.e. keys of actual runs;
* tests: van Elteren's stratified rank-sum test over instances, per-instance Mann-Whitney (exact up to 40
  runs) with Holm's correction within a table, Vargha-Delaney A (the probability that a run of the first
  method is better);
* ratios: geometric-mean ratio of f + 1 over runs (equal weight to every run of an instance), pooled over
  instances as the geometric mean of the per-instance ratios; reported only where every run of both methods
  is complete and free of hard violations.
A cell with missing runs is reported as missing; nothing is imputed.  Standard library only.
"""
import argparse
import collections
import csv
import glob
import json
import math
import os
import random
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ttstats as T  # noqa: E402
import run_jobs  # noqa: E402  (the record-to-job identity check)

FACULTIES = ["fpmi-11", "flf-11", "khf-11", "fkm-11", "ekf-11", "bf-11", "fekt-11", "yuf-11"]
LARGE = ["multi4-11", "multi6-11", "multi4-12", "multi6-12", "univ-11", "univ-12"]
TEST = FACULTIES + LARGE
DEV = ["fpmi-3", "flf-3", "ekf-3", "bf-3", "multi4-3"]
E1M = ["sa", "alns", "alns-star", "gc-alns"]
LABEL = {"sa": "SA", "alns": "ALNS", "alns-star": "ALNS$^{*}$", "gc-alns": "GC-ALNS", "base": "ALNS($\\theta_{\\mathrm{GC}}$)",
         "L1-shift": "+ shift", "L2-closure": "+ shift + closure", "gc-no-twoday": "+ shift + closure + pricing",
         "gc-no-pricing": "GC-ALNS $-$ pricing", "gc-no-shift": "GC-ALNS $-$ shift", "gc-no-closure": "GC-ALNS $-$ closure"}
COMPONENTS = ["pricing", "shift", "closure", "twoday"]
facts = {}
summary = {}


def fact(name, value):
    facts[name] = value


# ---- reading -------------------------------------------------------------------------------------------

EXPERIMENTS = ["E0-tune", "E1-compare", "E2-ablation", "E2x-twoday-only", "E3-weights", "E4-holes", "E5-budget",
               "E6-itc", "E6x-itc-pricing"]


def check_design(results):
    """Compare the records of every experiment with its planned jobs (<results>/jobs/EXP.tsv, as written by
    `gcalns plan EXP`): every planned record must exist and no unplanned record may be present.  Returns
    {experiment: problem} for the experiments that are not complete; an experiment without a plan counts as
    incomplete."""
    problems = {}
    marker = os.path.join(results, "jobs", "DESIGN")
    if os.path.exists(marker) and open(marker).read().strip() != "full":
        problems["design"] = "a %s design (%s), not the design of the article" % (open(marker).read().strip(), marker)
    for exp in EXPERIMENTS:
        plan = os.path.join(results, "jobs", exp + ".tsv")
        base = os.path.join(results, "runs", exp)
        present = {os.path.relpath(p, base) for p in glob.glob(os.path.join(base, "**", "*.json"), recursive=True)}
        if not os.path.exists(plan):
            problems[exp] = "no plan (%s); %d records" % (plan, len(present))
            continue
        marker = "runs/" + exp + "/"
        planned, jobs = set(), {}
        for line in open(plan):
            parts = line.rstrip("\n").split("\t")
            out = parts[0]
            if marker not in out or len(parts) != len(run_jobs.COLUMNS):
                problems[exp] = "malformed plan line: %s" % out
                break
            rel = out.split(marker, 1)[1]
            planned.add(rel)
            job = dict(zip(run_jobs.COLUMNS, parts))
            job["out"] = os.path.join(base, rel)   # resolved in the directory being checked
            jobs[rel] = job
        if exp in problems:
            continue
        missing, extra = sorted(planned - present), sorted(present - planned)
        # a record at a planned path must also be the run that job describes (instance, method, seed, budgets,
        # parameters, gap scale, initial schedule, and its schedule file when one is requested)
        wrong = []
        for rel in sorted(planned & present):
            why = run_jobs.mismatch(jobs[rel], run_jobs.load(jobs[rel]["out"]))
            if why:
                wrong.append("%s (%s)" % (rel, why))
        if not planned:
            problems[exp] = "empty plan"
        elif missing or extra or wrong:
            problems[exp] = "%d of %d planned records missing%s, %d unplanned records%s, %d records unlike their job%s" % (
                len(missing), len(planned), " (e.g. %s)" % missing[0] if missing else "", len(extra),
                " (e.g. %s)" % extra[0] if extra else "", len(wrong), " (e.g. %s)" % wrong[0] if wrong else "")
    problems.update(check_inputs(results))
    return problems


def check_inputs(results):
    """The files the analysis reads besides the records must be present and must describe the same runs: the E0
    selection, the instance and configuration inventories, and the diagnostics of every E1 schedule (two person
    kinds per schedule) and of every GC-ALNS schedule of E1 (two closure selectors)."""
    problems = {}
    sel = os.path.join(results, "E0-tune", "selected.tsv")
    if not os.path.exists(sel) or "alns-star" not in open(sel).read():
        problems["E0 selection"] = "missing or without alns-star: %s" % sel
    inv = os.path.join(results, "instances.csv")
    if not os.path.exists(inv):
        problems["instances.csv"] = "missing (scripts/describe_instances.py)"
    cfg = os.path.join(results, "configs.tsv")
    rows = {}
    if os.path.exists(cfg):
        for line in open(cfg):
            p = line.rstrip("\n").split("\t")
            rows[p[0]] = p
    for tag in ("sa", "alns", "alns-star", "base", "gc-alns", "gc-no-pricing", "twoday-only"):
        if tag not in rows or len(rows[tag]) < 4:
            problems["configs.tsv"] = "missing or incomplete row for %s (scripts/describe_instances.py)" % tag
            break
    e1 = [os.path.relpath(p, os.path.join(results, "runs", "E1-compare"))[:-5].split(os.sep)
          for p in glob.glob(os.path.join(results, "runs", "E1-compare", "*", "*", "s*.json"))]
    want = {(i, c, int(sd[1:])) for i, c, sd in e1}
    want_gc = {k for k in want if k[1] == "gc-alns"}
    diag = os.path.join(results, "E1-schedule-diagnostics.csv")
    cov = os.path.join(results, "E1-closure-coverage.csv")
    if not os.path.exists(diag):
        problems["E1 diagnostics"] = "missing %s (scripts/diagnose_schedules.py)" % diag
    else:
        # one row per schedule and person kind: the kind is part of the key, so a duplicated label is caught
        got = collections.Counter((r["instance"], r["config"], int(r["seed"]), r["kind"]) for r in csv.DictReader(open(diag)))
        expect = {k + (kind,) for k in want for kind in ("lecturers", "groups")}
        if set(got) != expect or any(v != 1 for v in got.values()):
            problems["E1 diagnostics"] = "%s does not hold two person kinds for each of the %d E1 schedules" % (diag, len(want))
    if not os.path.exists(cov):
        problems["E1 closure coverage"] = "missing %s (scripts/diagnose_schedules.py)" % cov
    else:
        got = collections.Counter((r["instance"], r["config"], int(r["seed"]), r["selector"]) for r in csv.DictReader(open(cov)))
        expect = {k + (sel,) for k in want_gc for sel in ("one_day", "two_day")}
        if set(got) != expect or any(v != 1 for v in got.values()):
            problems["E1 closure coverage"] = "%s does not hold two selectors for each of the %d GC-ALNS schedules" % (cov, len(want_gc))
    return problems


def load(results, exp):
    """{(path components between the experiment and the file...): [records]} for one experiment."""
    out = collections.defaultdict(list)
    base = os.path.join(results, "runs", exp)
    for p in sorted(glob.glob(os.path.join(base, "**", "*.json"), recursive=True)):
        rel = os.path.relpath(p, base).split(os.sep)
        out[tuple(rel[:-1])].append(json.load(open(p)))
    return out


def keys(rs):
    return [T.key(r) for r in rs]


BETA = (150, 100, 50, 90, 120, 50, 5, 20, 30)


def smooth_key(r):
    """The key with the search surrogate f~ = sum beta_i Pi_i^2 (no rounding) in place of the reported f:
    the sensitivity of every conclusion to the rounding in f (Section 3)."""
    k = T.key(r)
    return (k[0], k[1], sum(b * x * x for b, x in zip(BETA, r["score"]["pi"])))


def fvals(rs):
    return [T.key(r)[2] + 1 for r in rs]


def all_complete(rs):
    return all(T.complete_key(T.key(r)) for r in rs)


def cell(k):
    if k is None:
        return "--"
    if k[0] > 0:
        return "$U{=}%d$" % k[0]
    if k[1] > 0:
        return "$H{=}%s$" % T.fmt_int(k[1])
    return T.fmt_int(k[2])


def ratio_or_none(xs, ys):
    if xs and ys and all_complete(xs) and all_complete(ys):
        return T.gm_ratio(fvals(xs), fvals(ys))
    return None


def fr(x, d=3):
    return "--" if x is None else "%.*f" % (d, x)


def pstar(p):
    return T.fmt_p(p) + ("$^{*}$" if p < 0.05 else "")


def write_csv(path, rows, cols):
    with open(path, "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(cols)
        for r in rows:
            w.writerow(r)


def flat_rows(data, depth_names):
    rows = []
    for k, rs in sorted(data.items()):
        for r in rs:
            s = r.get("score", {})
            c = r.get("ctt", {})
            rows.append(list(k) + [r["seed"], s.get("unplaced"), s.get("hard"), s.get("objective"),
                                   c.get("cost", ""), r["evaluations"], r["elapsed_ms"], r["work"],
                                   r.get("stats", {}).get("draws", "")])
    return rows, depth_names + ["seed", "unplaced", "hard", "objective", "itc_cost", "candidates", "elapsed_ms", "work",
                                "draws"]


# ---- Experiment 0: configuration search -----------------------------------------------------------------

def exp0(res, tab):
    d = load(res, "E0-tune")
    sel = os.path.join(res, "E0-tune", "selected.tsv")
    if not d or not os.path.exists(sel):
        print("E0: not complete")
        return
    rows, cols = flat_rows(d, ["instance", "arm", "config"])
    write_csv(os.path.join(res, "E0-tune.csv"), rows, cols)
    chosen = None
    ranks = {}
    for line in open(sel):
        p = line.rstrip("\n").split("\t")
        if p[0] == "config":
            chosen = p[1]
        elif p[0].startswith("c") and p[0][1:].isdigit():
            ranks[p[0]] = (float(p[1]), float(p[2]), p[3])
    cfgs = sorted(ranks)
    # paired comparison over configurations: every configuration with and without the four components
    ratios, xs, ys, better = [], [], [], 0
    for c in cfgs:
        rc = []
        for inst in DEV:
            g, p = d.get((inst, "gc", c), []), d.get((inst, "plain", c), [])
            if len(g) != 3 or len(p) != 3:
                print("E0: incomplete cell", inst, c)
                return
            xs.append(keys(g))
            ys.append(keys(p))
            rc.append(T.gm_ratio(fvals(g), fvals(p)) if all_complete(g + p) else None)
        ok = [r for r in rc if r is not None]
        r = math.exp(sum(math.log(v) for v in ok) / len(ok)) if ok else None
        ratios.append((c, r))
        better += r is not None and r < 1
    z, p = T.van_elteren(xs, ys)
    order = sorted(cfgs, key=lambda c: ranks[c][0])
    best_gc = min(cfgs, key=lambda c: (ranks[c][1], c))
    body = []
    for c in order[:5] + [x for x in ("c00", "c01") if x not in order[:5]]:
        par = dict(kv.split("=") for kv in ranks[c][2].split(","))
        kmax = ("$%s\\sqrt{n}$" % par["lnsSqrt"]) if "lnsSqrt" in par else par["lnsMax"]
        rr = dict(ratios)[c]
        body.append([c + ("$^{\\dagger}$" if c == chosen else "") + ("$^{\\ddagger}$" if c == "c00" else ""),
                     par["saT0"], par["saFinal"], "%s--%s" % (par["lnsMin"], kmax), par["decay"], par["kopt"],
                     {"0": "random", "2": "connected", "4": "regret"}[par["order"]], par["polish"],
                     par["rescueRuin"], "%.2f" % ranks[c][0], "%.2f" % ranks[c][1], fr(rr)])
    T.write_table(os.path.join(tab, "tune.tex"),
                  "Experiment 0: configuration search with equal effort on the development instances (5 instances "
                  "$\\times$ 3 seeds). The five configurations with the best mean rank without the gap-closing "
                  "components (plain), and c00 ($\\theta_{\\mathrm{GC}}$) and c01 (the original ALNS). Mean ranks are "
                  "taken among the 20 configurations of each arm; the last column is the geometric-mean ratio of $f+1$ "
                  "with to without the four components (below 1: the components help). "
                  "Rescue is on in every configuration except c01. "
                  "$^{\\dagger}$\\,ALNS$^{*}$, the selected configuration; $^{\\ddagger}$\\,the shared parameters of GC-ALNS.",
                  "tab:tune",
                  ["cfg", "$\\tau_0$", "$r$", "$k$", "$\\gamma$", "kopt", "order", "polish", "$q_{r}$",
                   "rank plain", "rank GC", "ratio"], body, small="footnote", colsep="2.6pt")
    fact("tuneChosen", chosen)
    # sensitivity: the selection rule re-applied with the unrounded surrogate f~ in the key
    cells = []
    for inst in DEV:
        for seed in (201, 202, 203):
            row = []
            for c in cfgs:
                rr_ = [r for r in d.get((inst, "plain", c), []) if r["seed"] == seed]
                row.append(smooth_key(rr_[0]))
            cells.append(row)
    mr = T.mean_ranks(cells)
    best_s = min(range(len(cfgs)), key=lambda j: (mr[j], j))
    fact("tuneSmoothChosen", cfgs[best_s])
    fact("tuneSmoothChosenRank", "%.2f" % mr[best_s])
    fact("tuneChosenRank", "%.2f" % ranks[chosen][0])
    fact("tuneGcSharedRankPlain", "%.2f" % ranks["c00"][0])
    fact("tuneOrigRankPlain", "%.2f" % ranks["c01"][0])
    fact("tuneBestGc", best_gc)
    fact("tuneBetterConfigs", str(better))
    fact("tuneConfigs", str(len(cfgs)))
    ok = [r for _, r in ratios if r is not None]
    fact("tuneGmRatio", "%.3f" % math.exp(sum(math.log(v) for v in ok) / len(ok)))
    fact("tuneZ", "%.2f" % z)
    fact("tuneMinRatio", "%.3f" % min(ok))
    fact("tuneMaxRatio", "%.3f" % max(ok))
    summary["E0"] = {"chosen": chosen, "better_configs": better, "z": z, "p": p, "ratios": ratios}


# ---- Experiment 1: main comparison ------------------------------------------------------------------------

def exp1(res, tab, fig):
    d = load(res, "E1-compare")
    if not d:
        print("E1: no records")
        return
    rows, cols = flat_rows(d, ["instance", "config"])
    write_csv(os.path.join(res, "E1-compare.csv"), rows, cols)
    missing = [(i, m, len(d.get((i, m), []))) for i in TEST for m in E1M if len(d.get((i, m), [])) != 10]
    if missing:
        print("E1: incomplete cells:", missing[:6], "...")
        if any(n == 0 for _, _, n in missing):
            return
    body, ps, figrows = [], [], []
    xs_s, ys_s, xs_a, ys_a = [], [], [], []
    lower_star = 0
    ratios = {"faculty": [], "large": []}
    ratios_alns = []
    for i in TEST:
        k = {m: keys(d[(i, m)]) for m in E1M}
        med = {m: T.median_key(k[m]) for m in E1M}
        r_star = ratio_or_none(d[(i, "gc-alns")], d[(i, "alns-star")])
        r_alns = ratio_or_none(d[(i, "gc-alns")], d[(i, "alns")])
        p = T.mann_whitney_p(k["gc-alns"], k["alns-star"])
        ps.append(p)
        xs_s.append(k["gc-alns"])
        ys_s.append(k["alns-star"])
        xs_a.append(k["gc-alns"])
        ys_a.append(k["alns"])
        lower_star += med["gc-alns"] < med["alns-star"]
        if r_star is not None:
            ratios["faculty" if i in FACULTIES else "large"].append((i, r_star))
        if r_alns is not None:
            ratios_alns.append(r_alns)
        body.append([i, cell(med["sa"]), cell(med["alns"]), cell(med["alns-star"]), cell(med["gc-alns"]), fr(r_star),
                     fr(r_alns), "%.2f" % T.a12(k["gc-alns"], k["alns-star"]), p])
        # figure: per-instance ratio to ALNS* with a bootstrap interval, for ALNS and GC-ALNS
        fr_row = [len(figrows)]
        for m in ("alns", "gc-alns"):
            rs = d[(i, m)]
            if all_complete(rs) and all_complete(d[(i, "alns-star")]):
                r = T.gm_ratio(fvals(rs), fvals(d[(i, "alns-star")]))
                lo, hi = T.bootstrap_gm_ratio_ci(fvals(rs), fvals(d[(i, "alns-star")]))
                fr_row += ["%.4f" % r, "%.4f" % (r - lo), "%.4f" % (hi - r)]
            else:
                fr_row += ["nan", "nan", "nan"]
        figrows.append(fr_row + [i])
    adj = T.holm(ps)
    for row, pa in zip(body, adj):
        row[-1] = pstar(pa)
    body.insert(len(FACULTIES), "\\midrule")
    zs, pz = T.van_elteren(xs_s, ys_s)
    za, pza = T.van_elteren(xs_a, ys_a)
    T.write_table(os.path.join(tab, "compare.tex"),
                  "Experiment 1: median $f$ over 10 runs on the 14 test instances (an entry $U{=}u$ marks a median run "
                  "with $u$ unplaced classes), the geometric-mean ratio of $f+1$ of GC-ALNS to ALNS$^{*}$ and to ALNS, "
                  "$\\hat A_{12}$ of GC-ALNS against ALNS$^{*}$ (the probability that a run of GC-ALNS is better) and "
                  "the Mann--Whitney $p$ of that pair, Holm-adjusted over the 14 instances ($^{*}$: below 0.05).",
                  "tab:compare",
                  ["instance", "SA", "ALNS", "ALNS$^{*}$", "GC-ALNS", "GC/ALNS$^{*}$", "GC/ALNS", "$\\hat A_{12}$", "$p$"],
                  [r if isinstance(r, list) else r for r in body], small=True, wide=True)
    T.write_dat(os.path.join(fig, "compare.dat"), ["idx", "alns", "alnslo", "alnshi", "gc", "gclo", "gchi", "name"], figrows)

    def gm(v):
        return math.exp(sum(math.log(x) for x in v) / len(v)) if v else float("nan")

    allr = [r for _, r in ratios["faculty"] + ratios["large"]]
    feasible_gc = sum(1 for i in TEST for r in d[(i, "gc-alns")] if T.complete_key(T.key(r)))
    total_gc = sum(len(d[(i, "gc-alns")]) for i in TEST)
    fac_r, large_r = gm([r for _, r in ratios["faculty"]]), gm([r for _, r in ratios["large"]])
    # bootstrap over instances of the two class means (H5, descriptive)
    rng = random.Random(5)
    diffs = []
    lf = [math.log(r) for _, r in ratios["faculty"]]
    ll = [math.log(r) for _, r in ratios["large"]]
    for _ in range(4000):
        a = [lf[rng.randrange(len(lf))] for _ in lf]
        b = [ll[rng.randrange(len(ll))] for _ in ll]
        diffs.append(sum(b) / len(b) - sum(a) / len(a))
    diffs.sort()
    h = {"H1": zs < 0 and pz < 0.05, "z_star": zs, "p_star": pz, "H2": za < 0 and pza < 0.05, "z_alns": za, "p_alns": pza,
         "H3": lower_star >= 11, "lower_star": lower_star, "H4": feasible_gc == total_gc, "gc_complete": feasible_gc,
         "gc_runs": total_gc, "H5": large_r < fac_r, "ratio_faculty": fac_r, "ratio_large": large_r,
         "H5_bootstrap_log_diff_ci": [diffs[100], diffs[3899]], "ratios": ratios, "holm": dict(zip(TEST, adj))}
    summary["E1"] = h
    fact("cmpZstar", "%.2f" % zs)
    fact("cmpPstar", T.fmt_p(pz) if pz >= 1e-4 else "10^{%d}" % math.ceil(math.log10(pz)))
    fact("cmpZalns", "%.2f" % za)
    fact("cmpPalns", T.fmt_p(pza) if pza >= 1e-4 else "10^{%d}" % math.ceil(math.log10(pza)))
    fact("cmpLowerStar", str(lower_star))
    fact("cmpGmStar", "%.3f" % gm(allr))
    fact("cmpGmStarPct", "%d" % round(100 * (1 - gm(allr))))
    fact("cmpGmAlns", "%.3f" % gm(ratios_alns))
    fact("cmpGmAlnsPct", "%d" % round(100 * (1 - gm(ratios_alns))))
    fact("cmpGmFaculty", "%.3f" % fac_r)
    fact("cmpGmLarge", "%.3f" % large_r)
    fact("cmpGcComplete", "%d" % feasible_gc)
    fact("cmpGcRuns", "%d" % total_gc)
    fact("cmpHolmSig", str(sum(1 for p in adj if p < 0.05)))
    # candidate throughput, GC-ALNS against ALNS*: per run, evaluated candidates per elapsed millisecond;
    # per instance the geometric mean over the matched seeds of the GC/ALNS* rate ratio; then over instances
    rate = lambda r: r["evaluations"] / max(1, r["elapsed_ms"])
    inst_rr = []
    for i in TEST:
        g = {r["seed"]: rate(r) for r in d[(i, "gc-alns")]}
        a = {r["seed"]: rate(r) for r in d[(i, "alns-star")]}
        common = sorted(set(g) & set(a))
        inst_rr.append(math.exp(sum(math.log(g[sd] / a[sd]) for sd in common) / len(common)))
    fact("cmpRateGm", "%.2f" % gm(inst_rr))
    fact("cmpRateMin", "%.2f" % min(inst_rr))
    fact("cmpRateMax", "%.2f" % max(inst_rr))
    fact("cmpRateHigher", str(sum(1 for x in inst_rr if x > 1)))
    summary.setdefault("E1_throughput", {})["gc_over_alns_star"] = {"gm": gm(inst_rr), "per_instance": inst_rr}
    # sensitivity: the same comparison under the unrounded surrogate f~ on the same final schedules
    sx = [[smooth_key(r) for r in d[(i, "gc-alns")]] for i in TEST]
    sy = [[smooth_key(r) for r in d[(i, "alns-star")]] for i in TEST]
    zsm, psm = T.van_elteren(sx, sy)
    rsm = [T.gm_ratio([k[2] + 1 for k in a], [k[2] + 1 for k in b]) for a, b in zip(sx, sy)]
    fact("cmpSmoothZ", "%.2f" % zsm)
    fact("cmpSmoothGm", "%.3f" % math.exp(sum(math.log(x) for x in rsm) / len(rsm)))
    fact("cmpSmoothLower", str(sum(1 for a, b in zip(sx, sy) if T.median_key(a) < T.median_key(b))))
    differ = sum(1 for rs in d.values() for r in rs if abs(smooth_key(r)[2] - T.key(r)[2]) > 1e-9)
    fact("cmpRoundingDiffers", str(differ))
    fact("cmpRuns", str(sum(len(rs) for rs in d.values())))
    a_large = [T.a12(keys(d[(i, "gc-alns")]), keys(d[(i, "alns-star")])) for i in LARGE]
    fact("cmpAlargeMin", "%.2f" % min(a_large))
    fact("cmpAlargeMax", "%.2f" % max(a_large))
    star_better = sum(1 for i in TEST if T.median_key(keys(d[(i, "alns-star")])) < T.median_key(keys(d[(i, "alns")])))
    fact("cmpStarBetterAlns", str(star_better))
    ru = [r for r in (ratio_or_none(d[(i, "alns-star")], d[(i, "alns")]) for i in ("univ-11", "univ-12")) if r]
    fact("cmpStarAlnsUnivMin", fr(min(ru)) if ru else "--")
    fact("cmpStarAlnsUnivMax", fr(max(ru)) if ru else "--")
    fact("cmpBestRatio", "%.3f" % min(allr))
    fact("cmpWorstRatio", "%.3f" % max(allr))
    for m in E1M:
        bad = sum(1 for i in TEST for r in d[(i, m)] if not T.complete_key(T.key(r)))
        fact("cmpIncomplete" + m.replace("-", ""), str(bad))
    diagnostics(d, tab, res)
    closure_coverage(res)


def rho(x):
    """The rounding of the reported objective: to the nearest integer, halves away from zero (x >= 0)."""
    return math.floor(x + 0.5)


def gap_share(r):
    """Share of the reported objective f due to the two gap terms, both computed with the rounding f uses."""
    pi, f = r["score"]["pi"], r["score"]["objective"]
    return (5.0 * rho(pi[6]) ** 2 + 20.0 * rho(pi[7]) ** 2) / f if f > 0 else None


def gap_share_smooth(r):
    """The same share under the search surrogate f~ (no rounding in numerator or denominator)."""
    pi = r["score"]["pi"]
    ft = sum(b * x * x for b, x in zip((150, 100, 50, 90, 120, 50, 5, 20, 30), pi))
    return (5.0 * pi[6] ** 2 + 20.0 * pi[7] ** 2) / ft if ft > 0 else None


def diagnostics(d, tab, res):
    """Where the residual objective lies, how the gaps are anchored, the speed of each method, and which
    operator and selector of GC-ALNS produce the improvements, from the records of Experiment 1 and the
    schedule diagnostics (scripts/diagnose_schedules.py)."""
    body = []
    shares = [x for rs in d.values() for r in rs for x in [gap_share(r)] if x is not None]
    smooth = [x for rs in d.values() for r in rs for x in [gap_share_smooth(r)] if x is not None]
    fact("diagWinShareMin", "%.1f" % (100 * min(shares)))
    fact("diagWinShareMinSmooth", "%.1f" % (100 * min(smooth)))
    fact("diagShareAboveNinetyNine", str(sum(1 for x in shares if x >= 0.99)))
    fact("diagRuns", str(len(shares)))
    sched = collections.defaultdict(list)
    sp = os.path.join(res, "E1-schedule-diagnostics.csv")
    if os.path.exists(sp):
        for row in csv.DictReader(open(sp)):
            sched[(row["instance"], row["config"], row["kind"])].append(row)
    else:
        print("E1-schedule-diagnostics.csv missing (scripts/diagnose_schedules.py)")
    wr_all, kc_all = [], []
    adj_all = {}
    for cls, insts in (("faculties", FACULTIES), ("groups and university", LARGE)):
        for m in E1M:
            rs = [r for i in insts for r in d.get((i, m), [])]
            if not rs:
                continue
            share, anch_g, anch_l, speed, w8w7 = [], [], [], [], []
            for r in rs:
                w = r["windows"]
                x = gap_share(r)
                if x is not None:
                    share.append(x)
                g, l = w["groups"], w["lecturers"]
                if g["buckets"]:
                    anch_g.append(g["anchored_buckets"] / g["buckets"])
                if l["buckets"]:
                    anch_l.append(l["anchored_buckets"] / l["buckets"])
                speed.append(r["evaluations"] / max(1, r["elapsed_ms"]) * 1000)
                if w["w7"] > 0:
                    w8w7.append(w["w8"] / w["w7"])
            adj = {}
            for kind in ("groups", "lecturers"):
                fr_ = [int(x["gaps_next_to_fixed"]) / int(x["gaps"]) for i in insts for x in sched.get((i, m, kind), [])
                       if int(x["gaps"]) > 0]
                adj[kind] = T.median(fr_) if fr_ else None
                adj_all[(cls, m, kind)] = adj[kind]
            if w8w7:
                wr_all.append(T.median(w8w7))
            if m != "sa":
                kc_all.append(T.median(speed) / 1000)
            pc = lambda v: "--" if v is None else "%d" % round(100 * v)
            body.append([cls if m == "sa" else "", LABEL[m], "%.1f" % (100 * T.median(share)) if share else "--",
                         pc(T.median(anch_g) if anch_g else None), pc(T.median(anch_l) if anch_l else None),
                         pc(adj["groups"]), pc(adj["lecturers"]),
                         "%.1f" % (T.median(w8w7)) if w8w7 else "--", T.fmt_int(T.median(speed) / 1000)])
            key_ = "Fac" if insts is FACULTIES else "Large"
            if m == "gc-alns":
                fact("diagWinShare" + key_, "%.1f" % (100 * T.median(share)))
                fact("diagAnchGroups" + key_, "%d" % round(100 * T.median(anch_g)))
                fact("diagAnchLect" + key_, "%d" % round(100 * T.median(anch_l)) if anch_l else "--")
                fact("diagAdjGroups" + key_, pc(adj["groups"]))
                fact("diagAdjLect" + key_, pc(adj["lecturers"]))
                fact("diagWratio" + key_, "%.1f" % T.median(w8w7))
        if cls == "faculties":
            body.append("\\midrule")
    vals = [v for v in adj_all.values() if v is not None]
    fact("diagAdjMin", "%d" % round(100 * min(vals)) if vals else "--")
    fact("diagAdjMax", "%d" % round(100 * max(vals)) if vals else "--")
    fact("diagWratioMin", "%.1f" % min(wr_all))
    fact("diagWratioMax", "%.1f" % max(wr_all))
    fact("diagKcandMin", "%d" % round(min(kc_all)))
    fact("diagKcandMax", "%d" % round(max(kc_all)))
    # gaps on days whose classes are all fixed: no search can remove them
    allfx = [int(x["all_fixed_buckets"]) for v in sched.values() for x in v]
    fact("diagAllFixedDaysMedian", "%d" % round(T.median(allfx)) if allfx else "--")
    T.write_table(os.path.join(tab, "diagnostics.tex"),
                  "Final schedules of Experiment 1, medians over runs. Gap share: percentage of the reported $f$ due to "
                  "the two gap terms $\\beta_7\\lfloor\\Pi_7\\rceil^2+\\beta_8\\lfloor\\Pi_8\\rceil^2$. Days with a fixed class: "
                  "percentage of the group and lecturer days that still contain a gap and also contain a fixed class "
                  "(co-occurrence). Next to a fixed class: percentage of the gaps (maximal idle stretches of one person, "
                  "day and calendar week) whose class immediately before or after is fixed. $w_8/w_7$: ratio of the "
                  "marginal gap prices at the end of the run. kcand/s: thousands of candidates evaluated per second.",
                  "tab:diagnostics",
                  ["", "", "gap", "\\multicolumn{2}{c}{day with fixed (\\%)}",
                   "\\multicolumn{2}{c}{next to fixed (\\%)}", "", ""],
                  ["instances & method & share (\\%) & groups & lect. & groups & lect. & $w_8/w_7$ & kcand/s \\\\",
                   "\\midrule"] + body, align="llrrrrrrr", small=True, colsep="4pt", wide=True)
    # credit of GC-ALNS's operators and ruin selectors
    tot = collections.Counter()
    for cls, insts in (("fac", FACULTIES), ("large", LARGE)):
        agg = collections.defaultdict(lambda: collections.Counter())
        for i in insts:
            for r in d.get((i, "gc-alns"), []):
                for o in r.get("operators", []):
                    if o["name"] == "ruin":
                        continue
                    for f in ("draws", "applied", "accepted", "improved", "bests", "work"):
                        agg[o["name"]][f] += o[f]
                        tot[f] += 0
                for s in r.get("selectors", []):
                    for f in ("draws", "applied", "accepted", "improved", "bests", "work"):
                        agg["ruin:" + s["name"]][f] += s[f]
        summary.setdefault("E1-credit", {})[cls] = {k: dict(v) for k, v in agg.items()}
    rows = []
    names = ["ruin:uniform", "ruin:related", "ruin:bucket", "ruin:community", "ruin:idle-cost", "ruin:day-closure",
             "ruin:two-day-closure", "ruin:rescue", "repack", "kopt", "shift"]
    label = {"ruin:uniform": "ruin, uniform", "ruin:related": "ruin, related", "ruin:bucket": "ruin, one bucket",
             "ruin:community": "ruin, community", "ruin:idle-cost": "ruin, idle cost",
             "ruin:day-closure": "ruin, \\textbf{one-day closure}", "ruin:two-day-closure": "ruin, \\textbf{two-day closure}",
             "ruin:rescue": "ruin, rescue", "repack": "repack", "kopt": "k-opt", "shift": "\\textbf{block shift}"}
    cr = summary["E1-credit"]
    sums = {c: {f: sum(v[f] for v in cr[c].values()) for f in ("draws", "improved", "bests", "work")} for c in cr}
    for n in names:
        row = [label[n]]
        for c in ("fac", "large"):
            v = cr[c].get(n, {})
            for f in ("draws", "work", "improved", "bests"):
                row.append("%.1f" % (100 * v.get(f, 0) / sums[c][f]) if sums[c][f] else "--")
        rows.append(row)
    for c in ("fac", "large"):
        v = cr[c]
        fact("creditClosureBests" + c.capitalize(),
             "%d" % round(100 * (v.get("ruin:day-closure", {}).get("bests", 0) + v.get("ruin:two-day-closure", {}).get("bests", 0) +
                                 v.get("shift", {}).get("bests", 0)) / max(1, sums[c]["bests"])))
        fact("creditClosureDraws" + c.capitalize(),
             "%d" % round(100 * (v.get("ruin:day-closure", {}).get("draws", 0) + v.get("ruin:two-day-closure", {}).get("draws", 0) +
                                 v.get("shift", {}).get("draws", 0)) / max(1, sums[c]["draws"])))
    sh = {c: {f: 100 * cr[c].get("shift", {}).get(f, 0) / max(1, sums[c][f]) for f in ("draws", "work", "bests")} for c in cr}
    td = {c: 100 * cr[c].get("ruin:two-day-closure", {}).get("bests", 0) / max(1, sums[c]["bests"]) for c in cr}
    fact("creditShiftDrawsMin", "%d" % round(min(v["draws"] for v in sh.values())))
    fact("creditShiftDrawsMax", "%d" % round(max(v["draws"] for v in sh.values())))
    fact("creditShiftWorkMin", "%d" % round(min(v["work"] for v in sh.values())))
    fact("creditShiftWorkMax", "%d" % round(max(v["work"] for v in sh.values())))
    fact("creditShiftBestsMin", "%d" % round(min(v["bests"] for v in sh.values())))
    fact("creditShiftBestsMax", "%d" % round(max(v["bests"] for v in sh.values())))
    fact("creditTwoDayBestsMin", "%d" % round(min(td.values())))
    fact("creditTwoDayBestsMax", "%d" % round(max(td.values())))
    T.write_table(os.path.join(tab, "credit.tex"),
                  "Where the improvements of GC-ALNS come from (Experiment 1, all runs): percentage of draws, of evaluator "
                  "work, of improving accepted candidates and of new best schedules, by operator and, for the ruin "
                  "operator, by victim selector. The gap-closing components are in bold. The shares are descriptive: they "
                  "depend on how often the adaptive policy draws each operator and on the moves that preceded a success.",
                  "tab:credit",
                  ["", "\\multicolumn{4}{c}{eight faculties}", "\\multicolumn{4}{c}{groups and universities}"],
                  ["operator / selector & draws & work & impr. & best & draws & work & impr. & best \\\\", "\\midrule"] + rows,
                  align="lrrrrrrrr",
                  small="footnote", colsep="4pt")


def closure_coverage(res):
    """How completely the closure selectors free the person-day(s) they target at the ruin sizes GC-ALNS draws
    (scripts/diagnose_schedules.py, 200 draws on each final E1 schedule of GC-ALNS)."""
    p = os.path.join(res, "E1-closure-coverage.csv")
    if not os.path.exists(p):
        print("E1-closure-coverage.csv missing (scripts/diagnose_schedules.py)")
        return
    agg = collections.defaultdict(lambda: collections.Counter())
    for r in csv.DictReader(open(p)):
        a = agg[r["selector"]]
        for c in ("draws", "own_full", "all_full", "with_gap", "own_full_with_gap", "all_full_with_gap", "same_day"):
            a[c] += int(r[c])
        a["runs"] += 1
    out = {}
    for sel, name in (("one_day", "OneDay"), ("two_day", "TwoDay")):
        a = agg[sel]
        out[sel] = {"runs": a["runs"], "draws": a["draws"], "own_full": a["own_full"] / a["draws"],
                    "all_full": a["all_full"] / a["draws"]}
        out[sel].update({"with_gap": a["with_gap"] / a["draws"], "own_full_given_gap": a["own_full_with_gap"] / a["with_gap"],
                         "all_full_given_gap": a["all_full_with_gap"] / a["with_gap"], "same_day": a["same_day"]})
        fact("cov" + name + "OwnPct", "%.0f" % (100 * out[sel]["own_full"]))
        fact("cov" + name + "AllPct", "%.0f" % (100 * out[sel]["all_full"]))
        fact("cov" + name + "OwnGapPct", "%.0f" % (100 * out[sel]["own_full_given_gap"]))
        fact("cov" + name + "AllGapPct", "%.0f" % (100 * out[sel]["all_full_given_gap"]))
    fact("covWithGapPct", "%.0f" % (100 * agg["one_day"]["with_gap"] / agg["one_day"]["draws"]))
    fact("covSameDay", str(agg["two_day"]["same_day"]))
    fact("covDraws", T.fmt_int(agg["one_day"]["draws"]))
    summary["closure_coverage"] = out


# ---- Experiment 2: ablation ----------------------------------------------------------------------------------

def exp2(res, tab):
    d2 = load(res, "E2-ablation")
    d1 = load(res, "E1-compare")
    if not d2:
        print("E2: no records")
        return
    rows, cols = flat_rows(d2, ["instance", "config"])
    write_csv(os.path.join(res, "E2-ablation.csv"), rows, cols)
    insts = FACULTIES + ["multi4-11", "multi6-11"]
    variants = ["base", "L1-shift", "L2-closure", "gc-no-twoday", "gc-no-pricing", "gc-no-shift", "gc-no-closure"]
    data = {(i, v): d2.get((i, v), []) for i in insts for v in variants}
    for i in insts:
        data[(i, "gc-alns")] = d1.get((i, "gc-alns"), [])
    if any(len(v) != 10 for v in data.values()):
        print("E2: incomplete:", [(k, len(v)) for k, v in data.items() if len(v) != 10][:5])
        if any(len(v) == 0 for v in data.values()):
            return
    has = {"base": [], "L1-shift": ["shift"], "L2-closure": ["shift", "closure"],
           "gc-no-twoday": ["shift", "closure", "pricing"], "gc-alns": COMPONENTS,
           "gc-no-pricing": ["shift", "closure", "twoday"], "gc-no-shift": ["pricing", "closure", "twoday"],
           "gc-no-closure": ["pricing", "shift", "twoday"]}

    def pooled(v, ref):
        xs = [keys(data[(i, v)]) for i in insts]
        ys = [keys(data[(i, ref)]) for i in insts]
        z, p = T.van_elteren(xs, ys)
        rr = [ratio_or_none(data[(i, v)], data[(i, ref)]) for i in insts]
        ok = [r for r in rr if r is not None]
        worse = sum(1 for i in insts if T.median_key(keys(data[(i, v)])) > T.median_key(keys(data[(i, ref)])))
        return z, p, math.exp(sum(math.log(r) for r in ok) / len(ok)) if ok else None, worse

    body = []
    ladder = ["base", "L1-shift", "L2-closure", "gc-no-twoday", "gc-alns"]
    prev = None
    for v in ladder:
        z, p, r, worse = pooled(v, "gc-alns") if v != "gc-alns" else (0, 1, 1.0, 0)
        if prev:
            zs, ps_, rs, _ = pooled(v, prev)
        else:
            zs, ps_, rs = None, None, None
        body.append([LABEL[v]] + ["$\\checkmark$" if c in has[v] else "" for c in COMPONENTS] +
                    [fr(r), "--" if v == "gc-alns" else "%.2f" % z, fr(rs), "--" if zs is None else "%.2f" % zs,
                     "--" if ps_ is None else T.fmt_p(ps_)])
        summary.setdefault("E2", {})["ladder:" + v] = {"ratio_to_gc": r, "z_to_gc": z, "ratio_to_prev": rs, "z_to_prev": zs,
                                                     "p_to_prev": ps_}
        if prev:
            fact("abl" + T.macro_name(v) + "Step", fr(rs))
            fact("abl" + T.macro_name(v) + "StepP", T.fmt_p(ps_))
            fact("abl" + T.macro_name(v) + "StepPct", "%d" % round(100 * (1 - rs)))
        if v == "base":
            fact("ablBaseRatio", fr(r))
            fact("ablBaseZ", "%.2f" % z)
        prev = v
    body.append("\\midrule")
    loo = ["gc-no-pricing", "gc-no-shift", "gc-no-closure", "gc-no-twoday"]
    res_loo = {v: pooled(v, "gc-alns") for v in loo}
    adj = T.holm([res_loo[v][1] for v in loo])
    for v, pa in zip(loo, adj):
        z, p, r, worse = res_loo[v]
        lab = "GC-ALNS $-$ two-day" if v == "gc-no-twoday" else LABEL[v]
        body.append([lab] + ["$\\checkmark$" if c in has[v] else "" for c in COMPONENTS] +
                    [fr(r), "%.2f" % z, "", "", "%s (%d/10)" % (pstar(pa), worse)])
        summary["E2"]["loo:" + v] = {"ratio": r, "z": z, "p": p, "p_holm": pa, "worse_medians": worse,
                                     "H6": z > 0 and pa < 0.05}
        fact("loo" + T.macro_name(v) + "Ratio", fr(r))
        fact("loo" + T.macro_name(v) + "Z", "%.2f" % z)
        fact("loo" + T.macro_name(v) + "Worse", str(worse))
    # Exploratory arm added after the review (E2x-twoday-only): the two-day closure alone on the matched
    # baseline.  Reported against both ends of the ladder with unadjusted p, outside both correction families.
    dx = load(res, "E2x-twoday-only")
    if dx and all(len(dx.get((i, "twoday-only"), [])) == 10 for i in insts):
        for i in insts:
            data[(i, "twoday-only")] = dx[(i, "twoday-only")]
        has["twoday-only"] = ["twoday"]
        z, p, r, worse = pooled("twoday-only", "gc-alns")
        zb, pb, rb, worse_b = pooled("twoday-only", "base")
        body_x = ["\\midrule", ["ALNS($\\theta_{\\mathrm{GC}}$) + two-day$^{\\dagger}$"] +
                  ["$\\checkmark$" if c in has["twoday-only"] else "" for c in COMPONENTS] +
                  [fr(r), "%.2f" % z, fr(rb), "%.2f" % zb, T.fmt_p(pb)]]
        summary["E2x"] = {"vs_gc": {"ratio": r, "z": z, "p": p, "worse_medians": worse},
                          "vs_base": {"ratio": rb, "z": zb, "p": pb, "better_medians": 10 - worse_b}}
        fact("twoOnlyRatioGc", fr(r))
        fact("twoOnlyZGc", "%.2f" % z)
        fact("twoOnlyPGc", T.fmt_p(p))
        fact("twoOnlyWorseGc", str(worse))
        fact("twoOnlyRatioBase", fr(rb))
        fact("twoOnlyZBase", "%.2f" % zb)
        fact("twoOnlyPBase", T.fmt_p(pb))
        fact("twoOnlyPctBase", "%d" % round(100 * (1 - rb)))
        # share of the base-to-GC log contrast that the two-day closure alone recovers (descriptive), and its
        # sensitivity to the choice of instances: the ten instance blocks resampled with replacement, each
        # keeping its per-instance log ratios (10 000 replicates, seed 3)
        rbg = summary["E2"]["ladder:base"]["ratio_to_gc"]
        fact("twoOnlyShare", "%d" % round(100 * math.log(rb) / -math.log(rbg)))
        fact("twoOnlyGcBase", fr(1 / rbg))
        lt = [math.log(ratio_or_none(data[(i, "twoday-only")], data[(i, "base")])) for i in insts]
        lg = [math.log(ratio_or_none(data[(i, "gc-alns")], data[(i, "base")])) for i in insts]
        rng = random.Random(3)
        rat, sh = [], []
        for _ in range(10000):
            pick = [rng.randrange(len(insts)) for _ in insts]
            mt, mg = sum(lt[j] for j in pick) / len(pick), sum(lg[j] for j in pick) / len(pick)
            rat.append(math.exp(mt - mg))
            if mg < 0:
                sh.append(mt / mg)
        rat.sort()
        sh.sort()
        q = lambda xs, f: xs[min(len(xs) - 1, int(round(f * (len(xs) - 1))))]
        summary["E2x"]["instance_bootstrap"] = {"ratio_vs_gc_95": [q(rat, .025), q(rat, .975)],
                                                "share_95": [q(sh, .025), q(sh, .975)]}
        fact("twoOnlyRatioGcLo", fr(q(rat, .025)))
        fact("twoOnlyRatioGcHi", fr(q(rat, .975)))
        fact("twoOnlyShareLo", "%d" % round(100 * q(sh, .025)))
        fact("twoOnlyShareHi", "%d" % round(100 * q(sh, .975)))
    else:
        body_x = []
        print("E2x: incomplete or absent")
    body += body_x
    three = [res_loo[v][2] for v in ("gc-no-pricing", "gc-no-shift", "gc-no-closure") if res_loo[v][2]]
    if three:
        fact("looThreeMinPct", "%d" % round(100 * (min(three) - 1)))
        fact("looThreeMaxPct", "%d" % round(100 * (max(three) - 1)))
    T.write_table(os.path.join(tab, "ablation.tex"),
                  "Experiment 2: the components added one at a time (top) and removed one at a time (middle), on eight "
                  "faculties and two multi-faculty groups, 10 runs each. Ratio: geometric-mean ratio of $f+1$ to GC-ALNS "
                  "(above 1: worse than GC-ALNS); $z$: van Elteren statistic against GC-ALNS (positive: worse); step: "
                  "ratio and $z$ against the previous row of the ladder and its unadjusted $p$ (each step is a separate "
                  "question); for the leave-one-out rows, $p$ is Holm-adjusted over the four components and followed by the "
                  "number of instances on which the median is worse than GC-ALNS's. $^{\\dagger}$\\,Exploratory arm added "
                  "after the main experiments: the two-day closure alone, with its step taken against "
                  "ALNS($\\theta_{\\mathrm{GC}}$) and an unadjusted $p$.",
                  "tab:ablation",
                  ["variant", "pr.", "sh.", "cl.", "2d", "ratio", "$z$", "step", "$z_{\\mathrm{step}}$", "$p$"], body,
                  align="lccccrrrrr", small=True, wide=True)


# ---- Experiment 3: dose-response on the gap weights ------------------------------------------------------

def spearman(xs, ys):
    rx, ry = T.midranks(xs), T.midranks(ys)
    mx, my = sum(rx) / len(rx), sum(ry) / len(ry)
    sxy = sum((a - mx) * (b - my) for a, b in zip(rx, ry))
    sx = math.sqrt(sum((a - mx) ** 2 for a in rx))
    sy = math.sqrt(sum((b - my) ** 2 for b in ry))
    return sxy / (sx * sy)


def exp3(res, tab, fig):
    d3 = load(res, "E3-weights")
    d2 = load(res, "E2-ablation")
    d1 = load(res, "E1-compare")
    if not d3:
        print("E3: no records")
        return
    rows, cols = flat_rows(d3, ["instance", "scale", "config"])
    write_csv(os.path.join(res, "E3-weights.csv"), rows, cols)
    scales = [("g0", 0.0), ("g0.25", 0.25), ("g1", 1.0), ("g4", 4.0)]

    def runs(i, tag, cfg):
        if tag != "g1":
            return d3.get((i, tag, cfg), [])
        return d1.get((i, cfg), []) if cfg == "gc-alns" else d2.get((i, cfg), [])

    out, body, figrows = {}, [], []
    for pair, (x, y) in (("structural", ("gc-no-pricing", "base")), ("full", ("gc-alns", "base"))):
        pts = []
        for tag, s in scales:
            xs, ys, rr, lower, bells, dflt = [], [], [], 0, [], []
            for i in FACULTIES:
                g, b = runs(i, tag, x), runs(i, tag, y)
                if not g or len(g) != len(b):
                    print("E3: incomplete", pair, tag, i, len(g), len(b))
                    return
                xs.append(keys(g))
                ys.append(keys(b))
                r = ratio_or_none(g, b)
                rr.append(r)
                if r is not None:
                    pts.append((s, r))
                lower += T.median_key(keys(g)) < T.median_key(keys(b))
                # a common scoring rule for every scale: idle bells (lecturer + group gap totals) and f with the
                # default weights, on runs with a complete feasible schedule
                if all_complete(g) and all_complete(b):
                    bells.append(T.gm_ratio([r["score"]["pi"][6] + r["score"]["pi"][7] + 1 for r in g],
                                            [r["score"]["pi"][6] + r["score"]["pi"][7] + 1 for r in b]))
                    dflt.append(T.gm_ratio([r["score"]["objective_default_beta"] + 1 for r in g],
                                           [r["score"]["objective_default_beta"] + 1 for r in b]))
            z, p = T.van_elteren(xs, ys)
            gmb = math.exp(sum(math.log(v) for v in bells) / len(bells)) if bells else None
            gmd = math.exp(sum(math.log(v) for v in dflt) / len(dflt)) if dflt else None
            ok = [r for r in rr if r is not None]
            gm = math.exp(sum(math.log(r) for r in ok) / len(ok)) if ok else None
            out["%s/%s" % (pair, tag)] = {"gm": gm, "z": z, "p": p, "lower": lower, "ratios": rr,
                                          "idle_bells_gm": gmb, "default_beta_gm": gmd}
            fact("wts" + pair.capitalize() + T.macro_name(tag) + "Bells", fr(gmb))
            fact("wts" + pair.capitalize() + T.macro_name(tag) + "Dflt", fr(gmd))
            body.append([("GC $-$ pricing" if pair == "structural" else "GC-ALNS") if tag == "g0" else "", "%g" % s, fr(gm),
                         "%.2f" % z, pstar(p), "%d/8" % lower, "%.3f" % min(ok) if ok else "--",
                         "%.3f" % max(ok) if ok else "--", fr(gmb), fr(gmd)])
            fact("wts" + pair.capitalize() + T.macro_name(tag) + "Ratio", fr(gm))
            fact("wts" + pair.capitalize() + T.macro_name(tag) + "Z", "%.2f" % z)
            fact("wts" + pair.capitalize() + T.macro_name(tag) + "Lower", str(lower))
        if pair == "structural":
            body.append("\\midrule")
        # Blocked permutation test: each faculty contributes one ratio per scale, so the scale labels are
        # permuted within each faculty (preserving its own level), never across faculties.
        def blocked(tags):
            mat = [[out["%s/%s" % (pair, t)]["ratios"][fi] for t in tags] for fi in range(len(FACULTIES))]
            mat = [row for row in mat if all(v is not None for v in row)]
            sv = [dict(scales)[t] for t in tags]
            xs_ = sv * len(mat)
            ys_ = [v for row in mat for v in row]
            rho_ = spearman(xs_, ys_)
            rng = random.Random(3)
            hit, reps = 0, 20000
            for _ in range(reps):
                perm = []
                for row in mat:
                    rr_ = row[:]
                    rng.shuffle(rr_)
                    perm.extend(rr_)
                hit += abs(spearman(xs_, perm)) >= abs(rho_) - 1e-12
            return rho_, (hit + 1) / (reps + 1), len(mat)
        rho, prho, _nb = blocked([t for t, _ in scales])
        rho_pos, p_pos, _ = blocked(["g0.25", "g1", "g4"])
        fact("wts" + pair.capitalize() + "RhoPos", "%.2f" % rho_pos)
        fact("wts" + pair.capitalize() + "RhoPosP", T.fmt_p(p_pos))
        out[pair + "/spearman_positive_scales"] = {"rho": rho_pos, "p": p_pos}
        out[pair + "/spearman"] = {"rho": rho, "p": prho, "n": len(pts)}
        fact("wts" + pair.capitalize() + "Rho", "%.2f" % rho)
        fact("wts" + pair.capitalize() + "RhoP", T.fmt_p(prho))
        figrows_pair = [[s, "%.4f" % r] for s, r in pts]
        T.write_dat(os.path.join(fig, "weights-%s.dat" % pair), ["s", "ratio"], figrows_pair)
    # how the runs ended: reaching f = 0 stops a run, so at s = 0 the arms are compared at different times
    for tag, _s in scales:
        for c, name in (("base", "Base"), ("gc-no-pricing", "Struct"), ("gc-alns", "Full")):
            rs = [r for i in FACULTIES for r in runs(i, tag, c)]
            zero = sum(1 for r in rs if T.complete_key(T.key(r)) and T.key(r)[2] == 0)
            el = sorted(r["elapsed_ms"] for r in rs)
            out["stop/%s/%s" % (tag, c)] = {"runs": len(rs), "reached_zero": zero, "median_ms": T.median(el),
                                            "max_ms": el[-1] if el else None}
            if tag == "g0":
                fact("wtsZero" + name + "Reached", str(zero))
                fact("wtsZero" + name + "MedMs", "%d" % round(T.median(el)))
                fact("wtsZero" + name + "MaxS", "%.1f" % (el[-1] / 1000) if el[-1] >= 1000 else "%.2f" % (el[-1] / 1000))
    fact("wtsPositiveReached", str(sum(out["stop/%s/%s" % (t, c)]["reached_zero"] for t in ("g0.25", "g1", "g4")
                                       for c in ("base", "gc-no-pricing", "gc-alns"))))
    zr = [r for i in FACULTIES for c in ("base", "gc-no-pricing") for r in d3.get((i, "g0", c), [])]
    fact("wtsZeroRuns", str(sum(1 for r in zr if T.key(r)[2] == 0)))
    fact("wtsZeroTotal", str(len(zr)))
    st = out["structural/g0"]
    out["H7"] = out["structural/spearman"]["rho"] < 0 and out["structural/spearman"]["p"] < 0.05 and not (st["z"] < 0 and st["p"] < 0.05)
    summary["E3"] = out
    for tag, s in scales:
        figrows.append(["%g" % s, fr(out["structural/" + tag]["gm"], 4), fr(out["full/" + tag]["gm"], 4)])
    T.write_dat(os.path.join(fig, "weights.dat"), ["s", "structural", "full"], figrows)
    T.write_table(os.path.join(tab, "weights.tex"),
                  "Experiment 3: the gap weights $\\beta_7,\\beta_8$ multiplied by $s$; every method optimises the scaled "
                  "objective, and $s=1$ is the objective of the other experiments. Against ALNS($\\theta_{\\mathrm{GC}}$) "
                  "on the eight test faculties, 10 runs each: the structural components alone (GC $-$ pricing) and all four "
                  "(GC-ALNS). Geometric-mean ratio of $f+1$ under the scaled objective, van Elteren $z$ and its unadjusted "
                  "$p$ for each scale, "
                  "instances with the lower median, and the range of the per-instance ratios; then, under one scoring "
                  "rule for every $s$, the geometric-mean ratios of the idle bells $\\Pi_7+\\Pi_8$ (plus 1) and of $f+1$ "
                  "with the unscaled weights.",
                  "tab:weights", ["variant", "$s$", "ratio", "$z$", "$p$", "lower", "min", "max", "bells", "$f_{s=1}$"],
                  body, align="lrrrrrrrrr", small=True)


# ---- Experiment 4: window migration on I_m ---------------------------------------------------------------

def exp4(res, tab, fig):
    d = load(res, "E4-holes")
    if not d:
        print("E4: no records")
        return
    rows, cols = flat_rows(d, ["instance", "config"])
    write_csv(os.path.join(res, "E4-holes.csv"), rows, cols)
    ms = [4, 8, 16, 32, 48, 64]
    meths = ["sa", "alns", "base", "gc-alns", "gc-no-shift"]
    solved_ok = lambda r: (r["score"]["objective"] == 0 and r["score"]["hard"] == 0 and r["score"]["unplaced"] == 0
                           and r["score"]["clean"])
    seeds = sorted({r["seed"] for rs in d.values() for r in rs})
    # per (m, method): seed -> draws when the run removed the gap
    by_seed = {(m, meth): {r["seed"]: r["stats"]["draws"] for r in d.get(("holes-m%d" % m, meth), []) if solved_ok(r)}
               for m in ms for meth in meths}
    rng = random.Random(3)
    boot = [[rng.choice(seeds) for _ in seeds] for _ in range(10000)]   # seed labels resampled jointly across m

    def mean_draws(m, meth, sample):
        v = [by_seed[(m, meth)][s] for s in sample if s in by_seed[(m, meth)]]
        return sum(v) / len(v) if v else None

    def pct(xs, q):
        xs = sorted(xs)
        return xs[min(len(xs) - 1, max(0, int(round(q * (len(xs) - 1)))))]

    body, figrows = [], []
    out = {}
    qs = []
    kempe = {"draws": 0, "applied": 0}
    for m in ms:
        row = [str(m), T.fmt_int(m * m * (m + 1) * 1.5)]
        frow = [str(m), "%.1f" % (m * m * (m + 1) * 1.5)]
        for meth in meths:
            rs = d.get(("holes-m%d" % m, meth), [])
            solved = [r for r in rs if solved_ok(r)]
            draws = [r["stats"]["draws"] for r in solved]
            if meth == "sa":
                for r in rs:
                    ops = {o["name"]: o for o in r.get("operators", [])}
                    tot = sum(o["draws"] for o in ops.values())
                    if tot:
                        qs.append(sum(ops[k]["draws"] for k in ("move", "swap") if k in ops) / tot)
                    if "kempe" in ops:
                        kempe["draws"] += ops["kempe"]["draws"]
                        kempe["applied"] += ops["kempe"]["applied"]
            mean = sum(draws) / len(draws) if draws else None
            bm = [x for x in (mean_draws(m, meth, b) for b in boot) if x is not None]
            lo, hi = (pct(bm, 0.025), pct(bm, 0.975)) if bm else (None, None)
            row.append(("--" if mean is None else T.fmt_int(mean)) + ("" if len(solved) == len(rs) else
                                                                      " (%d/%d)" % (len(solved), len(rs))))
            frow += ["%.2f" % mean if mean else "nan", "%.2f" % (mean - lo) if mean else "nan",
                     "%.2f" % (hi - mean) if mean else "nan"]
            applied = [sum(o["applied"] for o in r.get("operators", [])) for r in solved]
            out["%d/%s" % (m, meth)] = {"runs": len(rs), "solved": len(solved), "mean_draws": mean,
                                         "draws_ci95": [lo, hi],
                                         "mean_applied": sum(applied) / len(applied) if applied else None,
                                         "mean_work": sum(r["work"] for r in solved) / len(solved) if solved else None,
                                         "mean_elapsed_ms": sum(r["elapsed_ms"] for r in solved) / len(solved) if solved else None,
                                         "timed_out": sum(1 for r in rs if r.get("stop_reason") == "clock")}
        body.append(row)
        figrows.append(frow)

    def fit(pts):
        if len(pts) < 3:
            return None
        mx = sum(x for x, _ in pts) / len(pts)
        my = sum(y for _, y in pts) / len(pts)
        return sum((x - mx) * (y - my) for x, y in pts) / sum((x - mx) ** 2 for x, _ in pts)

    def slope(meth, sample=None):
        pts = []
        for m in ms:
            v = out["%d/%s" % (m, meth)]["mean_draws"] if sample is None else mean_draws(m, meth, sample)
            if v:
                pts.append((math.log(m), math.log(v)))
        return fit(pts)

    slope_ci = {}
    for meth in meths:
        bs = [x for x in (slope(meth, b) for b in boot) if x is not None]
        slope_ci[meth] = (pct(bs, 0.025), pct(bs, 0.975)) if bs else (None, None)
    out["slope_ci95"] = slope_ci
    out["kempe_sa"] = kempe
    sl = {m: slope(m) for m in meths}
    out["slopes"] = sl
    out["q_sa"] = sum(qs) / len(qs) if qs else None
    devs = [abs(out["%d/sa" % m]["mean_draws"] / (m * m * (m + 1) * 1.5) - 1) for m in ms if m >= 8 and out["%d/sa" % m]["mean_draws"]]
    fact("holesMaxDevPct", "%d" % math.ceil(100 * max(devs)) if devs else "--")
    fact("holesSaFour", T.fmt_int(out["4/sa"]["mean_draws"]) if out["4/sa"]["mean_draws"] else "--")
    fact("holesPredFour", T.fmt_int(4 * 4 * 5 * 1.5))
    sa_ok = all(0.5 <= out["%d/sa" % m]["mean_draws"] / (m * m * (m + 1) * 1.5) <= 2
                for m in ms if out["%d/sa" % m]["mean_draws"] and out["%d/sa" % m]["solved"] == out["%d/sa" % m]["runs"])
    # every cell of the design must be present; an empty cell or an absent slope never satisfies H8
    full = all(out["%d/%s" % (m, meth)]["runs"] == len(seeds) > 0 for m in ms for meth in meths)
    gc_ok = all(out["%d/gc-alns" % m]["solved"] == out["%d/gc-alns" % m]["runs"] > 0 for m in ms)
    out["H8"] = full and sa_ok and gc_ok and sl["gc-alns"] is not None and sl["gc-alns"] < 0.5 and \
        sl["gc-no-shift"] is not None and sl["gc-no-shift"] >= 0.5
    summary["E4"] = out
    body.append("\\midrule")
    body.append(["slope", "3"] + [fr(sl[m], 2) for m in meths])
    T.write_table(os.path.join(tab, "holes.tex"),
                  "Experiment 4: mean number of operator draws to remove the gap of $I_m$ from the one-gap start "
                  "$\\sigma_0$ (10 seeds; in brackets, runs that removed it within the cap of $40m^3$ candidates when not "
                  "all did), the prediction $m^2(m+1)/q$ of Proposition~\\ref{prop:hole} for single-move search with "
                  "$q=2/3$, and the least-squares slope of $\\log(\\text{draws})$ on $\\log m$.",
                  "tab:holes", ["$m$", "prediction", "SA", "ALNS", "ALNS($\\theta_{\\mathrm{GC}}$)", "GC-ALNS",
                                "GC $-$ shift"], body, small=True)
    T.write_dat(os.path.join(fig, "holes.dat"), ["m", "pred"] + [c for x in meths for c in
                (x.replace("-", ""), x.replace("-", "") + "lo", x.replace("-", "") + "hi")], figrows)
    fact("holesSlopeGc", fr(sl["gc-alns"], 2))
    fact("holesSlopeSa", fr(sl["sa"], 2))
    fact("holesSlopeNoShift", fr(sl["gc-no-shift"], 2))
    fact("holesSlopeAlns", fr(sl["alns"], 2))
    fact("holesSlopeBase", fr(sl["base"], 2))
    fact("holesQsa", fr(out["q_sa"], 2))
    fact("holesGcMax", fr(max(out["%d/gc-alns" % m]["mean_draws"] or 0 for m in ms), 1))
    fact("holesSlopeGcLo", fr(slope_ci["gc-alns"][0], 2))
    fact("holesSlopeGcHi", fr(slope_ci["gc-alns"][1], 2))
    fact("holesSlopeSaLo", fr(slope_ci["sa"][0], 2))
    fact("holesSlopeSaHi", fr(slope_ci["sa"][1], 2))
    fact("holesSlopeNoShiftLo", fr(slope_ci["gc-no-shift"][0], 2))
    fact("holesSlopeNoShiftHi", fr(slope_ci["gc-no-shift"][1], 2))
    fact("holesKempeDraws", T.fmt_int(kempe["draws"]))
    fact("holesKempeApplied", T.fmt_int(kempe["applied"]))
    opt_int = lambda x: "--" if x is None else T.fmt_int(x)
    fact("holesSaFourLo", opt_int(out["4/sa"]["draws_ci95"][0]))
    fact("holesSaFourHi", opt_int(out["4/sa"]["draws_ci95"][1]))
    g4, g64 = out["4/gc-alns"], out["64/gc-alns"]
    fact("holesGcAppliedMax", fr(max(out["%d/gc-alns" % m]["mean_applied"] or 0 for m in ms), 1))
    fact("holesGcWorkFour", opt_int(g4["mean_work"]))
    fact("holesGcWorkSixtyFour", opt_int(g64["mean_work"]))
    fact("holesClockStops", str(sum(v["timed_out"] for k, v in out.items() if isinstance(v, dict) and "timed_out" in v)))


# ---- Experiment 5: budget response --------------------------------------------------------------------------

def exp5(res, tab, fig):
    d5 = load(res, "E5-budget")
    d1 = load(res, "E1-compare")
    if not d5:
        print("E5: no records")
        return
    rows, cols = flat_rows(d5, ["instance", "budget", "config"])
    write_csv(os.path.join(res, "E5-budget.csv"), rows, cols)
    budgets = [75, 150, 300, 600, 1200]
    meths = ["alns", "alns-star", "gc-alns"]
    body, figrows = [], []
    out = {}
    for t in budgets:
        row = [str(t)]
        frow = [str(t)]
        meds = {}
        for m in meths:
            if t == 300:
                rs = [r for r in d1.get(("univ-11", m), []) if r["seed"] <= 5]
            else:
                rs = d5.get(("univ-11", "t%d" % t, m), [])
            if len(rs) != 5:
                print("E5: incomplete", t, m, len(rs))
            ks = keys(rs)
            meds[m] = (T.median_key(ks) if ks else None, rs)
            row.append(cell(meds[m][0]))
            fs = [k[2] for k in ks if T.complete_key(k)]
            if ks and T.complete_key(meds[m][0]) and len(fs) == len(ks):
                med = meds[m][0][2]
                frow += ["%.1f" % med, "%.1f" % (med - min(fs)), "%.1f" % (max(fs) - med)]
            else:
                frow += ["nan", "nan", "nan"]
            out.setdefault("range", {})["%d/%s" % (t, m)] = [min(fs), max(fs)] if fs else None
        r = ratio_or_none(meds["gc-alns"][1], meds["alns-star"][1])
        row.append(fr(r))
        out[t] = {m: meds[m][0] for m in meths}
        out[t]["ratio_gc_star"] = r
        body.append(row)
        figrows.append(frow)

    def slope(m):
        pts = [(math.log(t), math.log(out[t][m][2])) for t in budgets if out[t][m] and T.complete_key(out[t][m])]
        if len(pts) < 3:
            return None
        mx = sum(x for x, _ in pts) / len(pts)
        my = sum(y for _, y in pts) / len(pts)
        return sum((x - mx) * (y - my) for x, y in pts) / sum((x - mx) ** 2 for x, _ in pts)

    sl = {m: slope(m) for m in meths}
    out["slopes"] = sl
    summary["E5"] = out
    body.append("\\midrule")
    body.append(["slope"] + [fr(sl[m], 2) for m in meths] + [""])
    # equivalent budget: the budget ALNS* needs to reach GC-ALNS's median at 300 s (log-log interpolation)
    T.write_table(os.path.join(tab, "budget.tex"),
                  "Experiment 5: median $f$ on the whole university (\\texttt{univ-11}, 5 runs per budget; the 300\\,s "
                  "column reuses runs 1--5 of Experiment 1), the geometric-mean ratio of $f+1$ of GC-ALNS to ALNS$^{*}$, and "
                  "the least-squares slope of $\\log f$ on $\\log t$.",
                  "tab:budget", ["budget (s)", "ALNS", "ALNS$^{*}$", "GC-ALNS", "GC/ALNS$^{*}$"], body, small=True)
    T.write_dat(os.path.join(fig, "budget.dat"), ["t"] + [c for x in ("alns", "alnsstar", "gc") for c in
                                                         (x, x + "lo", x + "hi")], figrows)
    for m in meths:
        fact("budSlope" + T.macro_name(m.replace("-", "")), fr(sl[m], 2))
    # the budget at which ALNS* matches GC-ALNS at 75 s
    gc75 = out[75]["gc-alns"]
    if gc75 and T.complete_key(gc75):
        cross = None
        for a, b in zip(budgets, budgets[1:]):
            fa, fb = out[a]["alns-star"], out[b]["alns-star"]
            if fa and fb and T.complete_key(fa) and T.complete_key(fb) and fa[2] >= gc75[2] >= fb[2]:
                cross = math.exp(math.log(a) + (math.log(gc75[2]) - math.log(fa[2])) /
                                 (math.log(fb[2]) - math.log(fa[2])) * (math.log(b) - math.log(a)))
        fact("budCross", "--" if cross is None else "%d" % round(cross))
        rg = out["range"]
        fact("budGcSeventyFive", T.fmt_int(gc75[2]))
        fact("budGcSeventyFiveMin", T.fmt_int(rg["75/gc-alns"][0]) if rg.get("75/gc-alns") else "--")
        fact("budGcSeventyFiveMax", T.fmt_int(rg["75/gc-alns"][1]) if rg.get("75/gc-alns") else "--")
        for t in (300, 600, 1200):
            # the 300 s point comes from E1; without it (a standalone E5) the value is reported as unavailable
            med, r_ = out[t]["alns-star"], rg.get("%d/alns-star" % t)
            fact("budStar%s" % T.macro_name(str(t)), T.fmt_int(med[2]) if med else "--")
            fact("budStar%sMin" % T.macro_name(str(t)), T.fmt_int(r_[0]) if r_ else "--")
            fact("budStar%sMax" % T.macro_name(str(t)), T.fmt_int(r_[1]) if r_ else "--")
        out["alns_star_budget_to_match_gc75"] = cross
    rmin = [out[t]["ratio_gc_star"] for t in budgets if out[t]["ratio_gc_star"]]
    fact("budRatioMin", fr(min(rmin)) if rmin else "--")
    fact("budRatioMax", fr(max(rmin)) if rmin else "--")


# ---- Experiment 6: ITC-2007 ---------------------------------------------------------------------------------

def exp6(res, tab, root):
    d = load(res, "E6-itc")
    if not d:
        print("E6: no records")
        return
    rows, cols = flat_rows(d, ["instance", "config"])
    write_csv(os.path.join(res, "E6-itc.csv"), rows, cols)
    dx = load(res, "E6x-itc-pricing")
    if dx:
        xr, xc = flat_rows(dx, ["instance", "config"])
        write_csv(os.path.join(res, "E6x-itc-pricing.csv"), xr, xc)
    best = {}
    bk = os.path.join(root, "data", "itc2007", "best-known.csv")
    for line in open(bk):
        if line.startswith("#") or line.startswith("instance"):
            continue
        p = line.strip().split(",")
        best[p[0]] = (int(p[1]), int(p[2]), p[3] == "1")
    # comp03 and comp15 are one problem under renamed identifiers (data/itc2007/equivalence.csv): both rows are
    # shown, but every pooled statistic, correction and count uses the distinct problems only.
    rep = {}
    eq = os.path.join(root, "data", "itc2007", "equivalence.csv")
    if not os.path.exists(eq):
        raise SystemExit("data/itc2007/equivalence.csv is missing")
    for row in csv.DictReader(open(eq)):
        rep[row["file"]] = row["representative"]
    insts = sorted({k[0] for k in d})
    if set(insts) - set(rep):
        raise SystemExit("equivalence.csv does not cover %s" % sorted(set(insts) - set(rep)))
    distinct = [i for i in insts if rep[i] == i]
    arm = lambda i, c: dx.get((i, c), []) if c == "gc-no-pricing" else d.get((i, c), [])

    def pooled(a, b, among):
        xa = [keys(arm(i, a)) for i in among]
        xb = [keys(arm(i, b)) for i in among]
        zz, pp = T.van_elteren(xa, xb)
        ok = [r for r in (ratio_or_none(arm(i, a), arm(i, b)) for i in among) if r]
        return zz, pp, (math.exp(sum(math.log(r) for r in ok) / len(ok)) if ok else None)

    body, ps = [], []
    lower = higher = infeasible = 0
    has_x = bool(dx) and all(len(dx.get((i, "gc-no-pricing"), [])) == len(d.get((i, "base"), [])) for i in insts)
    for i in insts:
        g, b = d.get((i, "gc-alns"), []), d.get((i, "base"), [])
        kg, kb = keys(g), keys(b)
        mg, mb = T.median_key(kg), T.median_key(kb)
        r = ratio_or_none(g, b)
        row = [i + (r"$^{\dagger}$" if rep[i] != i else ""), str(best[i][0]) + ("" if best[i][2] else r"$^{\circ}$"),
               cell(mb), cell(mg)] + ([cell(T.median_key(keys(dx[(i, "gc-no-pricing")])))] if has_x else []) + \
              [fr(r) if r else r"--$^{\ddagger}$", "%.2f" % T.a12(kg, kb), ""]
        body.append(row)
        if rep[i] == i:
            infeasible += sum(1 for k in kg + kb if not T.complete_key(k))
            ps.append(T.mann_whitney_p(kg, kb))
            lower += mg < mb
            higher += mg > mb
    adj = iter(T.holm(ps))
    for row, i in zip(body, insts):
        row[-1] = pstar(next(adj)) if rep[i] == i else "(as comp03)"
    z, p, gm = pooled("gc-alns", "base", distinct)
    z21, p21, gm21 = pooled("gc-alns", "base", insts)
    summary["E6"] = {"distinct_problems": len(distinct), "z": z, "p": p, "gm": gm, "lower": lower, "higher": higher,
                     "H9": not (z < 0 and p < 0.05), "runs_incomplete_or_hard": infeasible,
                     "all_21_files": {"z": z21, "p": p21, "gm": gm21}}
    fact("itcDistinct", str(len(distinct)))
    fact("itcZ", "%.2f" % z)
    fact("itcP", T.fmt_p(p))
    fact("itcGm", fr(gm))
    fact("itcLower", str(lower))
    fact("itcHigher", str(higher))
    fact("itcInfeasible", str(infeasible))
    fact("itcZTwentyOne", "%.2f" % z21)
    if has_x:
        zb, pb, gb = pooled("gc-no-pricing", "base", distinct)
        zg, pg, gg = pooled("gc-no-pricing", "gc-alns", distinct)
        # decomposition on the problems where every run of all three arms is feasible
        common = [i for i in distinct if all(all_complete(arm(i, c)) for c in ("base", "gc-alns", "gc-no-pricing"))]
        lf = [math.log(T.gm_ratio(fvals(arm(i, "gc-alns")), fvals(arm(i, "base")))) for i in common]
        ls = [math.log(T.gm_ratio(fvals(arm(i, "gc-no-pricing")), fvals(arm(i, "base")))) for i in common]
        full_c, struct_c = math.exp(sum(lf) / len(lf)), math.exp(sum(ls) / len(ls))
        share = (sum(ls) / len(ls)) / (sum(lf) / len(lf))
        summary["E6x"] = {"vs_base": [zb, pb, gb], "vs_gc": [zg, pg, gg], "common_problems": len(common),
                          "full_vs_base_common": full_c, "structural_vs_base_common": struct_c,
                          "structural_share_of_log_contrast": share}
        fact("itcNoPricingZ", "%.2f" % zb)
        fact("itcNoPricingP", T.fmt_p(pb))
        fact("itcNoPricingGm", fr(gb))
        fact("itcNoPricingVsGcZ", "%.2f" % zg)
        fact("itcNoPricingVsGcP", T.fmt_p(pg))
        fact("itcNoPricingVsGcGm", fr(gg))
        fact("itcCommon", str(len(common)))
        fact("itcCommonFull", "%.3f" % full_c)
        fact("itcCommonStruct", "%.3f" % struct_c)
        fact("itcStructShare", "%d" % round(100 * share))
    T.write_table(os.path.join(tab, "itc.tex"),
                  "Experiment 6: ITC-2007 curriculum-based course timetabling (official cost, 5 runs of 120\\,s): the "
                  "best-known value (Ceschia et al., 2023; $^{\\circ}$: not proved optimal), the median cost of "
                  "ALNS($\\theta_{\\mathrm{GC}}$), GC-ALNS and, in an exploratory arm added after an interim look at this "
                  "experiment, GC-ALNS without gap pricing; then, for GC-ALNS against ALNS($\\theta_{\\mathrm{GC}}$), the "
                  "geometric-mean ratio of cost$+1$, $\\hat A_{12}$ and the Mann--Whitney $p$, Holm-adjusted over the "
                  "%d distinct problems. $^{\\dagger}$\\,comp15 is comp03 under renamed identifiers; it is shown but "
                  "excluded from every pooled statistic. $^{\\ddagger}$\\,No ratio: the run with seed 2 of "
                  "each of the two methods ended with hard violations, and a ratio of costs is formed only when every run of "
                  "both methods is feasible; the medians, $\\hat A_{12}$ and $p$ rank infeasible runs last." % len(distinct),
                  "tab:itc", ["instance", "best known", "ALNS($\\theta_{\\mathrm{GC}}$)", "GC-ALNS"] +
                  (["GC $-$ pricing"] if has_x else []) + ["ratio", "$\\hat A_{12}$", "$p$"], body,
                  small=True, colsep="4pt")


# ---- instances -------------------------------------------------------------------------------------------

def instances(res, tab):
    p = os.path.join(res, "instances.csv")
    if not os.path.exists(p):
        print("instances.csv missing (scripts/describe_instances.py)")
        return
    rows = list(csv.DictReader(open(p)))
    by = {r["name"]: r for r in rows}
    body = []
    for name in DEV + TEST:
        r = by[name]
        body.append([name, T.fmt_int(int(r["classes"])), T.fmt_int(int(r["movable"])), r["fixed"],
                     T.fmt_int(int(r["multi_group"])), r["lecturers"], r["groups"], r["rooms"], r["kmax_gc"],
                     T.fmt_int(float(r["planted_objective"]))])
        if name in ("multi4-3", "yuf-11"):
            body.append("\\midrule")
    T.write_table(os.path.join(tab, "instances.tex"),
                  "The generated instances (development instances above the first rule, test instances below it): classes, movable classes, fixed classes, classes with more than one group "
                  "(lecture streams), lecturers, groups and subgroups, rooms, the largest ruin of GC-ALNS "
                  "$k_{\\max}=\\max(4,\\mathrm{round}(0.55\\sqrt{n_{\\mathrm{mov}}}))$ and the objective of the planted "
                  "feasible schedule (a feasibility witness, not a good timetable).",
                  "tab:instances", ["instance", "classes", "movable", "fixed", "multi-group", "lect.", "groups",
                                    "rooms", "$k_{\\max}$", "planted $f$"], body, small=True, wide=True)
    test = [by[n] for n in TEST]
    fact("instMinClasses", T.fmt_int(min(int(r["classes"]) for r in test)))
    fact("instMaxClasses", T.fmt_int(max(int(r["classes"]) for r in test)))
    fact("instUnivClasses", T.fmt_int(int(by["univ-11"]["classes"])))


# ---- main ---------------------------------------------------------------------------------------------------

def main():
    ap = argparse.ArgumentParser()
    here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    ap.add_argument("--results", default=os.path.join(here, "results"))
    ap.add_argument("--out", default=None)
    ap.add_argument("--allow-incomplete", action="store_true",
                    help="analyse a partial or quick rerun: tables are written, but no hypothesis is evaluated")
    a = ap.parse_args()
    problems = check_design(a.results)
    for exp, why in sorted(problems.items()):
        print("INCOMPLETE %s: %s" % (exp, why))
    if problems and not a.allow_incomplete:
        sys.exit("the design is incomplete (above); nothing was written. Complete the runs, or pass "
                 "--allow-incomplete for a partial analysis without hypothesis outcomes")
    out = a.out or (os.path.dirname(here) if os.path.exists(os.path.join(os.path.dirname(here), "main.tex")) else here)
    tab, fig = os.path.join(out, "tables"), os.path.join(out, "figures")
    os.makedirs(tab, exist_ok=True)
    os.makedirs(fig, exist_ok=True)
    instances(a.results, tab)
    exp0(a.results, tab)
    exp1(a.results, tab, fig)
    exp2(a.results, tab)
    exp3(a.results, tab, fig)
    exp4(a.results, tab, fig)
    exp5(a.results, tab, fig)
    exp6(a.results, tab, here)
    summary["design_complete"] = not problems
    if problems:
        summary["design_problems"] = problems
        # no hypothesis outcome is reported from an incomplete design
        for part in summary.values():
            if isinstance(part, dict):
                for k in [k for k in part if re.fullmatch(r"H[0-9]+", str(k))]:
                    part[k] = "not evaluated: incomplete design"
                for v in part.values():
                    if isinstance(v, dict) and "H6" in v:
                        v["H6"] = "not evaluated: incomplete design"
    T.write_macros(os.path.join(tab, "facts.tex"), {"fact" + k[0].upper() + k[1:]: v for k, v in facts.items()})
    with open(os.path.join(a.results, "summary.json"), "w") as f:
        json.dump(summary, f, indent=1, default=str)
    print("tables and figure data written to %s; %d facts" % (out, len(facts)))


if __name__ == "__main__":
    main()
