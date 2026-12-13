# How the published records were produced

* **Machine.** A 2-vCPU Linux virtual machine (x86-64; the CPU model is recorded in every run record under
  `host`), two runs at a time (`scripts/run_jobs.py --parallel 2`), each single-threaded. The runs of the
  compared methods are interleaved in the job lists (`build/gcalns plan EXP`), so that load affects all methods
  alike. The machine was reset from time to time; `run_jobs.py` resumes by skipping every run whose record
  exists, and a run interrupted by a reset left no record and was run again from the start.
* **Interruptions.** The machine was down from 28 Nov 22:13 to 29 Nov 06:08 UTC; the queue resumed. During
  the first 30 minutes of E0, compilation and the sanitizer checks ran beside the experiment at the lowest
  priority (`nice 19`); E0's arms ran concurrently in pairs, so both arms of a configuration shared any slowdown.
* **Order.** E0 (28 Nov 2026, from 16:10 UTC), then `scripts/select_tuned.py` (writes
  `E0-tune/selected.tsv`), then E1, E2, E4, E5, E3, E6, and the exploratory E6x. The hypotheses (article,
  Section 6) were fixed in a dated analysis plan (`PLAN.md`) while E0 was running and before any run on the test
  instances, and amended twice: before any run of E1–E6 (a third arm in E3) and during E4 (I_48 for the
  unrepresentable I_128); the reasons are in the plan and the article.
* **Revision after review (2 Dec 2026).** With build F (below): E4 was rerun completely in the deterministic
  candidate-budget mode, and the exploratory arm `E2x-twoday-only` (ALNS(θ_GC) with the two-day closure alone, on
  E2's instances and seeds) was run. The rerun E4 records are identical to the earlier ones in score, candidates,
  draws, work and operator counts; the earlier records are kept in `superseded/E4-holes-build-D/` with their log.
  The other experiments were not rerun: build F leaves their run path unchanged (a time-budgeted run uses the
  same cooling as before). The diagnostics of the E1 schedules (`E1-schedule-diagnostics.csv`,
  `E1-closure-coverage.csv`) were computed with build F from the saved schedules by `scripts/diagnose_schedules.py`.
* **Binary.** Built from this repository with `cmake -DCMAKE_BUILD_TYPE=Release` (GCC 13, `-O3`). Six builds,
  A to F, wrote the published records; builds A to E share one run path, and build F changes the cooling of
  candidate-budget runs only (below). Build G, the source in this repository, changes no run path:
  * build A (md5 `7f04c159a08209562675b72a394a3761`): the first 28 runs of E0;
  * build B (md5 `048401e5668ce86d8d2998501a7aa571`): adds the input check of `validate`, `windows` and
    `run --init` (a schedule must fit its instance); used for 10 runs of E0;
  * build C (md5 `dd5f76fed1162808eca1d17c1d0cdc0f`): adds the third arm of E3 to `plan`; the rest of E0,
    E1, E2 and the first 250 runs of E4;
  * build D (md5 `b59733ce0db71065b5259fbd75202ce5`): `Instance::finalise` refuses an instance with more than
    128 distinct ticks (the width of the occupancy bitmask), and E4 uses I_48 instead of I_128, which exceeds
    it (its two runs were discarded); the rest of E4, E5, E3 and E6;
  * build E (md5 `5fe79a90d47ee0cef5ecac78a36ca38c`): adds the exploratory plan `E6x-itc-pricing` (GC-ALNS
    without gap pricing on ITC-2007), added after an interim look at E6 and run after it.
  * build F (md5 `a274753ca79096bc49bff6077249310c`), the review revision: a deterministic mode for runs with
    a candidate budget (the temperature follows the candidate fraction alone and the clock is only a safety
    limit), `stop_reason` in every record, gap adjacency in `windows`, the `closure-coverage` command, the
    half-integer objective fixtures of the self-test, and the configuration and plan of `E2x-twoday-only`;
    used for the rerun of E4 and for E2x.
  * build G (md5 of the Linux build: `c4cf3f052e9dbbf8b6c6d61194809a6b`), the second review revision: a run
    that reaches the optimum on the last candidate of its budget now reports `stop_reason` "optimum" (before,
    "candidates"; the self-test checks it), `closure-coverage` also counts the draws whose focal person has a
    gap and the two-day fallbacks to the source day, and `plan E6-itc` / `plan E6x-itc-pricing` fail when an
    ITC-2007 file is missing instead of planning fewer runs. It wrote no published record: E4 rerun with it
    (4 Dec 2026, outside `results/`) reproduced all 300 records exactly, `stop_reason` included, and it
    regenerated `E1-schedule-diagnostics.csv` (byte-identical) and `E1-closure-coverage.csv` (new columns).
  Builds B to E reproduce build A's records exactly on every valid instance (same schedule, candidates,
  work and operator counts for the same seed and candidate budget). Build F does too for time-budgeted runs and
  whenever the candidate fraction already governed the cooling, which held for every E4 run (its rerun is
  identical); a candidate-budget run on a slow host may differ from the earlier builds, which let the clock
  speed up the cooling. Build G reproduces build F. Binaries are not archived: the md5 sums identify the
  builds used here, and a rebuild with another compiler gives a different digest but, for a candidate-budget
  run, the same records (the second review replayed E4 with AppleClang).
* **Inventories (4 Dec 2026, third review).** `instances.csv` and `configs.tsv` were regenerated with build G by
  `scripts/describe_instances.py`: the earlier copies predated the E0 selection (no ALNS\* row), the replacement
  of I_128 by I_48 and the two-day-only configuration. No record or other analysis input changed, and the
  article's tables, facts and figure data are unchanged by the regeneration.
* **Journal version (13 Dec 2026).** No record and no analysis input changed. `analyse.py` gained the exact-key
  check of the E1 diagnostics and coverage rows and the throughput facts of Experiment 1 (`cmpRate*` in
  `tables/facts.tex`, `E1_throughput` in `summary.json`), both descriptive; every other table, fact and figure
  datum is unchanged.
* **Data.** `build/gcalns instances --data data`; `scripts/check_data.py` confirmed every file against
  `data/MANIFEST.tsv` before the runs.
* **Checks.** `build/gcalns selftest` and `scripts/check_stats.py` passed before the runs (logs in `logs/`) and
  after every rebuild;
  the self-test and a sample run of every configuration were repeated under AddressSanitizer and
  UndefinedBehaviorSanitizer without a report.
* **Logs.** `logs/EXP.log` (and `superseded/E4-holes-build-D.log` for the replaced E4 records) holds one line per
  run as `run_jobs.py` reported it (time, status, wall time and the
  run's own one-line summary).
* **Release.** The records are pinned by `RECORDS.sha256` (SHA-256 of every active and superseded record and of
  every saved E1 schedule). The repository release that accompanies the submitted article is to carry this file,
  `PLAN.md`, the analysis outputs and the source of build G unchanged.
