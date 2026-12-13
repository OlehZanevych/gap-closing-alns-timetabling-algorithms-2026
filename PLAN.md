# Article 6: Gap-Closing ALNS (GC-ALNS) — outline, experimental plan, pre-registered hypotheses

Fixed on 28 Nov 2026, before any run of Experiments 1–6 and while Experiment 0 (configuration search on the
development instances) was running. No test instance (generator seeds 11 and 12) had been seen by any run
when this file was written.

## Working title

*Closing the gaps: a gap-closing adaptive large neighbourhood search for university course timetabling*

## The claim and why it is not obvious

In the bucket model (nine counters Π1..Π9, f = Σ βᵢ Πᵢ²), a well-configured ALNS leaves over 99 % of the
residual objective in idle periods (gaps, "windows") of lecturers (Π7) and student groups (Π8). A gap that no
single move can close without a clash behaves as a hole migrating along a chain of classes; single-move search
needs a number of draws cubic in the chain length to remove it (Proposition 1). GC-ALNS keeps the ALNS frame and
adds four components aimed at that mechanism:

1. **gap pricing** — the insertion scan weighs a change of a person's idle periods by its marginal objective
   price w = β(2Π + ½) instead of a constant (Proposition 5: exact for a half-gap, error independent of the state);
2. **block shift with repair** — a run of classes next to a gap moves one domain step into it; the classes it
   then collides with are lifted and re-inserted (Proposition 2: ≤ 2 expected applications on I_m);
3. **one-day closure ruin** — a bucket with a gap and every movable class its participants have that day
   (Proposition 3: after the ruin only rooms, travel and fixed classes constrain the re-insertion of the day);
4. **two-day closure ruin** — the same for two days of the same person, so that a class anchored on the far side of
   a fixed class can change day (Proposition 4).

Everything else (ruin sizes growing as √n, connected-first order with rescue, rescue ruin, annealing schedule) is
*shared* ALNS machinery and is tuned for ALNS with the same effort (Experiment 0).

## Outline (15–18 pages, generic single-column, 11 pt)

1. Introduction — university course timetabling, why compactness (gaps) dominates practice; ALNS as the strongest
   general method; contribution list.
2. Related work — UCTP formulations and benchmarks (ITC-2007/2019, curriculum compactness, student gaps), ALNS and
   LNS (operator design, adaptive selection, recent surveys), timetabling metaheuristics 2021+, matheuristics,
   gaps/compactness-specific approaches, landscape analysis of plateaus.
3. Problem and model — bucket model, nine terms, lexicographic key, the realistic generator (LNU calibration).
4. Why gaps persist — Definition I_m, Proposition 1 (window migration), anchored gaps (empirical lemma).
5. GC-ALNS — the frame (operators, credit, acceptance), the four components with pseudocode, Propositions 2–5,
   complexity per application, the configuration table.
6. Experimental design — instances (dev seed 3 / test seeds 11–12), methods (SA, ALNS, ALNS*, GC-ALNS), budgets,
   seeds, statistics, the pre-registered hypotheses below, reproducibility.
7. Results — E1 main comparison; E2 ablation (ladder and leave-one-out); E3 dose–response on the gap weights;
   E4 window migration on I_m (theory vs measurement); E5 budget response at university scale; E6 ITC-2007
   transfer; diagnostics (residual gaps, anchoring, operator/selector credit, speed parity).
8. Discussion — mechanism, when to use it, limits (specialised to gap-dominated objectives), threats to validity.
9. Conclusion.

## Instances (generated before any run; data/MANIFEST.tsv holds their SHA-256)

* development (seed 3; used only by Experiment 0): fpmi-3, flf-3, ekf-3, bf-3 (60 s), multi4-3 (120 s) — the
  instances on which GC-ALNS was developed;
* test (seeds 11, 12; no design decision uses them): eight faculties of all four archetypes, two of which
  (fekt-11, yuf-11) belong to faculties no development set contained (60 s); multi4-11, multi6-11, multi4-12,
  multi6-12 (120 s); univ-11, univ-12, the whole university (300 s);
* I_m, m = 4, 8, 16, 32, 64, 128 (Experiment 4); ITC-2007 comp01–comp21 (Experiment 6, 120 s).

## Methods

* **SA** — simulated annealing on the standard neighbourhood (move, swap, Kempe), budget schedule;
* **ALNS** — the original configuration (decay 0.9, k ∈ [6, 20], T₀ = 10⁻³, ρ = 10⁻³);
* **ALNS\*** — ALNS with the shared parameters re-tuned by Experiment 0 (equal effort);
* **GC-ALNS** — θ_GC + the four components;
* **base** = ALNS(θ_GC): GC-ALNS without any of the four components (Experiments 2–4, 6).

## Experiments

| | design | runs |
|---|---|---|
| E0 | 20 shared configurations (c00 = θ_GC, c01 = original ALNS, 18 random, fixed seed) × {plain, +4 components} × 3 seeds × 5 dev instances; ALNS\* = plain configuration with the lowest mean rank (rule in select_tuned.py) | 600 |
| E1 | SA, ALNS, ALNS\*, GC-ALNS × 14 test instances × seeds 1–10 | 560 |
| E2 | base, +shift, +shift+closure, +shift+closure+pricing (= GC−two-day), and GC−pricing, GC−shift, GC−closure × 10 test instances (8 faculties, multi4-11, multi6-11) × 10 seeds (GC-ALNS from E1) | 700 |
| E3 | β₇, β₈ scaled by s ∈ {0, ¼, 4} (s = 1 from E1/E2): base, GC-ALNS and GC−pricing × 8 faculties × 10 seeds | 720 |
| E4 | SA, ALNS, base, GC-ALNS, GC−shift on I_m from the one-gap start σ₀, cap 40 m³ candidates or 120 s, 10 seeds | 300 |
| E5 | univ-11 at 75, 150, 600, 1200 s (300 s from E1): ALNS, ALNS\*, GC-ALNS × 5 seeds | 60 |
| E6 | ITC-2007: base vs GC-ALNS, 21 instances × 5 seeds, 120 s | 210 |

Runs of different methods are interleaved and two run at a time on a 2-vCPU machine.

## Pre-registered hypotheses (α = 0.05, two-sided)

Statistic: van Elteren's stratified rank-sum test of the lexicographic key (strata = instances), per-instance
Mann–Whitney with Holm's correction, Vargha–Delaney Â₁₂, geometric-mean ratio of f over runs with complete
feasible schedules.

* **H1 (primary, E1).** Over the 14 test instances, GC-ALNS against ALNS\*: z < 0 and p < 0.05.
* **H2 (E1).** GC-ALNS against the original ALNS: z < 0 and p < 0.05.
* **H3 (E1).** GC-ALNS has the lower median key than ALNS\* on at least 11 of the 14 instances.
* **H4 (E1).** Every GC-ALNS run places every class and has no hard violation.
* **H5 (E1, scale).** The geometric-mean ratio GC-ALNS / ALNS\* is lower on the six multi-faculty and university
  instances than on the eight faculties (descriptive, with bootstrap intervals).
* **H6 (E2).** Leave-one-out: for each of the four components, removing it from GC-ALNS gives z > 0 (worse) over
  the 10 instances; reported for each component with Holm's correction over the four tests. No ordering of the
  components is hypothesised.
* **H7 (E3, mechanism).** The structural components (shift, one-day and two-day closure; GC−pricing against base)
  help more the more the gaps weigh: the geometric-mean ratio GC−pricing / base falls as s rises — tested as a
  monotone trend (Spearman between s and the 4 × 8 instance-level ratios, permutation p); at s = 0 GC−pricing is
  not significantly better than base. GC-ALNS / base is reported alongside; it is not part of H7 because gap
  pricing scales with β₇, β₈ by construction (at s = 0 it ignores gaps that base's uniform weights still price).
* **H8 (E4, theory).** SA's mean draws on I_m are within a factor 2 of m²(m+1)/q with q its share of single moves
  wherever it solves within the cap; GC-ALNS closes the gap on every m in every seed with a number of draws that
  does not grow with m (slope of log draws on log m below 0.5); GC−shift loses that property.
* **H9 (E6, scope).** On ITC-2007, whose cost has no idle-time term, the stratified test GC-ALNS vs base is not
  significant in favour of GC-ALNS (we expect no gain or a loss).

Every result is reported whatever its direction. A failed hypothesis is reported as failed.

## Amendment (28 Nov 2026, 16:40 UTC, before any run of E1–E6)

E3 gained a third arm, GC−pricing (the structural components alone), and H7 was restated on it. Reason, found
while describing the scan: under s = 0 gap pricing gives gaps zero weight in the insertion scan, while base keeps
its uniform unit weights, so GC-ALNS / base mixes the mechanism with a re-weighting of the scan; the structural
components select days with gaps whatever their weight, so GC−pricing / base is the clean dose–response test.
The run path of the binary is unchanged (verified bit-identical on a candidate-budget run).

## Amendment 2 (29 Nov 2026, 21:52 UTC, during E4)

I_128 cannot be represented by the kernel: its 130 bells and their ends make 131 distinct ticks, and a bucket's
occupancy is a 128-bit word, so instants aliased and the runs reported phantom clashes. The kernel now refuses
such an instance (Instance::finalise), and E4 uses m ∈ {4, 8, 16, 32, 48, 64}; the 2 runs made on I_128 were
discarded. No other instance comes near the limit. H8 is unchanged.

## Addition 3 (30 Nov 2026, 08:05 UTC, during E6) — exploratory, not pre-registered

An interim look at E6 (about half of the runs) showed GC-ALNS *better* than ALNS(θ_GC) on ITC-2007, against the
expectation of H9. To separate the two possible causes — gap pricing, which zeroes the (here meaningless) gap
preference of the insertion scan when β₇ = β₈ = 0, and the structural components, which repack whole days — one
exploratory arm, GC−pricing on the same 21 × 5 ITC-2007 runs (E6x), is added after E6. It is reported as
exploratory; H9 is evaluated on E6 exactly as written.

## Addition 4 (2 Dec 2026, after an external review) — exploratory, not pre-registered

* **E2x-twoday-only.** ALNS(θ_GC) with the two-day closure alone (`twoDay=0.5`, no other component) on E2's ten
  instances and seeds 1–10, 100 runs. The review noted that the ladder and the leave-one-out removals establish
  the contribution of the two-day closure only conditionally on the rest of the portfolio. Reported as
  exploratory, against both ALNS(θ_GC) and GC-ALNS, with unadjusted p; it is not part of H6.
* **E4 rerun.** Build F adds a deterministic mode for runs with a candidate budget (the temperature follows the
  candidate fraction alone; the clock is only a safety limit) and records why a run ended. E4 was rerun in that
  mode; every run reproduced the earlier score, candidates and draws. H8 is unchanged.

## Notes on terms and operational choices (2 Dec 2026, after an external review)

The text above is unchanged; these notes record how it was implemented and how the article now words it.

1. *Pre-registered.* This is a dated analysis plan kept with the code, not an entry in a public registry; the
   article says "prespecified in a dated analysis plan".
2. *Objective.* The plan's f = Σ βᵢΠᵢ² is the unrounded *search cost* f̃, which drives acceptance and the
   insertion scan. Schedules are selected, validated and reported by f, in which the three soft totals are
   rounded half away from zero before squaring, as in the kernel this work builds on. The article defines both;
   re-scoring the E1 schedules by f̃ leaves every E1 result unchanged.
3. *Ratio.* "The geometric-mean ratio of f over runs with complete feasible schedules" is computed on f + 1 (f can
   be 0), per instance only when every run of both methods is complete and free of hard violations; an instance
   that fails this is left out of the pooled ratio, and the rank-based tests rank its infeasible runs last.
4. *Â₁₂* counts ties as one half.
5. *H7's permutation p.* The scale labels are permuted within each faculty (each faculty contributes one ratio per
   scale), not across the 32 ratios as in the first analysis, which ignored the blocking.
6. *E6.* comp03 and comp15 are one problem under renamed identifiers (`data/itc2007/equivalence.csv`); every
   pooled statistic, Holm family and count uses the 20 distinct problems, with comp03 as the representative.
7. *H8.* "Does not grow with m" is operationalised, as written, by a log–log slope below 0.5; the article also
   reports a bootstrap interval over seeds.
8. *Holm.* Holm's correction applies to the per-instance contrasts of E1 and E6 and to the four removals of E2;
   the ladder steps of E2, the per-scale tests of E3 and the exploratory arms are reported unadjusted.

## Addition 5 (4 Dec 2026, after a second external review) — no new experiment

* **Build G.** Reaching the optimum takes precedence over the other stop reasons in the record (a run that reached
  it with its last allowed candidate was labelled "candidates"); `closure-coverage` counts draws whose focal
  person has a gap; the ITC-2007 plans refuse missing input files. No run path changed: E4 rerun with build G
  reproduced all 300 records exactly.
* **Workflow.** `run_all.sh` now runs E2x and the descriptive and diagnostic stages; `analyse.py` refuses an
  incomplete design (planned jobs against records) unless told to analyse a partial run, in which case no
  hypothesis is evaluated; `run_jobs.py` records the digests of the executable and inputs; `compare_results.py`
  fails on a record present on one side only.
* **Descriptive additions, from existing records.** For E2x, an instance-block bootstrap (10,000 replicates, seed 3)
  of the two-day-only / GC-ALNS ratio and of the recovered share; for E3, how many runs reached f = 0 at each scale
  and their elapsed times (at s = 0 the arms stop at different times, so the idle-bell ratio there compares the
  configured algorithms, not equal search times); for the closures, coverage among draws whose focal person has a
  gap. None of these enters a hypothesis.
* **Not done, and why.** The two-day-only arm was not extended to the university-scale instances, an equal-time
  zero-scale experiment was not run, and no closure variant forced to target a gapped person was added: each would
  be a new experiment; the article limits its claims to what the existing records support.

## Addition 6 (13 Dec 2026, conversion for *Algorithms*, MDPI) — no new experiment

* **Article.** The article was converted to the MDPI template and expanded with the pseudocode of the search loop,
  of recreate with the greedy scan, of the block shift and of the closure selectors, an architecture diagram, a
  notation table, a parameter table and a section on the implementation (bucket decomposition, bitmask
  occupancy, journal, validator, self-test). The hypotheses, their evaluation and every reported number are
  unchanged.
* **Analysis.** Two additions after a fourth review, neither entering a hypothesis: `analyse.py` now keys the E1
  diagnostics by (instance, configuration, seed, person kind) and the coverage rows by (…, selector), each
  required exactly once, so that a duplicated or mislabelled row stops the analysis; and it reports the candidate
  throughput of GC-ALNS against ALNS\* in Experiment 1 (the per-instance geometric mean of the ratio of evaluated
  candidates per elapsed millisecond), descriptive, from the existing records. The tables for the article's
  layout have a full-width option; their content is unchanged.
* **Repository.** Renamed `gap-closing-alns-timetabling-algorithms-2026` after the target journal.
