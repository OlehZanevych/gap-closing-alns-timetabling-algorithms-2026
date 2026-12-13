#!/usr/bin/env python3
"""Run the jobs of one experiment, as `gcalns plan EXP` lists them, a fixed number at a time.

    python3 scripts/run_jobs.py JOBS.tsv [--parallel 2] [--bin build/gcalns] [--log FILE]
    build/gcalns plan E1-compare | python3 scripts/run_jobs.py - --parallel 2

A job whose record (the .json named in its first column) already exists is skipped, so an interrupted
experiment is resumed by running the same command again; a record appears only when its run is complete
(gcalns writes it to a temporary file and renames it).  An existing record is reused only if it is the run
the job describes (instance, method, seed, budgets, parameters, gap scale, initial schedule, and its schedule
file when one is requested); any other existing record stops the runner rather than being reused or
overwritten.  A failed job is reported and
counted, never retried silently, and the exit status is non-zero if any job failed.

The runner also keeps JOBS.digests.json next to the job list: the SHA-256 of the executable and of every
instance and initial schedule the jobs read.  If records already exist and any of these has changed since
they were written (a rebuilt executable, a changed default, an edited input), the runner stops instead of
mixing records of two programs or two inputs in one experiment; --accept-changed-inputs overrides this
deliberately.  Standard library only."""
import argparse
import hashlib
import json
import os
import subprocess
import sys
import time

COLUMNS = ["out", "instance", "method", "seed", "time_ms", "candidates", "params", "gap_scale", "init",
           "sample_ms", "sample_candidates", "save_schedule"]


def load(path):
    try:
        with open(path) as f:
            return json.load(f)
    except (OSError, ValueError):
        return None


def _same_params(recorded, given):
    """The record lists every parameter the method consulted with the value it used; every parameter the job
    gives must be among them with the same value (compared as numbers when both parse as numbers)."""
    for kv in filter(None, given.split(",")):
        k, _, v = kv.partition("=")
        if k not in recorded:
            return False
        try:
            if float(recorded[k]) != float(v):
                return False
        except ValueError:
            if recorded[k] != v:
                return False
    return True


def mismatch(job, rec):
    """Why an existing record does not belong to this job (None when it does).  A record is reused only when
    it is the run the job asks for: same instance, method, seed, budget, parameters, gap scale and initial
    schedule, and with its schedule file when the job saves one."""
    if rec is None:
        return "no record"
    checks = [("instance", rec.get("instance") == job["instance"]),
              ("method", rec.get("method") == job["method"]),
              ("seed", str(rec.get("seed")) == job["seed"]),
              ("time budget", str(rec.get("budget", {}).get("time_ms")) == job["time_ms"]),
              ("candidate budget", str(rec.get("budget", {}).get("candidates")) == job["candidates"]),
              ("parameters", _same_params(rec.get("params", {}), job["params"])),
              ("gap scale", float(rec.get("gap_scale", 1)) == float(job["gap_scale"])),
              ("initial schedule", rec.get("init", "-") == job["init"])]
    if job["save_schedule"] == "1":
        sol = job["out"][:-5] + ".sol"
        checks.append(("schedule file", os.path.exists(sol) or os.path.exists(sol + ".gz")))
    bad = [name for name, ok in checks if not ok]
    return ", ".join(bad) if bad else None


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def digests(binary, jobs):
    files = sorted({j["instance"] for j in jobs} | {j["init"] for j in jobs if j["init"] != "-"})
    return {"executable": sha256(binary), "inputs": {f: sha256(f) for f in files}}


def done(path):
    return load(path) is not None


def command(binary, job):
    cmd = [binary, "run", "--instance", job["instance"], "--method", job["method"], "--seed", job["seed"],
           "--time-ms", job["time_ms"], "--out", job["out"]]
    if job["candidates"] != "0":
        cmd += ["--candidates", job["candidates"]]
    if job["params"]:
        cmd += ["--params", job["params"]]
    if job["gap_scale"] != "1":
        cmd += ["--gap-scale", job["gap_scale"]]
    if job["init"] != "-":
        cmd += ["--init", job["init"]]
    if job["sample_ms"] != "0":
        cmd += ["--sample-ms", job["sample_ms"]]
    if job["sample_candidates"] != "0":
        cmd += ["--sample-candidates", job["sample_candidates"]]
    if job["save_schedule"] == "1":
        cmd += ["--sol", job["out"][:-5] + ".sol"]
    return cmd


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("jobs")
    ap.add_argument("--parallel", type=int, default=1)
    ap.add_argument("--bin", default="build/gcalns")
    ap.add_argument("--log", default=None)
    ap.add_argument("--accept-changed-inputs", action="store_true")
    a = ap.parse_args()
    src = sys.stdin if a.jobs == "-" else open(a.jobs)
    jobs = []
    for line in src:
        line = line.rstrip("\n")
        if not line:
            continue
        parts = line.split("\t")
        if len(parts) != len(COLUMNS):
            sys.exit("malformed job line (%d columns): %s" % (len(parts), line[:120]))
        jobs.append(dict(zip(COLUMNS, parts)))
    outs = [j["out"] for j in jobs]
    if len(set(outs)) != len(outs):
        sys.exit("two jobs write the same record")
    todo, stale = [], []
    for j in jobs:
        why = mismatch(j, load(j["out"]))
        if why == "no record":
            todo.append(j)
        elif why:
            stale.append((j["out"], why))
    if stale:
        for out, why in stale[:20]:
            print("STALE %s: differs from its job in %s" % (out, why))
        sys.exit("%d existing records do not match their jobs; move them away (they are never overwritten "
                 "silently) and run again" % len(stale))
    # the executable and the inputs must be those that wrote the existing records
    now = digests(a.bin, jobs)
    dpath = (a.jobs if a.jobs != "-" else "stdin") + ".digests.json"
    have = len(jobs) - len(todo)
    if a.jobs != "-" and os.path.exists(dpath) and have:
        old = json.load(open(dpath))
        changed = (["executable"] if old.get("executable") != now["executable"] else []) + \
            sorted(f for f in now["inputs"] if old.get("inputs", {}).get(f) != now["inputs"][f])
        if changed and not a.accept_changed_inputs:
            sys.exit("%d existing records were written with a different %s; move them away, or pass "
                     "--accept-changed-inputs" % (have, ", ".join(changed[:5])))
    elif a.jobs != "-" and have and not os.path.exists(dpath) and not a.accept_changed_inputs:
        sys.exit("%d records exist but %s does not: their executable and inputs cannot be verified; pass "
                 "--accept-changed-inputs to reuse them anyway" % (have, dpath))
    if a.jobs != "-":
        with open(dpath, "w") as f:
            json.dump(now, f, indent=1, sort_keys=True)
    log = open(a.log, "a") if a.log else None
    print("%d jobs, %d done, %d to run, %d at a time" % (len(jobs), len(jobs) - len(todo), len(todo), a.parallel),
          flush=True)
    running, failed, finished = [], 0, 0
    t0 = time.time()
    while todo or running:
        while todo and len(running) < a.parallel:
            j = todo.pop(0)
            os.makedirs(os.path.dirname(j["out"]) or ".", exist_ok=True)
            p = subprocess.Popen(command(a.bin, j), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            running.append((p, j, time.time()))
        time.sleep(0.2)
        still = []
        for p, j, ts in running:
            if p.poll() is None:
                still.append((p, j, ts))
                continue
            out = p.stdout.read().strip()
            finished += 1
            ok = p.returncode == 0 and done(j["out"])
            if not ok:
                failed += 1
            msg = "%s %s rc=%d %.0fs %s" % (time.strftime("%Y-%m-%d %H:%M:%S"), "ok  " if ok else "FAIL", p.returncode,
                                            time.time() - ts, out.replace("\n", " | "))
            print(msg, flush=True)
            if log:
                log.write(msg + "\n")
                log.flush()
        running = still
    print("finished %d jobs in %.0f s, %d failed" % (finished, time.time() - t0, failed), flush=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
