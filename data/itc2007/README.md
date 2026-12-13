# The ITC-2007 curriculum-based instances

Experiment 6 (`E6-itc`) and its exploratory arm (`E6x-itc-pricing`) run on the twenty-one instances of the
curriculum-based track of the second International Timetabling Competition (ITC-2007). They are third-party
data and are **not redistributed in this repository**: put `comp01.ctt` … `comp21.ctt` in this directory and
`build/gcalns plan E6-itc` will list their runs. Without all 21 of them `plan E6-itc` and `plan E6x-itc-pricing`
stop with an error (a shorter plan would be an incomplete design); `scripts/run_all.sh --skip-itc` leaves both
experiments out explicitly, and every other experiment runs as before. (`.gitignore` excludes `*.ctt` from this
directory.)

Sources: the competition's own pages (Queen's University Belfast, https://www.eeecs.qub.ac.uk/itc2007/), which
distribute the original `.ctt` files, and OPTHUB (https://opthub.uniud.it), which distributes the instances in
the extended `.ectt` format together with published results. The reader here takes `.ctt`. Whatever source
you take them from, check them against `SHA256SUMS`, which records the twenty-one files the article's numbers
were produced from:

```bash
sha256sum -c SHA256SUMS          # or: python3 scripts/check_data.py (it checks these files when present)
```

The reader (`src/itc/ctt.cpp`) validates each file against its own declared counts — courses, rooms,
curricula and unavailability constraints — and refuses one that does not match.

## What this directory ships

| file | content |
|---|---|
| `README.md` | this file |
| `SHA256SUMS` | SHA-256 of the 21 `.ctt` files used |
| `best-known.csv` | the UD2 best-known upper and lower bounds (Ceschia, Di Gaspero and Schaerf, 2023), with a flag for the seventeen instances where they coincide; not results of this work and not verified here |
| `equivalence.csv` | which files are the same problem (below) |

## Two files, one problem

`comp03` and `comp15` are the same problem under renamed course, teacher, room and curriculum identifiers:
their canonical forms (every identifier replaced by its position of first appearance, the instance name
dropped) are identical. `equivalence.csv` lists each file, the representative of its class and the file's
SHA-256;

```bash
python3 scripts/ctt_equivalence.py data/itc2007 --check
```

verifies it against the files present. The article's table keeps both rows, as the benchmark does, but every
pooled statistic, multiplicity correction and count of instances in `scripts/analyse.py` uses the 20 distinct
problems, keeping `comp03`.

## How an instance is run

`gcalns run --instance data/itc2007/compNN.ctt ...` maps the problem onto the model of the article: every
lecture is a class, every curriculum and every course a group entity (so two lectures of one curriculum or of
one course cannot share a period), the rooms keep their capacities, and the native weights of the nine bucket
terms are set to zero. The official soft cost (room capacity, minimum working days, curriculum compactness,
room stability) enters the search as additional terms, and every reported cost comes from the separate
official-rules scorer in `src/itc/ctt.cpp`, which reads the `.ctt` file and shares no code with the evaluator.
That scorer counts each violated hard constraint once, while the bucket evaluator counts clash incidences
(one pair of lectures of a course collides on the course entity, on the teacher and on every curriculum of the
course), so the two hard counts are compared only on whether they vanish together.
