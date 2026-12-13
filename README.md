# Gap-Closing ALNS for university course timetabling

Code, input data and per-run records for the article *Closing the Gaps: A Gap-Closing Adaptive Large
Neighbourhood Search for University Course Timetabling* (O. Zanevych, V. Kukharskyy), submitted to
*Algorithms* (MDPI). Repository:
<https://github.com/OlehZanevych/gap-closing-alns-timetabling-algorithms-2026>.

In timetables built by a good adaptive large neighbourhood search (ALNS), almost all of the remaining
objective is made of *gaps*: idle periods between the classes of a lecturer or a student group on one day.
On a constructed family of instances, a gap that no single move can close without a clash behaves as a hole
that migrates along a chain of classes, and uniformly random single moves need a number of draws cubic in the
chain length to remove it.
**GC-ALNS** keeps the ALNS frame (ruin and recreate, adaptive operator weights, annealing acceptance) and
adds four components aimed at that mechanism:

| component | what it does | parameters |
|---|---|---|
| gap pricing | the insertion scan prices a change of a person's gaps by its marginal cost under the search cost f̃, w = β(2Π + ½) | `aligned=1` |
| block shift with repair | a run of classes next to a gap moves one step into it; the classes it then collides with are re-inserted | `shift=1,shiftRepair=1,shiftPick=1` |
| one-day closure ruin | a day with a gap, together with every movable class its participants have that day | `closure=1` |
| two-day closure ruin | the same for two days of one person, so that a class held by a fixed class can change day | `twoDay=0.5` |

Everything else in GC-ALNS (ruin sizes growing as √n, connected-first insertion order with rescue, the
rescue ruin, the annealing schedule) is shared ALNS machinery, and the baseline ALNS\* is re-tuned over
the same shared parameters by the same configuration search (Experiment 0).

**Two objectives.** With the nine counters Π₁…Π₉ (Π₇, Π₈: lecturer and group gaps, Π₉: mixed online/on-site
days, all multiples of ½), the *objective* f = Σ_{i≤6} βᵢΠᵢ² + Σ_{i≥7} βᵢ round(Πᵢ)² rounds the three soft totals
half away from zero; it defines the quality of a schedule (the key (unplaced, hard, f) chooses the incumbent and
the reported result, and `validate.cpp` recomputes it). The *search cost* f̃ = Σ βᵢΠᵢ² uses the unrounded totals;
it drives the annealing acceptance (`State::surrogate`) and the insertion scan, and gap pricing is a property of
f̃. The self-test checks both on hand-computed fixtures with Π₈ = ½ (f = 20, f̃ = 5) and Π₈ = 3/2 (f = 80, f̃ = 45).

## Experiments

| experiment | what it measures | runs |
|---|---|---|
| `E0-tune` | 20 shared configurations × {without, with the four components} × 3 seeds × 5 development instances; selects ALNS\* | 600 |
| `E1-compare` | SA, ALNS, ALNS\*, GC-ALNS on 14 test instances (8 faculties, 4 multi-faculty groups, 2 universities), 10 runs | 560 |
| `E2-ablation` | the components added one at a time and removed one at a time, 10 test instances, 10 runs | 700 |
| `E2x-twoday-only` | exploratory, added after review: ALNS(θ_GC) with the two-day closure alone, E2's instances and seeds | 100 |
| `E3-weights` | the gap weights scaled by 0, ¼ and 4: does the gain of the structural components follow the weight of the gaps? | 720 |
| `E4-holes` | the window-migration family I_m, m = 4, 8, 16, 32, 48, 64: operator draws to close one gap, against the theory | 300 |
| `E5-budget` | the whole university at 75–1200 s | 60 |
| `E6-itc` | ITC-2007 curriculum-based timetabling, whose cost has no gap term | 210 |
| `E6x-itc-pricing` | exploratory, added after an interim look at E6: GC-ALNS without gap pricing on ITC-2007 | 105 |

The hypotheses were prespecified in a dated analysis plan (`PLAN.md`) before the runs on the test instances;
its dated amendments and additions explain every later change. They are in the article and, with their
outcomes, in `results/summary.json` after the analysis. Every experiment is a list of independent
runs produced by `build/gcalns plan EXP`; one run is one process (`build/gcalns run ...`) that writes one JSON
record under `results/runs/EXP/`.

## Checking the implementation first

```bash
./build/gcalns instances --data data
./build/gcalns selftest
python3 scripts/check_stats.py
python3 scripts/check_data.py
```

`selftest` takes a few seconds and checks:

* **the data** — the planted schedule of every generated instance is feasible (so a residual hard cost is
  never the generator's fault), and an instance written in the plain-text format and read back scores exactly
  as the original;
* **the objective** — the incremental evaluator is compared term by term with the independent validator along
  a random walk of placements: two implementations of the objective that share no code cannot be wrong in the
  same way; and two hand-computed fixtures with half-integer gap totals check f and f̃ against stated values;
* **the propositions of the article, on the implementation** — on I_m (m = 3, 6, 10) the feasible complete
  schedules are exactly σ₀ … σ_m, the objective is flat on them except at σ_m, and from σ_h exactly two single
  moves are clash-free (Proposition 1(a, b)); one applied block shift closes the gap from σ₀ in every seed
  (Proposition 3); the victim sets that the kernel's one-day and two-day closure selectors actually draw leave
  no clash with a remaining movable class on the freed days, and the person never blocks a transfer between the
  two days (Propositions 5 and 6), on a faculty and a multi-faculty instance; the gap pricing identity
  (Proposition 2); and a run that reaches the optimum with its last candidate reports it as such;
* **the configurations** — each of the 51 configurations the experiments use reads every parameter it is given
  (an unread parameter is an error) and switches on exactly the components its name says (operator and
  selector counts); GC-ALNS under a candidate budget is deterministic.

Two further commands describe saved schedules: `gcalns windows X.tt S.sol` reports the idle bells, the gaps
(maximal idle stretches per person, day and calendar week) and how many of them have a fixed class immediately
before or after them; `gcalns closure-coverage X.tt S.sol [--kmin 3 --ksqrt 0.55 --draws 300 --seed 1]` draws
the one-day and two-day closure selectors at ruin sizes uniform in [kmin, kmax] and reports how often they removed
all of the person's own classes and the whole set of Propositions 5 and 6, over all draws and over those whose
focal person has a gap on the source day, and how often the two-day selector reused the source day. `scripts/diagnose_schedules.py` runs
both on the 560 saved schedules of Experiment 1 (`results/E1-schedule-diagnostics.csv`,
`results/E1-closure-coverage.csv`, read by `analyse.py`).

`check_stats.py` checks `scripts/ttstats.py` against definitions rather than another library: the exact
Mann–Whitney test (ties included) against an enumeration of every split, van Elteren's statistic against an
enumeration of its permutation distribution, Holm, Fisher, Vargha–Delaney, the chi-squared survival function
against tables, and Friedman's statistic against its closed form. `check_data.py` regenerates every instance
and confirms that the gzipped files in `data/` are byte for byte what the generator writes.

The kernel was also built with AddressSanitizer and UndefinedBehaviorSanitizer
(`cmake -DGCALNS_SANITIZE=ON`), with which the self-test and a sample of runs of every configuration were
repeated without a report, and it reproduces, bit for bit, the schedules of the thesis implementation it is
taken from (same schedule, candidate count and work for the same seed and candidate budget).

## Building

Requires a C++20 compiler and CMake 3.16 or newer, and Python 3.8 or newer (standard library only) for the
scripts. No external libraries, no package manager, no network access.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

## Input data

| set | instances | used by |
|---|---|---|
| development (generator seed 3) | fpmi-3, flf-3, ekf-3, bf-3 (one faculty each), multi4-3 (four faculties) | E0 only |
| test (seeds 11, 12) | fpmi-11, flf-11, khf-11, fkm-11, ekf-11, bf-11, fekt-11, yuf-11; multi4-11, multi6-11, multi4-12, multi6-12; univ-11, univ-12 | E1–E3, E5 |
| I_m | holes-m4 … holes-m64 (m = 4, 8, 16, 32, 48, 64), with the one-gap start (`.h0`) and the optimum (`.opt`) | E4 |
| ITC-2007 | comp01 … comp21 (third-party, not shipped: `data/itc2007/README.md`) | E6 |

The instances are produced by a generator calibrated on the Ivan Franko National University of Lviv
(`src/gen/lnu_gen.*`, `data/calibration/`): the real campus (buildings, travel times, bell schedules), faculties
of four archetypes, programmes, groups, subgroups and lecture streams, lecturers with methodical days and
part-time availability, alternate-week classes, fixed classes, shared rooms and online classes. Each
instance is built *around a hidden feasible schedule*, so a schedule without hard violations provably exists.
The development instances are the ones GC-ALNS was developed on; the test instances were generated for this
article and seen by no design decision. The test faculties include two (fekt, yuf) that no development set
contained.

`data/` ships every file gzipped; `build/gcalns instances --data data` writes the plain-text copies the
experiments read, and `scripts/check_data.py` confirms they are identical to the shipped ones and to
`data/MANIFEST.tsv` (size and SHA-256 of every file).

## Reproducing the paper

* **Recreate the tables and figures from the supplied records.** `results/runs/` holds every per-run record
  the article uses; `python3 scripts/analyse.py` regenerates every table (including `tables/facts.tex`, the
  numbers quoted in the text), the figure data, one flat CSV per experiment (`results/E*.csv`) and
  `results/summary.json` (every hypothesis with its outcome) in seconds. No build is needed.
* **Rerun the study.** `scripts/run_all.sh` rebuilds (incrementally), writes the instances, runs the checks,
  every experiment (E0–E6, E2x and E6x) two runs at a time into `results-rerun/` (never over `results/`), and then
  the stages the analysis reads besides the records: `describe_instances.py` (instance and configuration
  summaries) and `diagnose_schedules.py` (gap adjacency and closure coverage of the E1 schedules, plain or
  gzipped). It is resumable: run it again after an interruption and only the missing runs are executed. The
  ITC-2007 experiments need the 21 third-party files (`data/itc2007/README.md`): without them the script stops
  (`check_data.py --require-itc`, and `gcalns plan E6-itc` refuses), unless `--skip-itc` leaves E6 and E6x out.
  Then `python3 scripts/compare_results.py results results-rerun` compares the rerun with the published records
  and fails if a record is present on one side only. The full design takes about 37 hours on two cores.
* **A partial run.** `run_all.sh --quick` runs a reduced design (2 seeds, budgets / 10, I_m up to m = 16) into
  `results-quick/` as a smoke test: about an hour on two cores. Its Experiment 4 runs are the published ones
  (same seeds, same candidate budget) and `compare_results.py results results-quick --partial` must find them
  identical; its other runs have a tenth of the budget, so most of their cells are flagged, as expected. The same
  `--partial` applies to `--only` and `--skip-itc` runs.

**Completeness.** `analyse.py` compares the records of every experiment with its planned jobs
(`RESULTS/jobs/EXP.tsv`, the output of `gcalns plan EXP`): a missing planned record, an unplanned record or a
missing plan stops it before it writes anything. `--allow-incomplete` analyses a partial or quick run, but then
`summary.json` reports every hypothesis as "not evaluated: incomplete design". A record at a planned path must
also be the run its job describes (the identity check of `run_jobs.py`: instance, method, seed, budgets,
parameters, gap scale, initial schedule, saved schedule), and the inputs the analysis reads besides the records
must be complete: the E0 selection, `instances.csv`, `configs.tsv` with a row for every arm, and the E1
diagnostics with exactly one row per E1 schedule and person kind (keyed by instance, configuration, seed and
kind, so a duplicated or mislabelled row is caught) and exactly one coverage row per GC-ALNS schedule and closure
selector. A quick run is
never the article's design (`RESULTS/jobs/DESIGN`). The hypothesis checks themselves also require every cell (H8,
for instance, fails on an empty cell or a missing slope). `run_all.sh` runs the E0 selection only when E0 is run
or when E1 or E5, which use ALNS\*, are requested; with `--only E4-holes`, for instance, it is not needed.

**Reuse of records.** `scripts/run_jobs.py` reuses an existing record only if it is the run its job describes
(instance, method, seed, both budgets, parameters, gap scale, initial schedule, and its schedule file when one is
requested); any other record at the expected path stops the runner instead of being reused or overwritten. It
also keeps `JOBS.tsv.digests.json`, the SHA-256 of the executable and of every input file of the jobs, and stops
if existing records were written by another executable or from other inputs (`--accept-changed-inputs`
overrides this deliberately). `ttstats.key` refuses a record whose filter check failed.
`scripts/ctt_equivalence.py data/itc2007 --check` verifies that comp03 and comp15 are one problem
(`data/itc2007/equivalence.csv`); E6 statistics use the 20 distinct problems. `results/RECORDS.sha256` lists the
SHA-256 of every record and schedule the article uses.

Where the analysis writes: if the directory above the repository holds the article's `main.tex`, into that
directory's `tables/` and `figures/`; otherwise into `tables/` and `figures/` inside the repository. No value in
any table or figure of the article is typed by hand.

## Layout

```
src/core/        the solver kernel, shared with the other applications in this series
  model.*        instances: classes, entities, domains, the tick axis
  state.*        the schedule, its (entity, day) bucket decomposition, incremental evaluation
  search.*       construction, acceptance, the operators (ruin with its victim selectors, repack, k-opt,
                 block shift), adaptive operator selection; per-selector instrumentation
  validate.*     an INDEPENDENT scorer, sharing no code with state.cpp
  generate.*     the planted-instance family used by the kernel self-test
  io.*           the plain-text instance and schedule formats
src/gen/         the LNU-calibrated instance generator
src/itc/         the ITC-2007 reader, mapping and official scorer
src/methods.*    SA and ALNS behind one call; the parameters the article uses
src/design.*     the experimental design: instances, named configurations, the jobs of every experiment
src/main.cpp     the command-line application (instances, selftest, plan, run, configs, info, windows,
                 closure-coverage, validate)
scripts/         run_all.sh, run_jobs.py (resumable runner with record identity checks), select_tuned.py
                 (E0 rule), analyse.py, ttstats.py (statistics, standard library only), check_stats.py,
                 check_data.py, compare_results.py, describe_instances.py, diagnose_schedules.py,
                 ctt_equivalence.py
data/            every generated input file, gzipped, MANIFEST.tsv, calibration tables, ITC-2007 checksums
results/         runs/ (one JSON record per run; Experiment 1 also keeps every final schedule, sNN.sol.gz),
                 E*.csv (the records as flat tables), summary.json, E0-tune/selected.tsv, instances.csv, configs.tsv,
                 E1-schedule-diagnostics.csv, E1-closure-coverage.csv, RECORDS.sha256, PROVENANCE.md, logs/,
                 superseded/ (records replaced by a rerun, kept for comparison)
PLAN.md          the dated analysis plan with its amendments
LICENSE          MIT
```

The article's algorithms (the search loop, recreate with the greedy scan, the block shift and the closure
selectors) are given as pseudocode in Section 5 of the article; their code is in `src/core/search.cpp`
(`Worker::run`, `Worker::recreate`, `Worker::scanBestOne`, `Worker::opShift`, and `Worker::opRuin` with its victim
selectors, the closures among them) and `src/core/state.cpp` (the bucket statistics and incremental evaluation).

## Two things that make the numbers trustworthy

**An independent validator.** `src/core/validate.cpp` re-reads a schedule from scratch and counts every
penalty term and every hard filter by the most direct method the definitions allow — sorting and scanning,
never a bitmask. It shares no code with the incremental evaluator in `state.cpp`. Every schedule-quality number
in the article comes from the validator, never from the search's own counters; the ITC-2007 costs come from the
separate official-rules scorer in `src/itc/ctt.cpp`.

**Instances with a known answer.** The generator builds a valid schedule first and reads the instance off it,
so a schedule with no hard violation provably exists for every instance; anything the search cannot reach is a
property of the search, not of the data.

## Budgets and reproducibility

Every run except those of Experiment 4 stops on a wall-clock budget (60 s for a faculty, 120 s for a group of
faculties and for ITC-2007, 300 s for the university, 75–1200 s in Experiment 5), and the annealing temperature
follows the elapsed fraction of the budget, so a rerun reproduces a run's distribution, not its exact value.
Each record holds the number of candidates evaluated, the evaluator work and the host's CPU model, so that a
reader can relate budgets across machines; the published runs were executed two at a time on a 2-vCPU Linux
virtual machine (`results/PROVENANCE.md`), with the runs of the compared methods interleaved. Experiment 4
stops on a candidate budget or on reaching the optimum in a deterministic mode: when a run has a candidate
budget, the temperature follows the candidate fraction alone and the clock is only a safety limit, so the host's
speed cannot change the run; `compare_results.py` checks it run for run. The current executable writes into
every record why the run ended (`stop_reason`: `optimum`, `candidates`, `clock` or `work`; reaching the optimum
takes precedence, so a run that reaches it with its last candidate reports `optimum`). Of the published records,
the 400 written by builds F and G (the rerun of E4 and E2x) carry this field; the 2,955 older ones (E0–E3, E5, E6,
E6x) predate it: they ran on a wall-clock budget and stopped on it, unless their record shows f = 0 with no hard
violation and no unplaced class (the early stops of Experiment 3 at s = 0), with `elapsed_ms` below the budget. Seeds are the run indices 1–10 (201–203 in
Experiment 0); a seed reproduces a run's random choices exactly for a given number of candidates.

## Licence

MIT (see [LICENSE](LICENSE)). The ITC-2007 instances are third-party data and are not covered by it.
