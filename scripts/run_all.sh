#!/usr/bin/env bash
# Run every experiment of the article, in the order their conclusions depend on one another, and then the
# stages that the analysis reads: instance and configuration summaries, diagnostics of the saved schedules.
#
#   scripts/run_all.sh [--quick] [--parallel N] [--only E1-compare,E4-holes] [--skip-itc]
#
# A full run writes to results-rerun/, never to results/, which holds the published records; --quick runs
# a reduced design (2 seeds, budgets / 10, the small I_m) into results-quick/ as a smoke test.  Both are
# resumable: run the same command again after an interruption and only the missing runs are executed
# (scripts/run_jobs.py refuses to reuse records written by a different executable or from different inputs).
# The ITC-2007 experiments need the 21 third-party .ctt files (data/itc2007/README.md); without them the
# script stops, unless --skip-itc leaves E6 and E6x out explicitly.  Only a full run without --only and
# --skip-itc is a complete design; the analysis of anything else reports no hypothesis outcome.
# The full design takes about 37 hours on two cores (README, "Budgets and reproducibility").
set -euo pipefail
cd "$(dirname "$0")/.."

QUICK=0
PAR=2
ONLY=""
SKIPITC=0
while [ $# -gt 0 ]; do
  case "$1" in
    --quick) QUICK=1 ;;
    --parallel) PAR="$2"; shift ;;
    --only) ONLY="$2"; shift ;;
    --skip-itc) SKIPITC=1 ;;
    *) echo "unknown option $1" >&2; exit 1 ;;
  esac
  shift
done

# Always (re)build: an incremental build is quick, and an executable older than the source must not run.
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release > /dev/null
cmake --build build -j "$PAR"
B=build/gcalns

want() {
  if [ $SKIPITC -eq 1 ] && [[ "$1" == E6* ]]; then return 1; fi
  [ -z "$ONLY" ] || [[ ",$ONLY," == *",$1,"* ]]
}

# The instances the experiments read, written from the generator; then the checks.  A failure here makes
# every number below meaningless, so the script stops on it.
$B instances --data data > /dev/null
if want E6-itc || want E6x-itc-pricing; then
  python3 scripts/check_data.py --bin $B --require-itc
else
  python3 scripts/check_data.py --bin $B
fi
$B selftest --data data
python3 scripts/check_stats.py

RES=results-rerun
Q=""
if [ $QUICK -eq 1 ]; then RES=results-quick; Q="--quick"; fi
mkdir -p "$RES/logs" "$RES/jobs"
# analyse.py evaluates hypotheses only on the full design
if [ $QUICK -eq 1 ]; then echo quick > "$RES/jobs/DESIGN"; else echo full > "$RES/jobs/DESIGN"; fi
run() {
  want "$1" || return 0
  $B plan "$1" $Q --data data --results "$RES" > "$RES/jobs/$1.tsv"
  python3 scripts/run_jobs.py "$RES/jobs/$1.tsv" --parallel "$PAR" --bin $B --log "$RES/logs/$1.log"
}

run E0-tune
# ALNS* is the result of E0: the rule is in select_tuned.py and was fixed before E0 ran. Only E1 and E5 run
# ALNS*; they need the selection, and so the records of E0, first.
if want E0-tune; then
  python3 scripts/select_tuned.py --results "$RES" --bin $B $Q
elif { want E1-compare || want E5-budget; } && [ ! -f "$RES/E0-tune/selected.tsv" ]; then
  if [ -d "$RES/runs/E0-tune" ]; then
    python3 scripts/select_tuned.py --results "$RES" --bin $B $Q
  else
    echo "E1-compare and E5-budget run ALNS*, the result of E0: run E0-tune first (--only E0-tune,...)" >&2
    exit 1
  fi
fi
for e in E1-compare E2-ablation E2x-twoday-only E3-weights E4-holes E5-budget E6-itc E6x-itc-pricing; do run $e; done

# What the analysis reads besides the records: instance and configuration summaries, and the diagnostics of
# the final schedules of Experiment 1 (gap adjacency and closure coverage).
python3 scripts/describe_instances.py --bin $B --data data --results "$RES"
if [ -d "$RES/runs/E1-compare" ]; then
  python3 scripts/diagnose_schedules.py --bin $B --results "$RES"
fi

PARTIAL=""
FLAG=""
if [ $QUICK -eq 1 ] || [ -n "$ONLY" ] || [ $SKIPITC -eq 1 ]; then PARTIAL=" --partial"; FLAG=" --allow-incomplete"; fi
echo
echo "records written to $RES/runs/; compare them with the published ones:"
echo "  python3 scripts/compare_results.py results $RES$PARTIAL"
echo "and build the tables from them with: python3 scripts/analyse.py --results $RES --out <dir>$FLAG"
