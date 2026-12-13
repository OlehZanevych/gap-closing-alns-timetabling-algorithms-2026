#include "methods.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace tx {

using namespace tt;

namespace {

/// The kernel options the experiments of this article use.  Everything else stays at the kernel's
/// defaults, which the two method presets below override where they must.
void applyParams(SearchOptions& so, Params& p) {
  // acceptance: simulated annealing whose temperature follows the spent budget
  so.saT0Factor = p.num("saT0", so.saT0Factor);
  so.saFinalRatio = p.num("saFinal", so.saFinalRatio);
  // operator portfolio and adaptive selection
  so.useKopt = p.flag("kopt", so.useKopt);
  so.banditDecay = p.num("decay", so.banditDecay);
  // ruin and recreate
  so.lnsMin = static_cast<int>(p.integer("lnsMin", so.lnsMin));
  so.lnsMax = static_cast<int>(p.integer("lnsMax", so.lnsMax));
  so.recreateOrder = static_cast<int>(p.integer("order", so.recreateOrder));
  so.recreatePolish = p.flag("polish", so.recreatePolish);
  so.rescueFirst = p.flag("rescue", so.rescueFirst);
  so.rescueRuin = p.num("rescueRuin", so.rescueRuin);
  // the four gap-closing components of GC-ALNS
  so.alignedScore = p.flag("aligned", so.alignedScore);            // gap pricing
  so.useShift = p.flag("shift", so.useShift);                      // block shift ...
  so.shiftRepair = p.flag("shiftRepair", so.shiftRepair);          // ... with repair ...
  so.shiftPickWindowed = p.flag("shiftPick", so.shiftPickWindowed);  // ... of a windowed day
  so.ruinDayClosure = p.flag("closure", so.ruinDayClosure);        // one-day closure ruin
  so.twoDayShare = p.num("twoDay", so.twoDayShare);                // two-day closure ruin
}

Outcome fromSearch(const SearchResult& r) {
  Outcome o;
  o.best = r.best;
  o.elapsedMs = r.elapsedMs;
  o.work = r.workUnits;
  o.evaluations = r.candidates;
  o.trajectory = r.trajectory;
  o.ops = r.ops;
  o.selectors = r.selectors;
  o.stats["draws"] = double(r.draws);
  o.stats["constructed_objective"] = r.constructedObjective;
  o.stats["weight_updates"] = double(r.weightUpdates);
  o.stats["stop_reason"] = double(r.stopReason);
  return o;
}

}  // namespace

Outcome runMethod(const std::string& method, const Instance& in, const Budget& b, uint64_t seed,
                  Params& p, int64_t sampleEveryMs, const Context& ctx) {
  const auto t0 = std::chrono::steady_clock::now();
  if (method == "greedy") {
    Outcome o;
    o.best = constructSchedule(in, seed, "mrv", ctx.beta);
    o.elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    return o;
  }
  SearchOptions so;
  so.timeLimitMs = b.timeMs;
  so.candidateLimit = b.candidates;
  so.deterministicBudget = b.candidates > 0;
  so.seed = seed;
  so.threads = 1;
  so.sampleEveryMs = sampleEveryMs;
  so.warmStart = ctx.warmStart;
  so.sampleEveryCandidates = ctx.sampleEveryCandidates;
  // No escape mechanism, no cooperation: the methods differ only in their neighbourhoods and parameters.
  so.useChain = so.useDayFix = so.useWinFix = so.useRematch = false;
  so.useDeep = so.useKick = so.useFresh = false;
  so.cooperate = false;
  so.engine = "sa";
  so.progressSchedule = true;
  if (method == "sa") {
    // the standard neighbourhood: relocation, exchange and Kempe chains, uniform choice
    so.useMove = so.useSwap = so.useKempe = true;
    so.useLns = so.useRepack = so.useKopt = false;
    so.credit = Credit::None;
    so.useClusters = false;
  } else if (method == "alns") {
    // ruin-recreate, repack and k-opt, adaptive selection with per-application credit
    so.useMove = so.useSwap = so.useKempe = false;
    so.useLns = so.useRepack = so.useKopt = true;
    so.credit = Credit::Application;
    so.useClusters = true;
  } else {
    Outcome o;
    o.ok = false;
    o.error = "unknown method " + method;
    return o;
  }
  applyParams(so, p);
  if (method == "sa" && (so.useShift || so.alignedScore || so.ruinDayClosure || so.twoDayShare > 0)) {
    Outcome o;
    o.ok = false;
    o.error = "the gap-closing components are ALNS components";
    return o;
  }
  {
    // lnsSqrt = c > 0: the largest ruin grows with the instance, k_max = max(k_min + 1, round(c sqrt(movable)))
    const double c = p.num("lnsSqrt", 0.0);
    if (c > 0)
      so.lnsMax = std::max(so.lnsMin + 1, static_cast<int>(std::lround(c * std::sqrt(static_cast<double>(in.movable.size())))));
  }
  so.extraFactory = ctx.extra;
  return fromSearch(solve(in, so, ctx.beta));
}

}  // namespace tx
