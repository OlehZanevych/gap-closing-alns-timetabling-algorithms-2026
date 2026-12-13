// The search: construction, acceptance, the neighbourhood portfolio, adaptive operator selection,
// and the three-level escape.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "model.hpp"
#include "state.hpp"

namespace tt {

/// The operators, in the order their statistics are reported.
enum Operator {
  kMove = 0,
  kSwap,
  kChain,
  kKempe,
  kRuin,
  kRepack,
  kKopt,
  kDayFix,
  kWinFix,
  kRematch,
  kShift,
  kNumOperators
};

const char* operatorName(int op);

/// How an operator's credit is normalised before the bandit uses it.
///   none        -- uniform selection; the bandit is off
///   application -- reward per application, the ALNS convention
///   work        -- reward per bucket recomputed: deterministic and machine-independent
///   time        -- reward per microsecond, the choice-function convention
enum class Credit { None, Application, Work, Time };

struct SearchOptions {
  int64_t timeLimitMs = 30000;
  int64_t candidateLimit = 0;   ///< 0 = unlimited; a candidate budget instead of a clock budget
  /// With a candidate budget: the annealing schedule follows the candidate fraction alone (the clock is a
  /// safety limit only), so that the run is a function of the seed and the budget, not of the machine.
  bool deterministicBudget = false;
  /// 0 = unlimited.  A budget counted in bucket recomputations -- the unit of work the evaluation
  /// actually spends.  It is the only budget under which a local search and a population method can
  /// be compared without one of them being charged for something the other does not do.
  int64_t workLimit = 0;
  int threads = 1;
  uint64_t seed = 1;

  // ---- acceptance ----------------------------------------------------------------------------
  std::string engine = "lahc";  ///< lahc | sa | dlas | schc | hc
  int lahcLength = 100;
  bool lahcCanonical = false;   ///< write the current cost back unconditionally (Burke and Bykov)
  int schcCounter = 1000;
  double saT0Factor = 0.0015;
  double saCooling = 0.995;
  int64_t saReheatAfter = 400000;
  double hardWeight = 0;        ///< 0 = max(1e6, 0.02 * surrogate of the constructed schedule)

  // ---- the neighbourhood portfolio -----------------------------------------------------------
  bool useMove = true, useSwap = true, useChain = true, useKempe = true;
  bool useLns = true, useRepack = true, useKopt = true;
  bool useDayFix = false, useWinFix = false;
  bool useClusters = true;
  int chainDepth = 3;
  int lnsMin = 6, lnsMax = 40;
  /// Which victim selector the ruin operator uses: -1 draws uniformly among all of them, otherwise
  /// 0 uniform, 1 relatedness (Shaw), 2 one (entity, day) bucket, 3 one community of the conflict
  /// graph, 4 the buckets carrying the largest idle-period cost.  Fixing it is what lets the
  /// selectors be compared against one another.
  int ruinSelector = -1;
  int koptK = 12, koptExtra = 0;
  bool koptIdentityCheck = true;

  // ---- adaptive operator selection -----------------------------------------------------------
  Credit credit = Credit::Work;
  /// The unit in which work and time normalisers are expressed: the normaliser is the bucket count
  /// (or the microseconds) divided by this.  1 keeps the raw count; a reference cost per draw makes
  /// the normaliser dimensionless ("draw equivalents"), so that kappa means the same thing as under
  /// per-application credit and only the inverse-cost re-weighting differs between the regimes.
  double creditUnit = 1.0;
  int banditSegment = 4000;
  double banditDecay = 0.7;
  double banditScale = 300.0;
  double weightFloor = 0.05, weightCeiling = 40.0;

  // ---- targeting -----------------------------------------------------------------------------
  double hotShare = 0.7;
  int64_t hotRefresh = 50000;
  int roomSample = 96;
  int roomScanFullBelow = 256;

  // ---- escape --------------------------------------------------------------------------------
  bool useDeep = true;          ///< level 1: bounded strict-descent large-neighbourhood phase
  bool useKick = true;          ///< level 2: perturb and repair
  bool useFresh = true;         ///< level 3: forget the incumbent and construct again
  bool kickFromBest = true;     ///< anchor the perturbation at the incumbent, not the working state
  bool adaptiveKick = true;
  int kickMin = 12, kickMax = 300;
  /// What happens to the acceptance history when a perturbation is applied.  The iterated
  /// local search literature analyses the *anchor* of a perturbation at length and says nothing
  /// about this, yet the three policies produce materially different post-kick dynamics.
  ///   0  refill every cell at the perturbed state's cost
  ///   1  leave the history untouched
  ///   2  refill every cell at the incumbent's cost
  int kickHistoryPolicy = 0;
  int64_t stagnationMoves = 60000;
  int64_t deepEvery = 20000;
  int64_t restartAfter = 1200000;

  bool cooperate = true;
  int poolSize = 8;
  double poolMinDist = 0.01;

  // ---- construction --------------------------------------------------------------------------
  std::string construction = "mrv";  ///< mrv | random | shuffled-mrv (= mrv with a shuffled prefix)
  /// Start from this schedule instead of constructing one.  Used when the search is the local
  /// search inside a memetic algorithm, so that the comparison charges both methods the same work
  /// for the same thing.
  const std::vector<Placement>* warmStart = nullptr;

  // ---- a non-separable term family -----------------------------------------------------------
  /// Optional factory for an ExtraTerms carried alongside the bucket objective.  A factory rather
  /// than a pointer because each worker owns a State and an ExtraTerms is mutable state that two
  /// of them must not share.  Null -- the case for every instance in this series apart from the
  /// standard-benchmark study -- leaves the objective exactly the bucket-separable one.
  std::function<std::unique_ptr<ExtraTerms>()> extraFactory;

  // ---- reporting -----------------------------------------------------------------------------
  int64_t sampleEveryMs = 0;    ///< 0 = no trajectory
  int64_t sampleEveryCandidates = 0;  ///< machine-independent alternative to sampleEveryMs
  bool collectOperatorStats = true;
  /// Width, in candidate evaluations, of the buckets of the acceptance trace.  Zero turns the trace
  /// off.  With it on, the search records for every candidate the age of the current cost level --
  /// the number of candidates since the working cost last strictly improved -- and whether the
  /// candidate was a strictly worsening one that the acceptance rule nevertheless admitted.  That
  /// is the observable form of the bar-collapse theorem: the uphill acceptance rate must fall to
  /// zero within the history length of the last strict improvement.
  int64_t acceptanceTraceBucket = 0;

  // ---- additions of the thesis ---------------------------------------------------------------
  /// Budget-progress schedules.  When set, the simulated-annealing temperature and the great-deluge
  /// level are functions of the fraction p in [0,1] of the budget already spent (the largest of the
  /// time, candidate and work fractions), so that a schedule ends exactly where its budget does,
  /// whatever the budget currency:  T(p) = T0 (Tf/T0)^p  and  B(p) = B0 (1 - p) (+ the incumbent).
  bool progressSchedule = false;
  double saFinalRatio = 1e-4;    ///< Tf / T0 of the progress schedule
  /// Great deluge (engine "gd"): the level starts at (1 + gdUp) times the first hard-free cost and
  /// falls linearly to zero over the rest of the budget.  Record-to-record travel (engine "rrt"):
  /// accept when the candidate is within rrtDeviation * (1 - p) of the record.  While the working
  /// schedule still has a hard violation both rules accept only non-worsening candidates.
  double gdUp = 0.05;
  double rrtDeviation = 0.02;
  /// Collapse-triggered escape: once the working cost has been constant for collapseEscape * L
  /// candidates (L the history length) the acceptance bar has provably collapsed onto the current
  /// cost (the bar-collapse theorem), so the escape ladder is entered at once instead of waiting for
  /// the stagnation counters.  0 switches it off.
  int collapseEscape = 0;
  /// What the collapse trigger does: 0 enters the escape ladder, 1 refills the history at
  /// (1 + collapseLift) times the current cost (a re-opening of the bar without a perturbation).
  int collapseMode = 0;
  double collapseLift = 0.002;
  /// Exact room re-assignment operator ("rematch"): all classes that start in one (day, time) cell
  /// get their rooms re-assigned by a minimum-cost assignment over the linearised room-dependent
  /// penalty, and the result is offered to the acceptance rule like any other candidate.
  bool useRematch = false;

  // ---- E14: the window-directed components ----------------------------------------------------
  /// Block shift ("shift"): pick an idle bell of one entity's day and move the contiguous block of
  /// that entity's classes on one side of it one step of their own domains towards it, all in one
  /// candidate -- the operator the window-migration proposition asks for.
  bool useShift = false;
  int shiftRoomSample = 12;     ///< rooms tried when a moved class cannot keep its room
  bool shiftRepair = false;     ///< after the shift, lift the classes it collides with and re-insert them
  bool shiftPickWindowed = false;  ///< choose only an entity whose day has a window; stop the block at a fixed class
  bool shiftFull = false;       ///< move the block by the whole gap (up to four bells), not one domain step
  /// Objective-aligned insertion score: the greedy scan of recreate weighs a lecturer's and a group's
  /// idle period by the marginal cost of its term, beta_i (2 Pi_i + 1/2), instead of counting both alike.
  bool alignedScore = false;
  /// Day-closure ruin selector: an entity-day with an idle period together with the classes the
  /// other participants of its classes have on that day, the entity's own classes first.  Added as a
  /// sixth selector, drawn like the others.
  bool ruinDayClosure = false;
  double closureShare = -1;     ///< > 0: the day-closure selector is drawn with this probability
  /// Order of re-insertion in recreate: 0 random (the default), 1 most constrained first, 2 most
  /// connected first (most entities), 3 most connected and then most constrained first, 4 static
  /// regret-2 (every victim scanned once with all victims lifted; the largest gap between its best and
  /// its best placement in another slot first), 5 dynamic regret-2 (re-scanned after every insertion,
  /// O(k^2) scans).
  int recreateOrder = 0;
  /// SISR-style "blinks": every slot of the greedy scan is skipped with this probability (0 = off).
  double blinkRate = 0.0;
  /// Victim selector of repack: 2 (one bucket, the default) or 5 (day closure, capped at 16).
  int repackSelector = 2;
  double ruinShrink = 0;        ///< > 0: the ruin size shrinks with the spent budget fraction (exponent)
  /// After the greedy re-insertion, every victim is lifted once more and re-inserted (a polishing pass).
  bool recreatePolish = false;
  /// Victims that were unplaced before the ruin are re-inserted first, whatever the order (a fixed
  /// order such as 2 can otherwise starve a class with few entities that lost its place long ago).
  bool rescueFirst = false;
  /// > 0: scanBest keeps its exactTop best placements by the scan score and returns the one whose
  /// exact effect (hard count, then the surrogate f, after placing it) is best.  0: the scan minimum.
  int exactTop = 0;
  /// Annealing temperature relative to the current cost instead of the constructed one: with the
  /// budget schedule, T = saT0 * max(1, cost of the working state) * saFinal^p, recomputed every 1024
  /// candidates.  Makes the schedule independent of how bad the construction was.
  bool relativeTemperature = false;
  /// > 0: when the incumbent has not improved for this fraction of the budget, the schedule is set
  /// back by reheatBack (the effective progress p - offset), at most once per stall.
  double reheatStall = 0;
  double reheatBack = 0.3;
  /// > 1: the budget is split into this many equal segments; each starts from a fresh construction
  /// with its own budget schedule (progress measured within the segment), no elite adoption, and the
  /// best schedule of all segments is returned (independent restarts).
  int segments = 1;
  /// Block shift: move the side of the gap whose nearest class is movable (a fixed class anchors).
  bool shiftAnchor = false;
  /// > 0: with this probability the ruin uses the two-day closure selector (an entity-day with an idle
  /// period, another day of the entity, and the other participants' classes on both days).
  double twoDayShare = 0;
  /// > 0: while classes are unplaced, with this probability the ruin is seeded at an unplaced class and takes
  /// the classes of its participants on one day of its domain (re-inserted after it, with rescue).
  double rescueRuin = 0;
};

struct OperatorStat {
  int64_t draws = 0;        ///< times the operator was selected
  int64_t applied = 0;      ///< times it produced a candidate
  int64_t accepted = 0;
  int64_t improved = 0;
  int64_t work = 0;         ///< buckets recomputed
  double gain = 0;          ///< total surrogate reduction credited to it
  double finalWeight = 0;
  int64_t bests = 0;        ///< accepted candidates that gave a new incumbent (instrumentation only)
};

/// The victim selectors of the ruin operator, in the order of SearchResult::selectors.
enum RuinSelector {
  kSelUniform = 0,
  kSelRelated,
  kSelBucket,
  kSelCommunity,
  kSelIdleCost,
  kSelDayClosure,
  kSelTwoDayClosure,
  kSelRescue,
  kNumSelectors
};
const char* selectorName(int sel);

struct TrajectoryPoint {
  int64_t ms = 0;
  int64_t candidates = 0;
  double hard = 0, soft = 0, objective = 0;
};

struct SearchResult {
  std::vector<Placement> best;
  double hard = 0, soft = 0, objective = 0;
  int unplaced = 0;
  int64_t candidates = 0, workUnits = 0, elapsedMs = 0;
  int64_t kicks = 0, freshRestarts = 0, deepPhases = 0, adoptions = 0;
  int64_t collapseEscapes = 0;   ///< escapes entered by the collapse trigger
  int64_t rematchCalls = 0;      ///< invocations of the room re-assignment operator
  /// Weight updates (one per active operator per segment), and how many of them ended at the
  /// ceiling or at the floor of the weight bounds: how often the clipping, rather than the credit,
  /// decided an operator's weight.
  int64_t weightUpdates = 0, ceilingHits = 0, floorHits = 0;
  int64_t draws = 0;          ///< operator draws in the adaptive loop, applied or not
  int stopReason = 0;         ///< 1 candidate budget, 2 optimum reached, 3 clock, 4 work budget
  double constructedObjective = 0;
  std::vector<OperatorStat> ops;
  /// The ruin operator's statistics split by the victim selector of each application
  /// (draws = applications attempted with that selector).  Instrumentation only.
  std::vector<OperatorStat> selectors;
  std::vector<TrajectoryPoint> trajectory;
  /// Acceptance trace, bucketed by the age of the current cost level; see
  /// SearchOptions::acceptanceTraceBucket.
  std::vector<int64_t> traceTotal, traceUphillOffered, traceUphillAccepted;
  /// ExtraTerms::counters() of each worker's additional terms, summed over workers; empty when the
  /// search carries none.  Copied while the workers exist.
  std::vector<int64_t> extraCounters;
};

#ifdef TT_SCAN_DIAG
/// Diagnostic build only: scans counted, and scans on which the pre-17-October pruning rule would
/// have returned a worse placement than the exact scan did.
void scanDiag(long long& calls, long long& worse, bool reset);
#endif

/// The construction the search starts from (MRV greedy by default), on its own.
std::vector<Placement> constructSchedule(const Instance& inst, uint64_t seed,
                                         const std::string& how = "mrv",
                                         const double* beta = kDefaultBeta);

SearchResult solve(const Instance& inst, const SearchOptions& opt,
                   const double* beta = kDefaultBeta);

/// A ceiling on the candidate budget of every subsequent solve(), and the ceiling in force.
///
/// Several experiments set their own budgets -- a ladder that doubles, or a figure fixed by the
/// quantity being traced -- so a smoke run cannot be made short by passing a smaller --budget.  The
/// cap exists so that such a run can execute the whole design at a size that finishes in minutes.
/// Zero means no ceiling, which is the default and is what every reported number was produced under;
/// an experiment that walks a budget ladder skips the rungs above the ceiling rather than repeating
/// the highest one it is allowed, so a capped run never records a budget it did not spend.
void setBudgetCap(int64_t cap);
int64_t budgetCap();

/// Label propagation over the class-entity bipartite graph: the partition a large neighbourhood is
/// aimed at.  Exposed because one of the studies measures the partition itself.
std::vector<int32_t> buildClusters(const Instance& inst, uint64_t seed, int rounds = 6);

/// Modularity of a partition of the movable classes with respect to the class-class conflict graph
/// (two classes adjacent when they share an entity).  Used to compare the discovered communities
/// against a declared partition.
double partitionModularity(const Instance& inst, const std::vector<int32_t>& label);

/// Proposition 1 of the operator-credit article, checked on the implementation: every successful
/// winfix proposal is a single-class relocation that move can also propose (a movable class, a slot
/// of its domain, its current room, a placement different from the current one).  Checked on the
/// configuration that disproved an earlier version and along random walks on generated instances.
/// `proposals` counts the winfix proposals examined, `violations` those that move could not make.
bool winfixCoveredByMove(int& proposals, int& violations, bool& counterexampleOk);

/// Test hook for the selftest: draw one victim set of ruin selector 5 (day closure) or 6 (two-day closure)
/// on a given schedule, with victim limit k; reports the entity and day(s) the selector chose.
std::vector<int> closureVictimsForTest(const Instance& inst, const std::vector<Placement>& sched, int selector, int k,
                                       uint64_t seed, int& entity, int& day, int& day2);

}  // namespace tt
