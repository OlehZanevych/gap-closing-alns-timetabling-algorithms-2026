// The two search methods of the article behind one call: simulated annealing on the standard
// neighbourhood, and adaptive large neighbourhood search (ALNS), whose configurations -- the original
// ALNS, the re-tuned ALNS*, GC-ALNS and every ablation variant -- differ only in parameters.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "core/model.hpp"
#include "core/search.hpp"
#include "core/state.hpp"
#include "params.hpp"

namespace tx {

struct Budget {
  int64_t timeMs = 60000;     ///< wall-clock limit (always in force)
  int64_t candidates = 0;     ///< candidate evaluations; 0 = none
};

struct Outcome {
  std::vector<tt::Placement> best;
  int64_t elapsedMs = 0, work = 0, evaluations = 0;
  std::vector<tt::TrajectoryPoint> trajectory;
  std::map<std::string, double> stats;     ///< counters of the search
  std::vector<tt::OperatorStat> ops;
  std::vector<tt::OperatorStat> selectors;   ///< the ruin operator, by victim selector
  bool ok = true;
  std::string error;
};

/// What the objective is, beyond the instance: the weights of the nine terms and an optional family
/// of additional terms (the ITC-2007 soft constraints).
struct Context {
  const double* beta = tt::kDefaultBeta;
  std::function<std::unique_ptr<tt::ExtraTerms>()> extra;
  /// Start from this schedule instead of the construction, and record the trajectory every so many
  /// candidates (machine-independent).  Used by the window-migration experiment.
  const std::vector<tt::Placement>* warmStart = nullptr;
  int64_t sampleEveryCandidates = 0;
};

/// "sa" or "alns" (and "greedy", the construction alone).  `p` supplies the parameters; every one
/// consulted is recorded in p.used(), and a parameter given but never read is an error of the caller.
Outcome runMethod(const std::string& method, const tt::Instance& in, const Budget& b, uint64_t seed,
                  Params& p, int64_t sampleEveryMs, const Context& ctx = Context{});

}  // namespace tx
