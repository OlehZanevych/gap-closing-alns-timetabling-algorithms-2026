#!/usr/bin/env python3
"""Which ITC-2007 files are the same problem under renamed identifiers.

    python3 scripts/ctt_equivalence.py data/itc2007            # print the classes
    python3 scripts/ctt_equivalence.py data/itc2007 --write    # (re)write data/itc2007/equivalence.csv
    python3 scripts/ctt_equivalence.py data/itc2007 --check    # verify equivalence.csv against the files

Two files are taken as the same problem when their canonical forms agree: every course, teacher, room and
curriculum identifier replaced by its position of first appearance, the courses of a curriculum sorted,
and the instance name dropped.  The canonical form keeps everything the official cost depends on (counts,
lectures, minimum working days, students, capacities, curricula, unavailabilities).  equivalence.csv lists
each file, the representative of its class (the lowest-numbered file) and the SHA-256 of the file; it ships
with the results so that the analysis can count distinct problems without the third-party files.
Standard library only."""
import argparse
import hashlib
import os
import sys


def canonical(path):
    sec, ids, out = None, {}, []

    def idx(kind, name):
        d = ids.setdefault(kind, {})
        d.setdefault(name, len(d))
        return "%s%d" % (kind, d[name])

    for raw in open(path):
        line = raw.strip()
        if not line:
            continue
        if line.startswith("END"):
            break
        if line.endswith(":") and line.isupper():
            sec = line
            out.append(line)
            continue
        if sec is None:
            if not line.startswith("Name:"):
                out.append(line)
            continue
        t = line.split()
        if sec == "COURSES:":
            out.append(" ".join([idx("C", t[0]), idx("T", t[1])] + t[2:]))
        elif sec == "ROOMS:":
            out.append(" ".join([idx("R", t[0])] + t[1:]))
        elif sec == "CURRICULA:":
            out.append(" ".join([idx("Q", t[0]), t[1]] + sorted(idx("C", c) for c in t[2:])))
        elif sec == "UNAVAILABILITY_CONSTRAINTS:":
            out.append(" ".join([idx("C", t[0])] + t[1:]))
        else:
            out.append(line)
    return "\n".join(out)


def classes(folder):
    files = sorted(f for f in os.listdir(folder) if f.endswith(".ctt"))
    canon = {f: hashlib.sha256(canonical(os.path.join(folder, f)).encode()).hexdigest() for f in files}
    rep = {}
    for f in files:
        rep.setdefault(canon[f], f[:-4])
    return [(f[:-4], rep[canon[f]], hashlib.sha256(open(os.path.join(folder, f), "rb").read()).hexdigest()) for f in files]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("folder")
    ap.add_argument("--write", action="store_true")
    ap.add_argument("--check", action="store_true")
    a = ap.parse_args()
    rows = classes(a.folder)
    text = "file,representative,sha256\n" + "".join("%s,%s,%s\n" % r for r in rows)
    path = os.path.join(a.folder, "equivalence.csv")
    if a.write:
        open(path, "w").write(text)
        print("wrote %s: %d files, %d distinct problems" % (path, len(rows), len({r[1] for r in rows})))
    elif a.check:
        ok = os.path.exists(path) and open(path).read() == text
        print("equivalence.csv %s the %d files present" % ("matches" if ok else "DOES NOT MATCH", len(rows)))
        return 0 if ok else 1
    else:
        for f, r, _ in rows:
            print(f, r, "" if f == r else "(duplicate)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
