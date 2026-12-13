#include "search.hpp"

#include "generate.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <atomic>
#include <chrono>
#include <cmath>
#include <memory>
#include <mutex>
#include <thread>

#include "hungarian.hpp"
#include "rng.hpp"

namespace tt {

#ifdef TT_SCAN_DIAG
// Diagnostic build only (cmake -DTT_SCAN_DIAG=ON): how often the pruning rule used before
// 17 October 2026 -- partial scores compared with the best before the extra terms were added --
// would have returned a placement worse than the exact minimum the current scan returns, on the
// same scans.  Counted per process; reset by scanDiag().
static long long gScanDiagCalls = 0, gScanDiagWorse = 0;
void scanDiag(long long& calls, long long& worse, bool reset) {
  calls = gScanDiagCalls;
  worse = gScanDiagWorse;
  if (reset) gScanDiagCalls = gScanDiagWorse = 0;
}
#endif

const char* operatorName(int op) {
  switch (op) {
    case kMove: return "move";
    case kSwap: return "swap";
    case kChain: return "chain";
    case kKempe: return "kempe";
    case kRuin: return "ruin";
    case kRepack: return "repack";
    case kKopt: return "kopt";
    case kDayFix: return "dayfix";
    case kWinFix: return "winfix";
    case kRematch: return "rematch";
    case kShift: return "shift";
    default: return "?";
  }
}

const char* selectorName(int sel) {
  switch (sel) {
    case kSelUniform: return "uniform";
    case kSelRelated: return "related";
    case kSelBucket: return "bucket";
    case kSelCommunity: return "community";
    case kSelIdleCost: return "idle-cost";
    case kSelDayClosure: return "day-closure";
    case kSelTwoDayClosure: return "two-day-closure";
    case kSelRescue: return "rescue";
    default: return "?";
  }
}

namespace {

using Clock = std::chrono::steady_clock;

constexpr double kClashPrice = 1e9;   ///< Lambda in the candidate-scoring function
constexpr double kTravelPrice = 1e7;  ///< Theta

/// The lexicographic incumbent key (unplaced, hard, f).  Nothing in f counts a class that is not
/// scheduled at all -- an unplaced class is in no bucket -- so deleting a class would *lower* f.
/// Every "is this better" test in the search uses this key, not f.
struct Key {
  int unplaced = 1 << 30;
  double hard = 1e300;
  double obj = 1e300;
  bool operator<(const Key& o) const {
    if (unplaced != o.unplaced) return unplaced < o.unplaced;
    if (hard != o.hard) return hard < o.hard;
    return obj < o.obj;
  }
};

struct Shared {
  std::mutex mu;
  Key bestKey;
  std::vector<Placement> best;
  std::vector<std::vector<Placement>> pool;
  std::vector<Key> poolKey;
  std::atomic<bool> stop{false};
};

}  // namespace

// =================================================================================================
//  Clusters
// =================================================================================================

std::vector<int32_t> buildClusters(const Instance& inst, uint64_t seed, int rounds) {
  Rng rng(seed);
  const int nC = inst.nClasses();
  const int nE = inst.nEntities();
  std::vector<int32_t> classLabel(nC), entityLabel(nE, -1);
  for (int c = 0; c < nC; ++c) classLabel[c] = c;

  std::vector<std::vector<int32_t>> entityClasses(nE);
  for (int c = 0; c < nC; ++c)
    for (int32_t e : inst.classes[c].staticEntities) entityClasses[e].push_back(c);

  std::vector<int32_t> tally;
  auto plurality = [&](const std::vector<int32_t>& labels) -> int32_t {
    if (labels.empty()) return -1;
    tally = labels;
    std::sort(tally.begin(), tally.end());
    int32_t best = tally[0];
    int bestCount = 0, run = 0;
    for (size_t i = 0; i < tally.size(); ++i) {
      run = (i > 0 && tally[i] == tally[i - 1]) ? run + 1 : 1;
      if (run > bestCount || (run == bestCount && rng.coin(0.5))) {
        bestCount = run;
        best = tally[i];
      }
    }
    return best;
  };

  std::vector<int32_t> buf;
  for (int r = 0; r < rounds; ++r) {
    for (int e = 0; e < nE; ++e) {
      buf.clear();
      for (int32_t c : entityClasses[e]) buf.push_back(classLabel[c]);
      entityLabel[e] = plurality(buf);
    }
    for (int c = 0; c < nC; ++c) {
      buf.clear();
      for (int32_t e : inst.classes[c].staticEntities)
        if (entityLabel[e] >= 0) buf.push_back(entityLabel[e]);
      const int32_t l = plurality(buf);
      if (l >= 0) classLabel[c] = l;
    }
  }

  // Compact the labels.
  std::vector<int32_t> remap(nC, -1);
  int next = 0;
  for (int c = 0; c < nC; ++c) {
    if (remap[classLabel[c]] < 0) remap[classLabel[c]] = next++;
    classLabel[c] = remap[classLabel[c]];
  }
  return classLabel;
}

double partitionModularity(const Instance& inst, const std::vector<int32_t>& label) {
  // The class-class conflict graph: two classes adjacent when they share a lecturer or a group.
  const int nC = inst.nClasses();
  std::vector<std::vector<int32_t>> ent(inst.nEntities());
  for (int c = 0; c < nC; ++c)
    for (int32_t e : inst.classes[c].staticEntities)
      if (!inst.isAbstractEntity(e)) ent[e].push_back(c);

  std::vector<double> degree(nC, 0.0);
  double m2 = 0.0, inside = 0.0;
  for (const auto& members : ent) {
    for (size_t i = 0; i < members.size(); ++i)
      for (size_t j = i + 1; j < members.size(); ++j) {
        const int a = members[i], b = members[j];
        degree[a] += 1;
        degree[b] += 1;
        m2 += 2;
        if (label[a] == label[b]) inside += 2;
      }
  }
  if (m2 == 0) return 0.0;
  std::vector<double> comDeg;
  for (int c = 0; c < nC; ++c) {
    const int l = label[c];
    if (static_cast<int>(comDeg.size()) <= l) comDeg.resize(l + 1, 0.0);
    comDeg[l] += degree[c];
  }
  double expected = 0.0;
  for (double d : comDeg) expected += (d / m2) * (d / m2);
  return inside / m2 - expected;
}

// =================================================================================================
//  Worker
// =================================================================================================

namespace {

class Worker {
 public:
  Worker(const Instance& inst, const SearchOptions& opt, const double* beta, uint64_t seed,
         Shared& shared)
      : in_(inst), opt_(opt), rng_(seed), st_(inst, beta), shared_(shared) {
    // A worker owns its own copy of any non-separable term family, because it is mutable state
    // that travels with the schedule the worker is holding.
    if (opt.extraFactory) {
      extraOwn_ = opt.extraFactory();
      extra_ = extraOwn_.get();
      st_.setExtraTerms(extra_);
    }
    for (int i = 0; i < kNumTerms; ++i) beta_[i] = beta[i];
    enabled_.assign(kNumOperators, false);
    enabled_[kMove] = opt.useMove;
    enabled_[kSwap] = opt.useSwap;
    enabled_[kChain] = opt.useChain;
    enabled_[kKempe] = opt.useKempe;
    enabled_[kRuin] = opt.useLns;
    enabled_[kRepack] = opt.useRepack;
    enabled_[kKopt] = opt.useKopt;
    enabled_[kDayFix] = opt.useDayFix;
    enabled_[kWinFix] = opt.useWinFix;
    enabled_[kRematch] = opt.useRematch;
    enabled_[kShift] = opt.useShift;
    for (int i = 0; i < kNumOperators; ++i)
      if (enabled_[i]) active_.push_back(i);
    if (active_.empty()) {
      enabled_[kMove] = true;
      active_.push_back(kMove);
    }
    weight_.assign(kNumOperators, 1.0);
    weight_[kMove] = 4.0;
    weight_[kSwap] = 4.0;
    stats_.assign(kNumOperators, OperatorStat{});
    segReward_.assign(kNumOperators, 0.0);
    segWork_.assign(kNumOperators, 0.0);
    segTime_.assign(kNumOperators, 0.0);
    segDraws_.assign(kNumOperators, 0.0);
    traceTotal_.assign(64, 0);
    traceUpOffered_.assign(64, 0);
    traceUpAccepted_.assign(64, 0);
  }

  void setClusters(const std::vector<int32_t>* cl, const std::vector<std::vector<int32_t>>* mem) {
    cluster_ = cl;
    clusterMembers_ = mem;
  }

  void run(Clock::time_point deadline, SearchResult& out);
  /// Construct a schedule exactly as the search starts and return it (for other methods).
  std::vector<Placement> constructOnly() { construct(); return st_.placements(); }

  const State& state() const { return st_; }
  int64_t candidates() const { return candidates_; }

  /// Test hook (selftest only): load a schedule and draw one victim set with a given selector.
  int selectForTest(const std::vector<Placement>& sched, int selector, int k, std::vector<int>& out,
                    int& entity, int& day, int& day2) {
    st_.setAll(sched);
    st_.flush();
    refreshLists();
    testEntity_ = testDay_ = testDay2_ = -1;
    const int n = selectVictims(selector, k, out);
    entity = testEntity_;
    day = testDay_;
    day2 = testDay2_;
    return n;
  }

 private:
  // ---- construction ---------------------------------------------------------------------------
  void construct();

  // ---- candidate scoring ----------------------------------------------------------------------
  double scoreCandidate(int c, int day, int time, Parity parity, int room);
  /// The part of the candidate score that does not depend on the room: clashes and idle-period
  /// change over the class's own participants.  Hoisting it out of the room loop is what makes a
  /// full scan of S(c) x R(c) affordable.
  double peopleScore(int c, int day, int time, Parity parity, double& clashesOut);
  int roomClashes(int c, int day, int time, Parity parity, int room);
  int travelViolations(int c, int day, int time, Parity parity, int room);
  bool capOkPeople(int c, int day);
  bool scanBest(int c, bool wide, Placement& out);
  bool scanBestOne(int c, bool wide, Placement& out);
  /// The k best placements by the scan score, into topK_ (unordered); false if there is none.
  bool scanTopK(int c, bool wide, int k);
  std::vector<std::pair<double, Placement>> topK_;
  std::vector<Mask> roomOccN_, roomOccD_;
  std::vector<uint8_t> roomFresh_;
  /// Like scanBest, and also the score of the best placement and of the best placement in another
  /// slot (1e300 when there is none): the regret of postponing c.
  bool scanTop2(int c, bool wide, Placement& out, double& best, double& second);

  // ---- acceptance -----------------------------------------------------------------------------
  double cost() const {
    return lambda_ * st_.hard() + st_.surrogate() + 8.0 * lambda_ * st_.unplaced();
  }
  bool acceptTest(double candidate, double current);
  void refillHistory(double c);
  /// Write one history cell while maintaining the running maximum in O(1) amortised time.  The
  /// maximum is recomputed only when the last cell holding it is overwritten.
  void replaceHistory(size_t idx, double value);

  // ---- candidate bookkeeping ------------------------------------------------------------------
  void begin() { journal_.clear(); }
  void doPlace(int c, const Placement& p) {
    journal_.push_back({c, st_.placementOf(c)});
    st_.place(c, p);
  }
  void rollback() {
    for (size_t i = journal_.size(); i-- > 0;) st_.place(journal_[i].first, journal_[i].second);
    st_.flush();
    journal_.clear();
  }

  // ---- operators ------------------------------------------------------------------------------
  bool opMove();
  bool opSwap();
  bool opChain();
  bool opKempe();
  bool opRuin();
  bool opRepack();
  bool opKopt();
  bool opDayFix();
  bool opWinFix();
  bool opRematch();
  bool opShift();
  bool apply(int op);

  friend int winfixSupportCheck(const Instance& in, const std::vector<Placement>& start,
                                uint64_t seed, int steps, int& proposals);

  // ---- targeting ------------------------------------------------------------------------------
  int pick();
  void refreshLists();
  int selectVictims(int selector, int k, std::vector<int>& out);
  bool recreate(std::vector<int>& victims);
  void refinePairs(const std::vector<int>& members, int rounds);

  // ---- escape ---------------------------------------------------------------------------------
  bool deepPhase();
  void kickFromBest();
  void restartFresh();
  bool adoptElite();
  /// Record the working state as the incumbent if it is lexicographically better.
  bool noteIncumbent();

  int selectOperator();
  void endSegment();

  const Instance& in_;
  const SearchOptions& opt_;
  Rng rng_;
  State st_;
  std::unique_ptr<ExtraTerms> extraOwn_;   ///< owned; attached to st_ when a factory is supplied
  ExtraTerms* extra_ = nullptr;            ///< == extraOwn_.get(), or null
  Shared& shared_;
  double beta_[kNumTerms];

  std::vector<uint8_t> enabled_;
  std::vector<int> active_;
  std::vector<double> weight_, segReward_, segWork_, segTime_, segDraws_;
  std::vector<OperatorStat> stats_;
  // instrumentation of the ruin operator by victim selector (never read by the search)
  int lastSelector_ = -1;
  int stopReason_ = 0;   // 1 candidates, 2 optimum (f = 0, H = 0, all placed), 3 clock, 4 work
  int testEntity_ = -1, testDay_ = -1, testDay2_ = -1;   // the bucket a closure selector chose
  std::vector<OperatorStat> selStats_ = std::vector<OperatorStat>(kNumSelectors);
  int64_t segApplied_ = 0;
  int64_t weightUpdates_ = 0, ceilingHits_ = 0, floorHits_ = 0, drawsTotal_ = 0;

  std::vector<std::pair<int, Placement>> journal_;
  std::vector<double> history_;
  double dlasMax_ = 0;
  int64_t dlasMaxCount_ = 0;
  double schcBound_ = 0;
  int64_t schcCount_ = 0;
  double temperature_ = 0;
  double lambda_ = 1e6;

  std::vector<Placement> incumbent_;
  Key incumbentKey_;
  double incumbentSoft_ = 0;
  int64_t candidates_ = 0;
  int64_t sinceBest_ = 0, sinceDeep_ = 0, movesSinceIncumbent_ = 0, sinceAdopt_ = 0;
  int64_t blockAdoptUntil_ = 0;
  int kickSize_ = 12;
  int koptWidth_ = 4;

  std::vector<int64_t> traceTotal_, traceUpOffered_, traceUpAccepted_;
  int64_t levelAge_ = 0;
  // thesis additions: budget progress, deluge level, record, collapse-triggered escapes
  double progress_ = 0;
  double hardBefore_ = 0;
  bool gdStarted_ = false;
  double gdL0_ = 0, gdP0_ = 0;
  double rrtRecord_ = 1e300;
  double saT0_ = 0;
  Key reheatSeenKey_;
  double reheatLastImprove_ = 0, reheatOffset_ = 0;
  int64_t reheats_ = 0;
  int segment_ = 0;
  std::vector<int32_t> unplacedList_;
  int64_t collapseEscapes_ = 0;
  int64_t rematchCalls_ = 0;
  std::vector<int32_t> hot_, warm_;
  const std::vector<int32_t>* cluster_ = nullptr;
  const std::vector<std::vector<int32_t>>* clusterMembers_ = nullptr;

  std::vector<int32_t> ents_;
  std::vector<int> victims_, scratchInt_;

 public:
  int64_t kicks_ = 0, fresh_ = 0, deeps_ = 0, adoptions_ = 0;
  int64_t collapseEscapes() const { return collapseEscapes_; }
  double constructedObjective_ = 0;
};

// ---- construction -------------------------------------------------------------------------------

void Worker::construct() {
  st_.clear();
  std::vector<int32_t> order = in_.movable;
  rng_.shuffle(order);
  if (opt_.construction != "random") {
    // Most-constrained-first.  The shuffle above matters: the difficulty key is coarse, thousands
    // of classes share a value, and without it every construction is the same construction, so a
    // restart lands exactly where the last one did.
    std::stable_sort(order.begin(), order.end(), [&](int32_t a, int32_t b) {
      const ClassSpec& ca = in_.classes[a];
      const ClassSpec& cb = in_.classes[b];
      const int64_t da = static_cast<int64_t>(ca.slots.size()) * std::max<size_t>(1, ca.rooms.size());
      const int64_t db = static_cast<int64_t>(cb.slots.size()) * std::max<size_t>(1, cb.rooms.size());
      if (da != db) return da < db;
      return ca.lecturers.size() + ca.groups.size() > cb.lecturers.size() + cb.groups.size();
    });
  }
  Placement p;
  for (int32_t c : order) {
    if (scanBestOne(c, false, p) || scanBestOne(c, true, p)) st_.place(c, p);   // stale buckets: no probes
  }
  st_.flush();
}

// ---- candidate scoring --------------------------------------------------------------------------

bool Worker::capOkPeople(int c, int day) {
  const ClassSpec& cs = in_.classes[c];
  for (int32_t e : cs.staticEntities) {
    if (in_.isAbstractEntity(e)) continue;
    const int cap = in_.maxPerDay[e];
    if (cap >= (1 << 20)) continue;
    int n = static_cast<int>(st_.members(e, day).size());
    for (int32_t x : st_.members(e, day))
      if (x == c) --n;
    if (n + 1 > cap) return false;
  }
  return true;
}

double Worker::peopleScore(int c, int day, int time, Parity parity, double& clashesOut) {
  const ClassSpec& cs = in_.classes[c];
  const Mask& mu = in_.maskOf(time, st_.durationIdx(c));
  double clashes = 0, windowDelta = 0;
  double wLect = 1.0, wGroup = 1.0;
  if (opt_.alignedScore) {
    // marginal surrogate cost of half an idle period, relative to a lecturer's at Pi = 0
    const double b7 = beta_[kLecturerWindow], b8 = beta_[kGroupWindow];
    const double unit = std::max(1e-9, b7 * 0.5);
    wLect = b7 * (2.0 * st_.term(kLecturerWindow) + 0.5) / unit;
    wGroup = b8 * (2.0 * st_.term(kGroupWindow) + 0.5) / unit;
  }
  for (int32_t e : cs.staticEntities) {
    const bool abstractEntity = in_.isAbstractEntity(e);
    const double we = e < in_.nLecturers ? wLect : wGroup;
    const std::vector<int32_t>& mem = st_.members(e, day);
    if (!abstractEntity) {
      const BucketStat& s = st_.stat(e, day);
      // A member that clashes with the candidate shares a week with it and lies in that week's
      // occupancy, so an empty intersection with the occupancy masks of an up-to-date bucket means
      // no clash (exact; during construction several places share one flush, so buckets can be stale).
      if (!st_.fresh(e, day) ||
          (inWeek(parity, 1) && mu.intersects(s.occNum)) || (inWeek(parity, 2) && mu.intersects(s.occDen))) {
        for (int32_t m : mem) {
          if (m == c) continue;
          const Placement& pm = st_.placementOf(m);
          if (!weeksOverlap(parity, pm.parity)) continue;
          if (mu.intersects(in_.maskOf(pm.time, st_.durationIdx(m)))) ++clashes;
        }
      }
      const bool person = !in_.isRoomEntity(e);   // the bucket's idle counts are kept for people only
      for (int w = 1; w <= 2; ++w) {
        if (!inWeek(parity, w)) continue;
        const Mask& occ = (w == 1) ? s.occNum : s.occDen;
        const int before = person ? ((w == 1) ? s.winNum : s.winDen)
                                  : occ.span().andNot(occ).operator&(in_.bells).count();
        const Mask after = occ | mu;
        const int post = after.span().andNot(after).operator&(in_.bells).count();
        windowDelta += 0.5 * (post - before) * we;
      }
    }
  }
  clashesOut = clashes;
  return kClashPrice * clashes + windowDelta;
}

int Worker::roomClashes(int c, int day, int time, Parity parity, int room) {
  if (room < 0) return 0;
  const Mask& mu = in_.maskOf(time, st_.durationIdx(c));
  const BucketStat& s = st_.stat(in_.roomId(room), day);
  if (st_.fresh(in_.roomId(room), day) &&
      !((inWeek(parity, 1) && mu.intersects(s.occNum)) || (inWeek(parity, 2) && mu.intersects(s.occDen))))
    return 0;   // no member can clash (exact; see peopleScore)
  int n = 0;
  for (int32_t m : st_.members(in_.roomId(room), day)) {
    if (m == c) continue;
    const Placement& pm = st_.placementOf(m);
    if (!weeksOverlap(parity, pm.parity)) continue;
    if (mu.intersects(in_.maskOf(pm.time, st_.durationIdx(m)))) ++n;
  }
  return n;
}

int Worker::travelViolations(int c, int day, int time, Parity parity, int room) {
  const ClassSpec& cs = in_.classes[c];
  const Mask& mu = in_.maskOf(time, st_.durationIdx(c));
  Placement cand{static_cast<int8_t>(day), static_cast<int16_t>(time), parity,
                 static_cast<int32_t>(room)};
  const int sc = in_.times[time].startMinute, ec = sc + cs.duration;
  int bad = 0;
  for (int32_t e : cs.staticEntities) {
    if (in_.isAbstractEntity(e) || in_.isRoomEntity(e)) continue;
    for (int32_t m : st_.members(e, day)) {
      if (m == c) continue;
      const Placement& pm = st_.placementOf(m);
      if (!weeksOverlap(parity, pm.parity)) continue;
      if (mu.intersects(in_.maskOf(pm.time, st_.durationIdx(m)))) continue;
      const int sm = in_.times[pm.time].startMinute, em = sm + in_.classes[m].duration;
      if (sc < sm) {
        if (sm - ec < st_.journey(c, cand, m, pm)) ++bad;
      } else if (sm < sc) {
        if (sc - em < st_.journey(m, pm, c, cand)) ++bad;
      }
    }
  }
  return bad;
}

double Worker::scoreCandidate(int c, int day, int time, Parity parity, int room) {
  double clashes = 0;
  const double base = peopleScore(c, day, time, parity, clashes);
  const Placement cand{static_cast<int8_t>(day), static_cast<int16_t>(time), parity,
                       static_cast<int32_t>(room)};
  return base + kClashPrice * roomClashes(c, day, time, parity, room) +
         kTravelPrice * travelViolations(c, day, time, parity, room) +
         (extra_ ? extra_->delta(c, st_.placementOf(c), cand) : 0.0);
}

bool Worker::scanBest(int c, bool wide, Placement& out) {
  if (opt_.exactTop <= 0) return scanBestOne(c, wide, out);
  // keep the exactTop best by the scan score, then decide among them by the exact effect
  topK_.clear();
  if (!scanTopK(c, wide, opt_.exactTop)) return false;
  const Placement was = st_.placementOf(c);
  double bestH = 1e300, bestF = 1e300;
  for (const auto& tk : topK_) {
    st_.place(c, tk.second);
    st_.flush();
    const double h = st_.hard(), f = st_.surrogate();
    if (h < bestH || (h == bestH && f < bestF)) {
      bestH = h;
      bestF = f;
      out = tk.second;
    }
  }
  st_.place(c, was);
  st_.flush();
  return true;
}

bool Worker::scanBestOne(int c, bool wide, Placement& out) {
  const ClassSpec& cs = in_.classes[c];
  if (cs.slots.empty()) return false;
  double best = 1e300;
  bool found = false;

  const size_t nRooms = cs.rooms.size();
  const bool sample = !wide && nRooms > static_cast<size_t>(opt_.roomScanFullBelow);
  const size_t take = sample ? static_cast<size_t>(opt_.roomSample) : nRooms;
  const size_t roomOffset = nRooms ? (rng_.next() % nRooms) : 0;

  int lastDay = -1;
  bool dayCapOk = false;
  // Per-day cache of the sampled rooms' occupancy (exact: a room with an up-to-date bucket whose
  // occupancy misses the candidate's mask in the candidate's weeks has no clash; see roomClashes).
  roomOccN_.resize(take);
  roomOccD_.resize(take);
  roomFresh_.resize(take);
  for (const Slot& s : cs.slots) {
    if (s.day != lastDay) {
      lastDay = s.day;
      dayCapOk = capOkPeople(c, s.day);
      if (dayCapOk && nRooms)
        for (size_t k = 0; k < take; ++k) {
          const int r = cs.rooms[(roomOffset + k) % nRooms];
          const BucketStat& rs = st_.stat(in_.roomId(r), s.day);
          roomOccN_[k] = rs.occNum;
          roomOccD_[k] = rs.occDen;
          roomFresh_[k] = st_.fresh(in_.roomId(r), s.day);
        }
    }
    if (!dayCapOk) continue;
    if (opt_.blinkRate > 0 && rng_.unit() < opt_.blinkRate) continue;

    // The room-independent half, computed once per slot.  `bound` is a lower bound on the extra
    // terms' contribution at this slot, which can be negative (a lecture placed beside an isolated
    // one lowers compactness), so it is added before any partial score is compared with `best`:
    // without it the comparisons below could discard the placement that minimises the full score.
    double clashes = 0;
    const double base = peopleScore(c, s.day, s.time, s.parity, clashes);
    const double bound =
        extra_ ? extra_->deltaLowerBound(c, st_.placementOf(c), s.day, s.time, s.parity) : 0.0;
    if (base + bound >= best) continue;

    if (nRooms == 0) {
      Placement cand{static_cast<int8_t>(s.day), static_cast<int16_t>(s.time), s.parity, -1};
      const double total = base + kTravelPrice * travelViolations(c, s.day, s.time, s.parity, -1) +
                           (extra_ ? extra_->delta(c, st_.placementOf(c), cand) : 0.0);
      if (total < best) {
        best = total;
        out = Placement{static_cast<int8_t>(s.day), static_cast<int16_t>(s.time), s.parity, -1};
        found = true;
      }
      continue;
    }

    const Mask& muSlot = in_.maskOf(s.time, st_.durationIdx(c));
    for (size_t k = 0; k < take; ++k) {
      const int r = cs.rooms[(roomOffset + k) % nRooms];
      const bool roomQuiet = roomFresh_[k] && !((inWeek(s.parity, 1) && muSlot.intersects(roomOccN_[k])) ||
                                                (inWeek(s.parity, 2) && muSlot.intersects(roomOccD_[k])));
      const double partial = base + (roomQuiet ? 0.0 : kClashPrice * roomClashes(c, s.day, s.time, s.parity, r));
      // The travel term is the expensive one; evaluate it only for a candidate that is already
      // better than the best seen without it (and with the extra terms at their lower bound).
      if (partial + bound >= best) continue;
      if (!in_.roomFree(r, s.day, s.time)) continue;
      const int cap = in_.maxPerDay[in_.roomId(r)];
      if (cap < (1 << 20)) {
        int n = static_cast<int>(st_.members(in_.roomId(r), s.day).size());
        for (int32_t x : st_.members(in_.roomId(r), s.day))
          if (x == c) --n;
        if (n + 1 > cap) continue;
      }
      Placement cand{static_cast<int8_t>(s.day), static_cast<int16_t>(s.time), s.parity, r};
      const double total = partial +
                           kTravelPrice * travelViolations(c, s.day, s.time, s.parity, r) +
                           (extra_ ? extra_->delta(c, st_.placementOf(c), cand) : 0.0);
      if (total < best) {
        best = total;
        out = cand;
        found = true;
      }
    }
  }
#ifdef TT_SCAN_DIAG
  // The old rule, replayed on the same placements: prune on the partial score alone.
  {
    double bestOld = 1e300;
    bool foundOld = false;
    for (const Slot& s : cs.slots) {
      if (!capOkPeople(c, s.day)) continue;
      double clashes = 0;
      const double base = peopleScore(c, s.day, s.time, s.parity, clashes);
      if (base >= bestOld) continue;
      if (nRooms == 0) {
        Placement cand{static_cast<int8_t>(s.day), static_cast<int16_t>(s.time), s.parity, -1};
        const double total = base + kTravelPrice * travelViolations(c, s.day, s.time, s.parity, -1) +
                             (extra_ ? extra_->delta(c, st_.placementOf(c), cand) : 0.0);
        if (total < bestOld) { bestOld = total; foundOld = true; }
        continue;
      }
      for (size_t k = 0; k < take; ++k) {
        const int r = cs.rooms[(roomOffset + k) % nRooms];
        const double partial = base + kClashPrice * roomClashes(c, s.day, s.time, s.parity, r);
        if (partial >= bestOld) continue;
        if (!in_.roomFree(r, s.day, s.time)) continue;
        const int cap = in_.maxPerDay[in_.roomId(r)];
        if (cap < (1 << 20)) {
          int n = static_cast<int>(st_.members(in_.roomId(r), s.day).size());
          for (int32_t x : st_.members(in_.roomId(r), s.day))
            if (x == c) --n;
          if (n + 1 > cap) continue;
        }
        Placement cand{static_cast<int8_t>(s.day), static_cast<int16_t>(s.time), s.parity, r};
        const double total = partial + kTravelPrice * travelViolations(c, s.day, s.time, s.parity, r) +
                             (extra_ ? extra_->delta(c, st_.placementOf(c), cand) : 0.0);
        if (total < bestOld) { bestOld = total; foundOld = true; }
      }
    }
    ++gScanDiagCalls;
    if (found && foundOld && bestOld > best + 1e-9) ++gScanDiagWorse;
  }
#endif
#ifdef TT_CHECK_SCAN
  // Opt-in check (cmake -DTT_CHECK_SCAN=ON): score the same placements again without any pruning
  // and require the pruned scan to have found the same minimum.  Consumes no random numbers, so a
  // checked run follows the same trajectory as an unchecked one.
  {
    double exact = 1e300;
    for (const Slot& s : cs.slots) {
      if (!capOkPeople(c, s.day)) continue;
      double clashes = 0;
      const double base = peopleScore(c, s.day, s.time, s.parity, clashes);
      if (nRooms == 0) {
        Placement cand{static_cast<int8_t>(s.day), static_cast<int16_t>(s.time), s.parity, -1};
        exact = std::min(exact, base + kTravelPrice * travelViolations(c, s.day, s.time, s.parity, -1) +
                                    (extra_ ? extra_->delta(c, st_.placementOf(c), cand) : 0.0));
        continue;
      }
      for (size_t k = 0; k < take; ++k) {
        const int r = cs.rooms[(roomOffset + k) % nRooms];
        if (!in_.roomFree(r, s.day, s.time)) continue;
        const int cap = in_.maxPerDay[in_.roomId(r)];
        if (cap < (1 << 20)) {
          int n = static_cast<int>(st_.members(in_.roomId(r), s.day).size());
          for (int32_t x : st_.members(in_.roomId(r), s.day))
            if (x == c) --n;
          if (n + 1 > cap) continue;
        }
        Placement cand{static_cast<int8_t>(s.day), static_cast<int16_t>(s.time), s.parity, r};
        exact = std::min(exact, base + kClashPrice * roomClashes(c, s.day, s.time, s.parity, r) +
                                    kTravelPrice * travelViolations(c, s.day, s.time, s.parity, r) +
                                    (extra_ ? extra_->delta(c, st_.placementOf(c), cand) : 0.0));
      }
    }
    if (found != (exact < 1e300) || (found && best > exact + 1e-9)) {
      std::fprintf(stderr, "scanBest: pruned minimum %.6g above exhaustive minimum %.6g\n", best,
                   exact);
      std::abort();
    }
  }
#endif
  return found;
}

bool Worker::scanTop2(int c, bool wide, Placement& out, double& best, double& second) {
  const ClassSpec& cs = in_.classes[c];
  best = second = 1e300;
  if (cs.slots.empty()) return false;
  bool found = false;
  const size_t nRooms = cs.rooms.size();
  const bool sample = !wide && nRooms > static_cast<size_t>(opt_.roomScanFullBelow);
  const size_t take = sample ? static_cast<size_t>(opt_.roomSample) : nRooms;
  const size_t roomOffset = nRooms ? (rng_.next() % nRooms) : 0;
  int lastDay = -1;
  bool dayCapOk = false;
  for (const Slot& s : cs.slots) {
    if (s.day != lastDay) {
      lastDay = s.day;
      dayCapOk = capOkPeople(c, s.day);
    }
    if (!dayCapOk) continue;
    double clashes = 0;
    const double base = peopleScore(c, s.day, s.time, s.parity, clashes);
    const double bound =
        extra_ ? extra_->deltaLowerBound(c, st_.placementOf(c), s.day, s.time, s.parity) : 0.0;
    if (base + bound >= second) continue;
    // the minimum over the rooms of this slot; only it competes for best / second
    double slotBest = 1e300;
    Placement slotArg;
    if (nRooms == 0) {
      slotArg = Placement{static_cast<int8_t>(s.day), static_cast<int16_t>(s.time), s.parity, -1};
      slotBest = base + kTravelPrice * travelViolations(c, s.day, s.time, s.parity, -1) +
                 (extra_ ? extra_->delta(c, st_.placementOf(c), slotArg) : 0.0);
    } else {
      for (size_t k = 0; k < take; ++k) {
        const int r = cs.rooms[(roomOffset + k) % nRooms];
        const double partial = base + kClashPrice * roomClashes(c, s.day, s.time, s.parity, r);
        if (partial + bound >= std::min(slotBest, second)) continue;
        if (!in_.roomFree(r, s.day, s.time)) continue;
        const int cap = in_.maxPerDay[in_.roomId(r)];
        if (cap < (1 << 20)) {
          int n = static_cast<int>(st_.members(in_.roomId(r), s.day).size());
          for (int32_t x : st_.members(in_.roomId(r), s.day))
            if (x == c) --n;
          if (n + 1 > cap) continue;
        }
        Placement cand{static_cast<int8_t>(s.day), static_cast<int16_t>(s.time), s.parity, r};
        const double total = partial + kTravelPrice * travelViolations(c, s.day, s.time, s.parity, r) +
                             (extra_ ? extra_->delta(c, st_.placementOf(c), cand) : 0.0);
        if (total < slotBest) {
          slotBest = total;
          slotArg = cand;
        }
      }
    }
    if (slotBest < best) {
      second = best;
      best = slotBest;
      out = slotArg;
      found = true;
    } else if (slotBest < second) {
      second = slotBest;
    }
  }
  return found;
}

bool Worker::scanTopK(int c, bool wide, int kk) {
  const ClassSpec& cs = in_.classes[c];
  if (cs.slots.empty()) return false;
  const size_t K = static_cast<size_t>(kk);
  // threshold = the K-th best score so far (1e300 until K are held); topK_ is a max-heap on score
  auto cmp = [](const std::pair<double, Placement>& a, const std::pair<double, Placement>& b) { return a.first < b.first; };
  auto thr = [&]() { return topK_.size() < K ? 1e300 : topK_.front().first; };
  auto offer = [&](double sc, const Placement& p) {
    if (topK_.size() < K) {
      topK_.push_back({sc, p});
      std::push_heap(topK_.begin(), topK_.end(), cmp);
    } else if (sc < topK_.front().first) {
      std::pop_heap(topK_.begin(), topK_.end(), cmp);
      topK_.back() = {sc, p};
      std::push_heap(topK_.begin(), topK_.end(), cmp);
    }
  };
  const size_t nRooms = cs.rooms.size();
  const bool sample = !wide && nRooms > static_cast<size_t>(opt_.roomScanFullBelow);
  const size_t take = sample ? static_cast<size_t>(opt_.roomSample) : nRooms;
  const size_t roomOffset = nRooms ? (rng_.next() % nRooms) : 0;
  int lastDay = -1;
  bool dayCapOk = false;
  for (const Slot& s : cs.slots) {
    if (s.day != lastDay) {
      lastDay = s.day;
      dayCapOk = capOkPeople(c, s.day);
    }
    if (!dayCapOk) continue;
    double clashes = 0;
    const double base = peopleScore(c, s.day, s.time, s.parity, clashes);
    const double bound =
        extra_ ? extra_->deltaLowerBound(c, st_.placementOf(c), s.day, s.time, s.parity) : 0.0;
    if (base + bound >= thr()) continue;
    if (nRooms == 0) {
      Placement cand{static_cast<int8_t>(s.day), static_cast<int16_t>(s.time), s.parity, -1};
      offer(base + kTravelPrice * travelViolations(c, s.day, s.time, s.parity, -1) +
                (extra_ ? extra_->delta(c, st_.placementOf(c), cand) : 0.0), cand);
      continue;
    }
    for (size_t k = 0; k < take; ++k) {
      const int r = cs.rooms[(roomOffset + k) % nRooms];
      const double partial = base + kClashPrice * roomClashes(c, s.day, s.time, s.parity, r);
      if (partial + bound >= thr()) continue;
      if (!in_.roomFree(r, s.day, s.time)) continue;
      const int cap = in_.maxPerDay[in_.roomId(r)];
      if (cap < (1 << 20)) {
        int n = static_cast<int>(st_.members(in_.roomId(r), s.day).size());
        for (int32_t x : st_.members(in_.roomId(r), s.day))
          if (x == c) --n;
        if (n + 1 > cap) continue;
      }
      Placement cand{static_cast<int8_t>(s.day), static_cast<int16_t>(s.time), s.parity, r};
      offer(partial + kTravelPrice * travelViolations(c, s.day, s.time, s.parity, r) +
                (extra_ ? extra_->delta(c, st_.placementOf(c), cand) : 0.0), cand);
    }
  }
  return !topK_.empty();
}

// ---- acceptance -----------------------------------------------------------------------------------

void Worker::refillHistory(double c) {
  history_.assign(std::max(1, opt_.lahcLength), c);
  dlasMax_ = c;
  dlasMaxCount_ = static_cast<int64_t>(history_.size());
  schcBound_ = c;
  schcCount_ = 0;
}

void Worker::replaceHistory(size_t idx, double value) {
  const double old = history_[idx];
  history_[idx] = value;
  if (value > dlasMax_) {
    dlasMax_ = value;
    dlasMaxCount_ = 1;
    return;
  }
  if (value == dlasMax_) {
    if (old != dlasMax_) ++dlasMaxCount_;
    return;
  }
  if (old == dlasMax_ && --dlasMaxCount_ == 0) {
    dlasMax_ = history_[0];
    dlasMaxCount_ = 0;
    for (double v : history_) {
      if (v > dlasMax_) {
        dlasMax_ = v;
        dlasMaxCount_ = 1;
      } else if (v == dlasMax_) {
        ++dlasMaxCount_;
      }
    }
  }
}

bool Worker::acceptTest(double candidate, double cur) {
  if (opt_.engine == "hc") return candidate <= cur;

  if (opt_.engine == "gd" || opt_.engine == "rrt") {
    // Hard part first: a candidate that changes the hard key is judged on it alone.
    const double hc = st_.hard() + 8.0 * st_.unplaced();
    if (hc < hardBefore_ - 1e-9) return true;
    if (hc > hardBefore_ + 1e-9) return false;
    if (hc > 0) return candidate <= cur;
    if (opt_.engine == "gd") {
      if (!gdStarted_) {
        gdStarted_ = true;
        gdL0_ = (1.0 + opt_.gdUp) * cur;
        gdP0_ = progress_;
      }
      const double span = std::max(1e-9, 1.0 - gdP0_);
      const double level = gdL0_ * std::max(0.0, 1.0 - (progress_ - gdP0_) / span);
      return candidate <= cur || candidate <= level;
    }
    rrtRecord_ = std::min(rrtRecord_, cur);
    const bool ok = candidate <= cur ||
                    candidate <= rrtRecord_ * (1.0 + opt_.rrtDeviation * (1.0 - progress_));
    if (ok) rrtRecord_ = std::min(rrtRecord_, candidate);
    return ok;
  }

  if (opt_.engine == "sa") {
    if (candidate <= cur) return true;
    if (temperature_ <= 0) return false;
    return rng_.unit() < std::exp(-(candidate - cur) / temperature_);
  }

  if (opt_.engine == "schc") {
    // Step counting hill climbing: one bound, held for a counted number of steps.
    const bool ok = candidate <= schcBound_ || candidate <= cur;
    if (++schcCount_ >= opt_.schcCounter) {
      schcBound_ = cur;
      schcCount_ = 0;
    }
    return ok;
  }

  const size_t L = history_.size();
  const size_t idx = static_cast<size_t>(candidates_ % L);

  if (opt_.engine == "dlas") {
    // Diversified late acceptance (Namazi et al.): the bar is the *maximum* of the history rather
    // than one cell of it, and a cell is replaced only when the candidate is above it, or below it
    // and below the current cost.  That replacement rule is what keeps the history from filling
    // with copies of one value, which is the failure mode the method was designed against.
    const bool ok = candidate < dlasMax_ || candidate <= cur;
    const double newCurrent = ok ? candidate : cur;
    if (newCurrent > history_[idx] || (newCurrent < history_[idx] && newCurrent < cur)) {
      replaceHistory(idx, newCurrent);
    }
    return ok;
  }

  // Late acceptance hill climbing.
  const bool ok = candidate <= history_[idx] || candidate <= cur;
  if (ok) {
    if (opt_.lahcCanonical) history_[idx] = candidate;
    else if (candidate < history_[idx]) history_[idx] = candidate;
  } else if (opt_.lahcCanonical) {
    history_[idx] = cur;
  }
  return ok;
}

// ---- targeting ---------------------------------------------------------------------------------

void Worker::refreshLists() {
  hot_.clear();
  warm_.clear();
  if (opt_.rescueRuin > 0) {
    unplacedList_.clear();
    if (st_.unplaced() > 0)
      for (int32_t c : in_.movable)
        if (!st_.placementOf(c).placed()) unplacedList_.push_back(c);
  }
  const int nE = in_.nEntities();
  for (int e = 0; e < nE; ++e) {
    for (int d = 1; d <= in_.nDays; ++d) {
      const BucketStat& s = st_.stat(e, d);
      if (s.size == 0) continue;
      if (s.conflicts || s.travel || s.overflow) {
        for (int32_t c : st_.members(e, d))
          if (in_.classes[c].movable) hot_.push_back(c);
      } else if (s.winNum || s.winDen || s.mixNum || s.mixDen) {
        for (int32_t c : st_.members(e, d))
          if (in_.classes[c].movable) warm_.push_back(c);
      }
    }
  }
}

int Worker::pick() {
  const std::vector<int32_t>& list = (st_.hard() > 0) ? hot_ : warm_;
  if (!list.empty() && rng_.coin(opt_.hotShare))
    return list[rng_.below(static_cast<uint32_t>(list.size()))];
  return in_.movable[rng_.below(static_cast<uint32_t>(in_.movable.size()))];
}

// ---- operators ----------------------------------------------------------------------------------

bool Worker::opMove() {
  const int c = pick();
  const ClassSpec& cs = in_.classes[c];
  if (cs.slots.empty()) return false;
  const Slot& s = cs.slots[rng_.below(static_cast<uint32_t>(cs.slots.size()))];
  const int room = cs.rooms.empty()
                       ? -1
                       : cs.rooms[rng_.below(static_cast<uint32_t>(cs.rooms.size()))];
  if (!st_.placementAllowed(c, s.day, s.time, s.parity, room)) return false;
  Placement p{static_cast<int8_t>(s.day), static_cast<int16_t>(s.time), s.parity, room};
  if (p == st_.placementOf(c)) return false;
  doPlace(c, p);
  return true;
}

bool Worker::opSwap() {
  const int i = pick();
  const ClassSpec& ci = in_.classes[i];
  if (ci.slots.empty() || ci.rooms.empty()) return false;
  const Slot& s = ci.slots[rng_.below(static_cast<uint32_t>(ci.slots.size()))];
  const int room = ci.rooms[rng_.below(static_cast<uint32_t>(ci.rooms.size()))];

  // Whoever is in the way, rather than a randomly drawn second class: at high density a random
  // pair almost never has compatible domains.
  int j = -1;
  for (int32_t m : st_.members(in_.roomId(room), s.day)) {
    if (m == i) continue;
    const Placement& pm = st_.placementOf(m);
    if (pm.time == s.time && weeksOverlap(pm.parity, s.parity) && in_.classes[m].movable) {
      j = m;
      break;
    }
  }

  const Placement pi = st_.placementOf(i);
  Placement target{static_cast<int8_t>(s.day), static_cast<int16_t>(s.time), s.parity, room};
  if (j < 0) {
    if (!st_.placementAllowed(i, s.day, s.time, s.parity, room)) return false;
    if (target == pi) return false;
    doPlace(i, target);
    return true;
  }
  if (!pi.placed()) return false;
  // The partner must be able to take i's placement.
  const ClassSpec& cj = in_.classes[j];
  bool ok = false;
  for (const Slot& t : cj.slots)
    if (t.day == pi.day && t.time == pi.time && t.parity == pi.parity) {
      ok = true;
      break;
    }
  if (!ok) return false;
  if (pi.room >= 0 && std::find(cj.rooms.begin(), cj.rooms.end(), pi.room) == cj.rooms.end())
    return false;
  doPlace(i, target);
  doPlace(j, pi);
  scratchInt_ = {i, j};
  st_.flush();
  if (!st_.allLegal(scratchInt_)) return false;
  return true;
}

bool Worker::opChain() {
  const int i = pick();
  const ClassSpec& ci = in_.classes[i];
  if (ci.slots.empty()) return false;
  const Slot& s = ci.slots[rng_.below(static_cast<uint32_t>(ci.slots.size()))];
  const int room = ci.rooms.empty()
                       ? -1
                       : ci.rooms[rng_.below(static_cast<uint32_t>(ci.rooms.size()))];
  if (!st_.placementAllowed(i, s.day, s.time, s.parity, room)) return false;
  doPlace(i, Placement{static_cast<int8_t>(s.day), static_cast<int16_t>(s.time), s.parity, room});
  st_.flush();

  int last = i;
  for (int d = 0; d < opt_.chainDepth; ++d) {
    const Placement pl = st_.placementOf(last);
    if (!pl.placed()) break;
    const Mask ml = in_.maskOf(pl.time, st_.durationIdx(last));
    int victim = -1;
    ents_ = in_.classes[last].staticEntities;
    if (pl.room >= 0) ents_.push_back(in_.roomId(pl.room));
    for (int32_t e : ents_) {
      if (in_.isAbstractEntity(e)) continue;
      for (int32_t m : st_.members(e, pl.day)) {
        if (m == last || !in_.classes[m].movable) continue;
        const Placement& pm = st_.placementOf(m);
        if (!weeksOverlap(pl.parity, pm.parity)) continue;
        if (ml.intersects(in_.maskOf(pm.time, st_.durationIdx(m)))) {
          victim = m;
          break;
        }
      }
      if (victim >= 0) break;
    }
    if (victim < 0) break;

    // The displaced class goes where *it* would choose, not into the slot just vacated.  That is
    // what lets the operator reach rearrangements every intermediate state of which is worse than
    // both ends.
    const Placement was = st_.placementOf(victim);
    st_.unplace(victim);
    st_.flush();
    Placement target;
    const bool ok = scanBest(victim, false, target) || scanBest(victim, true, target);
    st_.place(victim, was);
    st_.flush();
    if (!ok || target == was) break;
    doPlace(victim, target);
    st_.flush();
    last = victim;
  }
  return true;
}

bool Worker::opKempe() {
  const int i = pick();
  const ClassSpec& ci = in_.classes[i];
  if (ci.slots.empty()) return false;
  const Placement pi = st_.placementOf(i);
  if (!pi.placed()) return false;
  const Slot& s = ci.slots[rng_.below(static_cast<uint32_t>(ci.slots.size()))];
  if (s.day == pi.day && s.time == pi.time && s.parity == pi.parity) return false;

  // The alternating set: everything that blocks a member between the source and the target slot.
  std::vector<int> set{i};
  std::vector<int> toSlot{1};  // 1 = move to target, 0 = move to source
  for (size_t head = 0; head < set.size() && set.size() < 12; ++head) {
    const int c = set[head];
    const int dir = toSlot[head];
    const int day = dir ? s.day : pi.day;
    const int time = dir ? s.time : pi.time;
    const Parity par = dir ? s.parity : pi.parity;
    const Mask& mu = in_.maskOf(time, st_.durationIdx(c));
    for (int32_t e : in_.classes[c].staticEntities) {
      if (in_.isAbstractEntity(e)) continue;
      for (int32_t m : st_.members(e, day)) {
        if (!in_.classes[m].movable) continue;
        if (std::find(set.begin(), set.end(), m) != set.end()) continue;
        const Placement& pm = st_.placementOf(m);
        if (!weeksOverlap(par, pm.parity)) continue;
        if (!mu.intersects(in_.maskOf(pm.time, st_.durationIdx(m)))) continue;
        set.push_back(m);
        toSlot.push_back(1 - dir);
        if (set.size() >= 12) break;
      }
      if (set.size() >= 12) break;
    }
  }
  if (set.size() < 2) return false;

  for (size_t k = 0; k < set.size(); ++k) {
    const int c = set[k];
    const Placement& pc = st_.placementOf(c);
    const int day = toSlot[k] ? s.day : pi.day;
    const int time = toSlot[k] ? s.time : pi.time;
    const Parity par = toSlot[k] ? s.parity : pi.parity;
    bool ok = false;
    for (const Slot& t : in_.classes[c].slots)
      if (t.day == day && t.time == time && t.parity == par) {
        ok = true;
        break;
      }
    if (!ok) return false;
    if (!st_.placementAllowed(c, day, time, par, pc.room)) return false;
    doPlace(c, Placement{static_cast<int8_t>(day), static_cast<int16_t>(time), par, pc.room});
  }
  st_.flush();
  scratchInt_.assign(set.begin(), set.end());
  return st_.allLegal(scratchInt_);
}

int Worker::selectVictims(int selector, int k, std::vector<int>& out) {
  out.clear();
  if (k <= 0) return 0;
  switch (selector) {
    case 0: {  // uniform
      for (int i = 0; i < k; ++i)
        out.push_back(in_.movable[rng_.below(static_cast<uint32_t>(in_.movable.size()))]);
      break;
    }
    case 1: {  // Shaw-style relatedness: a seed and everything sharing an entity with it
      const int seed = pick();
      out.push_back(seed);
      for (int32_t e : in_.classes[seed].staticEntities) {
        if (in_.isAbstractEntity(e)) continue;
        for (int d = 1; d <= in_.nDays; ++d)
          for (int32_t m : st_.members(e, d))
            if (in_.classes[m].movable) out.push_back(m);
      }
      break;
    }
    case 2: {  // one (entity, day) bucket
      const int seed = pick();
      const Placement& p = st_.placementOf(seed);
      if (!p.placed()) return 0;
      const std::vector<int32_t>& ents = in_.classes[seed].staticEntities;
      if (ents.empty()) return 0;
      const int e = ents[rng_.below(static_cast<uint32_t>(ents.size()))];
      for (int32_t m : st_.members(e, p.day))
        if (in_.classes[m].movable) out.push_back(m);
      break;
    }
    case 3: {  // one community of the conflict graph
      if (!clusterMembers_ || clusterMembers_->empty()) return 0;
      const size_t ci = rng_.below(static_cast<uint32_t>(clusterMembers_->size()));
      for (int32_t m : (*clusterMembers_)[ci])
        if (in_.classes[m].movable) out.push_back(m);
      break;
    }
    case 5: {  // day closure: an entity-day with a window and its participants' classes that day
      const int seed = warm_.empty() ? pick() : warm_[rng_.below(static_cast<uint32_t>(warm_.size()))];
      const Placement& p = st_.placementOf(seed);
      if (!p.placed()) return 0;
      std::vector<int32_t> ents;
      for (int32_t e : in_.classes[seed].staticEntities)
        if (!in_.isAbstractEntity(e)) ents.push_back(e);
      if (ents.empty()) return 0;
      const int e = ents[rng_.below(static_cast<uint32_t>(ents.size()))];
      testEntity_ = e;
      testDay_ = p.day;
      std::vector<int32_t> own, others;
      for (int32_t m : st_.members(e, p.day))
        if (in_.classes[m].movable) own.push_back(m);
      for (int32_t m : st_.members(e, p.day))
        for (int32_t f : in_.classes[m].staticEntities) {
          if (f == e || in_.isAbstractEntity(f)) continue;
          for (int32_t x : st_.members(f, p.day))
            if (in_.classes[x].movable) others.push_back(x);
        }
      std::sort(own.begin(), own.end());
      own.erase(std::unique(own.begin(), own.end()), own.end());
      std::sort(others.begin(), others.end());
      others.erase(std::unique(others.begin(), others.end()), others.end());
      for (size_t i = others.size(); i > 1; --i) std::swap(others[i - 1], others[rng_.below(static_cast<uint32_t>(i))]);
      out = own;
      for (int32_t x : others) {
        if (static_cast<int>(out.size()) >= k) break;
        if (!std::binary_search(own.begin(), own.end(), x)) out.push_back(x);
      }
      if (static_cast<int>(out.size()) > k) out.resize(k);
      return static_cast<int>(out.size());
    }
    case 6: {  // two-day closure: an entity-day with a window, another day of the same entity, and the
               // classes the other participants have on those two days -- lets classes change day
      const int seed = warm_.empty() ? pick() : warm_[rng_.below(static_cast<uint32_t>(warm_.size()))];
      const Placement& p = st_.placementOf(seed);
      if (!p.placed()) return 0;
      std::vector<int32_t> ents;
      for (int32_t e : in_.classes[seed].staticEntities)
        if (!in_.isAbstractEntity(e)) ents.push_back(e);
      if (ents.empty()) return 0;
      const int e = ents[rng_.below(static_cast<uint32_t>(ents.size()))];
      std::vector<int> days;
      for (int d = 1; d <= in_.nDays; ++d)
        if (d != p.day && !st_.members(e, d).empty()) days.push_back(d);
      const int d2 = days.empty() ? p.day : days[rng_.below(static_cast<uint32_t>(days.size()))];
      testEntity_ = e;
      testDay_ = p.day;
      testDay2_ = d2;
      std::vector<int32_t> own, others;
      for (int dd : {static_cast<int>(p.day), d2}) {
        for (int32_t m : st_.members(e, dd))
          if (in_.classes[m].movable) own.push_back(m);
        for (int32_t m : st_.members(e, dd))
          for (int32_t f : in_.classes[m].staticEntities) {
            if (f == e || in_.isAbstractEntity(f)) continue;
            for (int32_t x : st_.members(f, dd))
              if (in_.classes[x].movable) others.push_back(x);
          }
        if (d2 == p.day) break;
      }
      std::sort(own.begin(), own.end());
      own.erase(std::unique(own.begin(), own.end()), own.end());
      std::sort(others.begin(), others.end());
      others.erase(std::unique(others.begin(), others.end()), others.end());
      for (size_t i = others.size(); i > 1; --i) std::swap(others[i - 1], others[rng_.below(static_cast<uint32_t>(i))]);
      if (static_cast<int>(own.size()) > k) {
        for (size_t i = own.size(); i > 1; --i) std::swap(own[i - 1], own[rng_.below(static_cast<uint32_t>(i))]);
        own.resize(k);
      }
      out = own;
      std::sort(own.begin(), own.end());
      for (int32_t x : others) {
        if (static_cast<int>(out.size()) >= k) break;
        if (!std::binary_search(own.begin(), own.end(), x)) out.push_back(x);
      }
      return static_cast<int>(out.size());
    }
    default: {  // the buckets with the largest window cost
      const int seed = warm_.empty() ? pick() : warm_[rng_.below(static_cast<uint32_t>(warm_.size()))];
      const Placement& p = st_.placementOf(seed);
      if (!p.placed()) return 0;
      for (int32_t e : in_.classes[seed].staticEntities) {
        if (in_.isAbstractEntity(e)) continue;
        const BucketStat& s = st_.stat(e, p.day);
        if (s.winNum || s.winDen)
          for (int32_t m : st_.members(e, p.day))
            if (in_.classes[m].movable) out.push_back(m);
      }
      break;
    }
  }
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
  // Truncate by shuffling, so a bucket or a community larger than k is sampled, not removed whole.
  if (static_cast<int>(out.size()) > k) {
    for (size_t i = out.size(); i > 1; --i) std::swap(out[i - 1], out[rng_.below(static_cast<uint32_t>(i))]);
    out.resize(k);
  }
  return static_cast<int>(out.size());
}

bool Worker::recreate(std::vector<int>& victims) {
  for (size_t i = victims.size(); i > 1; --i)
    std::swap(victims[i - 1], victims[rng_.below(static_cast<uint32_t>(i))]);
  auto options = [&](int a) {
    const ClassSpec& ca = in_.classes[a];
    return ca.slots.size() * std::max<size_t>(1, ca.rooms.size());
  };
  if (opt_.recreateOrder == 1) {
    std::stable_sort(victims.begin(), victims.end(), [&](int a, int b) { return options(a) < options(b); });
  } else if (opt_.recreateOrder == 2) {
    std::stable_sort(victims.begin(), victims.end(), [&](int a, int b) {
      return in_.classes[a].staticEntities.size() > in_.classes[b].staticEntities.size();
    });
  } else if (opt_.recreateOrder == 3) {
    std::stable_sort(victims.begin(), victims.end(), [&](int a, int b) {
      const size_t ea = in_.classes[a].staticEntities.size(), eb = in_.classes[b].staticEntities.size();
      if (ea != eb) return ea > eb;
      return options(a) < options(b);
    });
  }
  auto regretOf = [&](int v) {
    Placement q;
    double b, s2;
    if (!scanTop2(v, false, q, b, s2) && !scanTop2(v, true, q, b, s2)) return 1e301;   // nowhere: first
    return s2 - b;   // 1e300 - b when the class has a single slot: also early
  };
  if (opt_.recreateOrder == 4) {
    std::vector<std::pair<double, int>> rg;
    for (int v : victims) rg.push_back({-regretOf(v), v});
    std::stable_sort(rg.begin(), rg.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (size_t i = 0; i < rg.size(); ++i) victims[i] = rg[i].second;
  }
  auto wasUnplaced = [&](int v) {
    for (size_t i = journal_.size(); i-- > 0;)
      if (journal_[i].first == v) return !journal_[i].second.placed();
    return false;
  };
  if (opt_.rescueFirst)
    std::stable_partition(victims.begin(), victims.end(), [&](int v) { return wasUnplaced(v); });
  if (opt_.recreateOrder == 5) {
    // dynamic regret: choose the next victim among the remaining ones after every insertion
    std::vector<int> rest = victims, done;
    while (!rest.empty()) {
      size_t bi = 0;
      double br = -1e302;
      for (size_t i = 0; i < rest.size(); ++i) {
        const double r = (opt_.rescueFirst && wasUnplaced(rest[i])) ? 1e303 : regretOf(rest[i]);
        if (r > br) { br = r; bi = i; }
      }
      const int v = rest[bi];
      rest.erase(rest.begin() + static_cast<long>(bi));
      done.push_back(v);
      Placement q;
      if (scanBest(v, false, q) || scanBest(v, true, q)) {
        st_.place(v, q);
        st_.flush();
      } else {
        for (size_t i = journal_.size(); i-- > 0;)
          if (journal_[i].first == v) { st_.place(v, journal_[i].second); st_.flush(); break; }
      }
    }
    victims = done;
  }
  Placement p;
  for (int v : victims) {
    if (opt_.recreateOrder == 5) break;   // already inserted
    if (scanBest(v, false, p) || scanBest(v, true, p)) {
      st_.place(v, p);
      st_.flush();
    } else {
      // Restore it where it was rather than leaving it out: a ruin that drops a class looks like an
      // improvement to any objective that does not count what is missing.
      for (size_t i = journal_.size(); i-- > 0;)
        if (journal_[i].first == v) {
          st_.place(v, journal_[i].second);
          st_.flush();
          break;
        }
    }
  }
  if (opt_.recreatePolish) {
    // one more greedy pass: each victim is lifted and re-inserted where it now fits best
    for (int v : victims) {
      const Placement was = st_.placementOf(v);
      if (!was.placed()) continue;
      st_.unplace(v);
      st_.flush();
      if (!(scanBest(v, false, p) || scanBest(v, true, p)) ||
          scoreCandidate(v, p.day, p.time, p.parity, p.room) >= scoreCandidate(v, was.day, was.time, was.parity, was.room))
        p = was;   // the scan samples rooms, so it may miss the current place; move only if better
      st_.place(v, p);
      st_.flush();
    }
  }
  return true;
}

bool Worker::opRuin() {
  // With ruinShrink > 0 the upper end of the ruin size falls with the spent budget fraction p:
  // lnsMin + (lnsMax - lnsMin) (1 - p)^ruinShrink -- large perturbations early, cheap precise ones late.
  int hi = opt_.lnsMax;
  if (opt_.ruinShrink > 0)
    hi = opt_.lnsMin + static_cast<int>(std::lround((opt_.lnsMax - opt_.lnsMin) *
                                                     std::pow(std::max(0.0, 1.0 - progress_), opt_.ruinShrink)));
  const int k = opt_.lnsMin + static_cast<int>(rng_.below(
                                  static_cast<uint32_t>(std::max(1, hi - opt_.lnsMin + 1))));
  lastSelector_ = -1;
  // Five selectors with the community partition, the other four without it.  Selector 3 is the
  // community one; without a partition it is skipped rather than drawn and left empty.
  static const int kNoCommunity[4] = {0, 1, 2, 4};
  static const int kNoCommunityClosure[5] = {0, 1, 2, 4, 5};
  if (opt_.rescueRuin > 0 && st_.unplaced() > 0 && rng_.unit() < opt_.rescueRuin) {
    // rescue ruin: an unplaced class together with the classes its participants have on one day of its
    // domain, so that a day held at its cap (or full at the class's times) is opened for it
    std::vector<int32_t> cand;
    for (int32_t c : unplacedList_)
      if (!st_.placementOf(c).placed()) cand.push_back(c);
    if (!cand.empty()) {
      const int u = cand[rng_.below(static_cast<uint32_t>(cand.size()))];
      const ClassSpec& cu = in_.classes[u];
      if (!cu.slots.empty()) {
        const int d = cu.slots[rng_.below(static_cast<uint32_t>(cu.slots.size()))].day;
        std::vector<int32_t> others;
        for (int32_t f : cu.staticEntities) {
          if (in_.isAbstractEntity(f)) continue;
          for (int32_t x : st_.members(f, d))
            if (in_.classes[x].movable) others.push_back(x);
        }
        std::sort(others.begin(), others.end());
        others.erase(std::unique(others.begin(), others.end()), others.end());
        for (size_t i = others.size(); i > 1; --i) std::swap(others[i - 1], others[rng_.below(static_cast<uint32_t>(i))]);
        lastSelector_ = kSelRescue;
        victims_.assign(1, u);
        for (int32_t x : others) {
          if (static_cast<int>(victims_.size()) >= std::max(k, 2)) break;
          victims_.push_back(x);
        }
        for (int v : victims_) {
          journal_.push_back({v, st_.placementOf(v)});
          st_.unplace(v);
        }
        st_.flush();
        recreate(victims_);
        return st_.allLegal(victims_);
      }
    }
  }
  if (opt_.twoDayShare > 0 && rng_.unit() < opt_.twoDayShare) {
    lastSelector_ = kSelTwoDayClosure;
    if (selectVictims(6, k, victims_) == 0) return false;
    for (int v : victims_) {
      journal_.push_back({v, st_.placementOf(v)});
      st_.unplace(v);
    }
    st_.flush();
    recreate(victims_);
    return st_.allLegal(victims_);
  }
  const int selector = opt_.ruinSelector >= 0 ? opt_.ruinSelector
                       : (opt_.closureShare > 0 && rng_.unit() < opt_.closureShare) ? 5
                       : opt_.closureShare > 0 ? (clusterMembers_ ? static_cast<int>(rng_.below(5))
                                                                  : kNoCommunity[rng_.below(4)])
                       : opt_.ruinDayClosure ? (clusterMembers_ ? static_cast<int>(rng_.below(6))
                                                                : kNoCommunityClosure[rng_.below(5)])
                       : clusterMembers_     ? static_cast<int>(rng_.below(5))
                                             : kNoCommunity[rng_.below(4)];
  lastSelector_ = selector;
  if (selectVictims(selector, k, victims_) == 0) return false;
  for (int v : victims_) {
    journal_.push_back({v, st_.placementOf(v)});
    st_.unplace(v);
  }
  st_.flush();
  recreate(victims_);
  return st_.allLegal(victims_);
}

bool Worker::opRepack() {
  if (selectVictims(opt_.repackSelector, 16, victims_) == 0) return false;
  for (int v : victims_) {
    journal_.push_back({v, st_.placementOf(v)});
    st_.unplace(v);
  }
  st_.flush();
  recreate(victims_);
  refinePairs(victims_, 1);
  return st_.allLegal(victims_);
}

void Worker::refinePairs(const std::vector<int>& members, int rounds) {
  // The relaxation the permutation operator solves ignores the residual coupling among its
  // members; this repairs it under the true objective.  It is O(k^2) evaluations per round, so the
  // number of pairs examined is capped: past a few dozen the marginal repair is not worth the
  // draws it takes from the rest of the portfolio.
  int budget = 48;
  for (int r = 0; r < rounds && budget > 0; ++r) {
    bool changed = false;
    for (size_t a = 0; a < members.size() && budget > 0; ++a)
      for (size_t b = a + 1; b < members.size() && budget > 0; ++b) {
        --budget;
        const int x = members[a], y = members[b];
        const Placement px = st_.placementOf(x), py = st_.placementOf(y);
        if (!px.placed() || !py.placed()) continue;
        // Is the exchange admissible for both?
        auto admits = [&](int c, const Placement& p) {
          const ClassSpec& cs = in_.classes[c];
          bool slotOk = false;
          for (const Slot& s : cs.slots)
            if (s.day == p.day && s.time == p.time && s.parity == p.parity) {
              slotOk = true;
              break;
            }
          if (!slotOk) return false;
          if (p.room < 0) return cs.rooms.empty();
          return std::find(cs.rooms.begin(), cs.rooms.end(), p.room) != cs.rooms.end();
        };
        if (!admits(x, py) || !admits(y, px)) continue;
        const double before = st_.surrogate();
        st_.place(x, py);
        st_.place(y, px);
        st_.flush();
        // The exchange leaves the multiset of occupied placements alone, so it cannot create a
        // room clash -- but it moves two classes with different participants between days, and the
        // per-(entity, day) load cap is a property of a *set* of placements.  Two placements that
        // were each legal can be illegal after the exchange, so the cap is re-tested here.  Leaving
        // this out is how an operator that only ever swaps can still produce a schedule the
        // independent validator rejects.
        const std::vector<int> exchanged{x, y};
        if (st_.surrogate() < before - 1e-9 && st_.allLegal(exchanged)) {
          journal_.push_back({x, px});
          journal_.push_back({y, py});
          changed = true;
        } else {
          st_.place(x, px);
          st_.place(y, py);
          st_.flush();
        }
      }
    if (!changed) break;
  }
}

bool Worker::opKopt() {
  const int k = std::max(2, opt_.koptK);
  const int selector = (clusterMembers_ && rng_.coin(0.35)) ? 3 : 4;
  if (selectVictims(selector, k, victims_) < 2) return false;
  const int m = static_cast<int>(victims_.size());

  std::vector<Placement> slotsHeld;
  for (int v : victims_) {
    const Placement& p = st_.placementOf(v);
    if (!p.placed()) return false;
    slotsHeld.push_back(p);
  }
  for (int i = 0; i < opt_.koptExtra; ++i) {
    const int v = victims_[rng_.below(static_cast<uint32_t>(m))];
    const ClassSpec& cs = in_.classes[v];
    if (cs.slots.empty()) continue;
    const Slot& s = cs.slots[rng_.below(static_cast<uint32_t>(cs.slots.size()))];
    const int r = cs.rooms.empty() ? -1 : cs.rooms[rng_.below(static_cast<uint32_t>(cs.rooms.size()))];
    slotsHeld.push_back(Placement{static_cast<int8_t>(s.day), static_cast<int16_t>(s.time), s.parity, r});
  }

  for (int v : victims_) {
    journal_.push_back({v, st_.placementOf(v)});
    st_.unplace(v);
  }
  st_.flush();

  const int q = static_cast<int>(slotsHeld.size());
  const int n = std::max(m, q);
  const double kInf = 1e18;
  std::vector<double> cmat(static_cast<size_t>(n) * n, 0.0);
  for (int r = 0; r < n; ++r)
    for (int col = 0; col < n; ++col) {
      if (r >= m || col >= q) {
        cmat[static_cast<size_t>(r) * n + col] = 0.0;  // dummy row or column
        continue;
      }
      const int c = victims_[r];
      const Placement& p = slotsHeld[col];
      const ClassSpec& cs = in_.classes[c];
      bool slotOk = false;
      for (const Slot& s : cs.slots)
        if (s.day == p.day && s.time == p.time && s.parity == p.parity) {
          slotOk = true;
          break;
        }
      bool roomOk = (p.room < 0) ? cs.rooms.empty()
                                 : std::find(cs.rooms.begin(), cs.rooms.end(), p.room) != cs.rooms.end();
      if (!slotOk || !roomOk || !st_.placementAllowed(c, p.day, p.time, p.parity, p.room)) {
        cmat[static_cast<size_t>(r) * n + col] = kInf;
        continue;
      }
      cmat[static_cast<size_t>(r) * n + col] = scoreCandidate(c, p.day, p.time, p.parity, p.room);
    }

  std::vector<int> assign;
  hungarian(cmat, n, assign);

  // Row r holds placement slotsHeld[r], so the assignment is the identity exactly when every row
  // is sent back to its own column.
  bool identity = true, feasible = true;
  for (int r = 0; r < m; ++r) {
    const int col = assign[r];
    if (col < 0 || col >= q || cmat[static_cast<size_t>(r) * n + col] >= kInf) {
      feasible = false;
      break;
    }
    if (col != r) identity = false;
  }
  if (!feasible) return false;
  // The relaxation very often returns everybody to where they were.  Putting them back is a
  // candidate that costs exactly zero and is therefore always accepted, which is a pure waste of
  // the budget: before this check the operator's acceptance rate was 99.96% and its improvement
  // rate 0.8%.
  if (identity && opt_.koptIdentityCheck) return false;

  for (int r = 0; r < m; ++r) st_.place(victims_[r], slotsHeld[assign[r]]);
  st_.flush();
  if (!st_.allLegal(victims_)) return false;
  refinePairs(victims_, 3);
  return true;
}

bool Worker::opDayFix() {
  // An exhaustive re-pack of one (entity, day): lift that day's classes out and try every
  // arrangement of them within the day.  The operator most directly matched to the residual.
  if (selectVictims(2, 6, victims_) < 2) return false;
  std::vector<Placement> held;
  for (int v : victims_) {
    const Placement& p = st_.placementOf(v);
    if (!p.placed()) return false;
    held.push_back(p);
    journal_.push_back({v, p});
  }
  const int m = static_cast<int>(victims_.size());
  std::vector<int> perm(m);
  for (int i = 0; i < m; ++i) perm[i] = i;
  double best = st_.surrogate();
  std::vector<int> bestPerm = perm;
  int tried = 0;
  do {
    if (++tried > 720) break;
    bool ok = true;
    for (int i = 0; i < m && ok; ++i) {
      const ClassSpec& cs = in_.classes[victims_[i]];
      const Placement& p = held[perm[i]];
      bool slotOk = false;
      for (const Slot& s : cs.slots)
        if (s.day == p.day && s.time == p.time && s.parity == p.parity) {
          slotOk = true;
          break;
        }
      bool roomOk = (p.room < 0) ? cs.rooms.empty()
                                 : std::find(cs.rooms.begin(), cs.rooms.end(), p.room) != cs.rooms.end();
      ok = slotOk && roomOk;
    }
    if (!ok) continue;
    for (int i = 0; i < m; ++i) st_.place(victims_[i], held[perm[i]]);
    st_.flush();
    if (st_.surrogate() < best - 1e-9) {
      best = st_.surrogate();
      bestPerm = perm;
    }
  } while (std::next_permutation(perm.begin(), perm.end()));
  for (int i = 0; i < m; ++i) st_.place(victims_[i], held[bestPerm[i]]);
  st_.flush();
  return st_.allLegal(victims_);
}

bool Worker::opWinFix() {
  // Read the idle bell starts off a cached occupancy mask and pull a class from the far side of one
  // into it: the only move family that closes a gap by construction rather than by luck.
  if (warm_.empty()) return false;
  const int seed = warm_[rng_.below(static_cast<uint32_t>(warm_.size()))];
  const Placement& p = st_.placementOf(seed);
  if (!p.placed()) return false;
  for (int32_t e : in_.classes[seed].staticEntities) {
    if (in_.isAbstractEntity(e)) continue;
    const BucketStat& s = st_.stat(e, p.day);
    for (int w = 1; w <= 2; ++w) {
      const Mask& occ = (w == 1) ? s.occNum : s.occDen;
      const Mask idle = occ.span().andNot(occ).operator&(in_.bells);
      if (idle.empty()) continue;
      const int tick = idle.lowest();
      const int minute = in_.ticks[tick];
      int targetTime = -1;
      for (size_t t = 0; t < in_.times.size(); ++t)
        if (in_.times[t].startMinute == minute) {
          targetTime = static_cast<int>(t);
          break;
        }
      if (targetTime < 0) continue;
      // Pull the last class of the day that is taught in week w into the gap of week w, at a slot
      // that is itself taught in week w.  Both week conditions matter: without them a class of the
      // other week could already sit at the "gap" time, and the operator would return the
      // unchanged schedule -- a proposal that move never makes.
      int mover = -1, latest = -1;
      for (int32_t m : st_.members(e, p.day)) {
        if (!in_.classes[m].movable) continue;
        const Placement& pm = st_.placementOf(m);
        if (!inWeek(pm.parity, w)) continue;
        if (in_.times[pm.time].startMinute > latest) {
          latest = in_.times[pm.time].startMinute;
          mover = m;
        }
      }
      if (mover < 0) continue;
      const ClassSpec& cs = in_.classes[mover];
      const Placement current = st_.placementOf(mover);
      for (const Slot& t : cs.slots) {
        if (t.day != p.day || t.time != targetTime || !inWeek(t.parity, w)) continue;
        const Placement target{static_cast<int8_t>(t.day), static_cast<int16_t>(t.time), t.parity,
                               current.room};
        if (target == current) continue;   // never propose the identity
        if (!st_.placementAllowed(mover, t.day, t.time, t.parity, current.room)) continue;
        doPlace(mover, target);
        return true;
      }
    }
  }
  return false;
}

// ---- block shift (E14) ----------------------------------------------------------------------------

bool Worker::opShift() {
  if (warm_.empty() && hot_.empty()) return false;
  const std::vector<int32_t>& src = warm_.empty() ? hot_ : warm_;
  const int seed = src[rng_.below(static_cast<uint32_t>(src.size()))];
  const Placement& p0 = st_.placementOf(seed);
  if (!p0.placed()) return false;
  const int day = p0.day;
  // an entity of the seed (with shiftPick: one whose day has an idle period)
  std::vector<int32_t> ents;
  for (int32_t e : in_.classes[seed].staticEntities) {
    if (in_.isAbstractEntity(e)) continue;
    if (opt_.shiftPickWindowed) {
      const BucketStat& bs = st_.stat(e, day);
      if (!(bs.winNum || bs.winDen)) continue;
    }
    ents.push_back(e);
  }
  if (ents.empty()) return false;
  const int e = ents[rng_.below(static_cast<uint32_t>(ents.size()))];
  const BucketStat& s = st_.stat(e, day);
  const int w0 = 1 + static_cast<int>(rng_.below(2));
  int w = -1, gapMinute = -1, gapBells = 1;
  for (int k = 0; k < 2 && w < 0; ++k) {
    const int ww = k == 0 ? w0 : 3 - w0;
    const Mask& occ = (ww == 1) ? s.occNum : s.occDen;
    const Mask idle = occ.span().andNot(occ).operator&(in_.bells);
    if (idle.empty()) continue;
    std::vector<int> ticks;
    for (int t = 0; t < 128; ++t)
      if (idle.test(t)) ticks.push_back(t);
    if (ticks.empty()) continue;
    w = ww;
    const int gt = ticks[rng_.below(static_cast<uint32_t>(ticks.size()))];
    gapMinute = in_.ticks[gt];
    if (opt_.shiftFull) {
      // the idle bells of the same gap: walk both ways until an occupied tick
      gapBells = 0;
      for (int t = gt; t >= 0 && !occ.test(t); --t) gapBells += in_.bells.test(t) ? 1 : 0;
      for (int t = gt + 1; t < 128 && !occ.test(t); ++t) gapBells += in_.bells.test(t) ? 1 : 0;
      gapBells = std::max(1, std::min(gapBells, 4));
    }
  }
  if (w < 0) return false;
  bool pullLater = rng_.coin(0.5);   // true: the block after the gap moves earlier
  // members taught in week w, ordered by start
  std::vector<std::pair<int, int32_t>> mem;
  for (int32_t m : st_.members(e, day)) {
    const Placement& pm = st_.placementOf(m);
    if (!inWeek(pm.parity, w)) continue;
    mem.push_back({in_.times[pm.time].startMinute, m});
  }
  std::sort(mem.begin(), mem.end());
  if (opt_.shiftAnchor) {
    // move the side whose class next to the gap is movable: a fixed class anchors its side
    int after = -1, before = -1;
    for (auto& [stt, m] : mem) {
      if (stt >= gapMinute && after < 0) after = m;
      if (stt < gapMinute) before = m;
    }
    const bool afterOk = after >= 0 && in_.classes[after].movable;
    const bool beforeOk = before >= 0 && in_.classes[before].movable;
    if (afterOk != beforeOk) pullLater = afterOk;
  }
  // the contiguous block on the chosen side, nearest the gap first
  std::vector<int32_t> block;
  if (pullLater) {
    int lastEnd = -1;
    for (auto& [st, m] : mem) {
      if (st < gapMinute) continue;
      if (lastEnd >= 0 && st > lastEnd + 40) break;
      block.push_back(m);
      lastEnd = st + in_.classes[m].duration;
    }
  } else {
    int lastStart = -1;
    for (size_t i = mem.size(); i-- > 0;) {
      const int st = mem[i].first;
      const int32_t m = mem[i].second;
      if (st >= gapMinute) continue;
      if (lastStart >= 0 && st + in_.classes[m].duration + 40 < lastStart) break;
      block.push_back(m);
      lastStart = st;
    }
  }
  if (block.empty()) return false;
  if (opt_.shiftPickWindowed) {
    // shift the part of the block up to the first fixed class
    size_t k = 0;
    while (k < block.size() && in_.classes[block[k]].movable) ++k;
    block.resize(k);
    if (block.empty()) return false;
  } else {
    for (int32_t m : block)
      if (!in_.classes[m].movable) return false;
  }
  // with repair, a room clash is tolerated: the class in the way is lifted and re-inserted
  const bool clashOk = opt_.shiftRepair && opt_.shiftPickWindowed;
  bool moved = false;
  for (int32_t m : block) {
    const ClassSpec& cs = in_.classes[m];
    const Placement cur = st_.placementOf(m);
    const int curStart = in_.times[cur.time].startMinute;
    // the neighbouring slot of the class's own domain: same day and parity, next start towards the gap
    // (with shiftFull, as many domain steps as the gap has idle bells, or as far as the domain goes)
    int bestT = -1;
    if (!opt_.shiftFull || gapBells <= 1) {
      int bestStart = pullLater ? -1 : (1 << 30);
      for (const Slot& t : cs.slots) {
        if (t.day != day || t.parity != cur.parity) continue;
        const int stt = in_.times[t.time].startMinute;
        if (pullLater ? (stt < curStart && stt > bestStart) : (stt > curStart && stt < bestStart)) {
          bestStart = stt;
          bestT = t.time;
        }
      }
    } else {
      std::vector<std::pair<int, int>> dom;   // (start, time) on this day and parity
      for (const Slot& t : cs.slots)
        if (t.day == day && t.parity == cur.parity) dom.push_back({in_.times[t.time].startMinute, t.time});
      std::sort(dom.begin(), dom.end());
      int idx = -1;
      for (size_t k = 0; k < dom.size(); ++k)
        if (dom[k].first == curStart) idx = static_cast<int>(k);
      if (idx >= 0) {
        const int to = pullLater ? std::max(0, idx - gapBells) : std::min(static_cast<int>(dom.size()) - 1, idx + gapBells);
        if (to != idx) bestT = dom[to].second;
      }
    }
    if (bestT < 0) break;
    int room = cur.room;
    if (room >= 0 && (!st_.placementAllowed(m, day, bestT, cur.parity, room) ||
                      (!clashOk && roomClashes(m, day, bestT, cur.parity, room) > 0))) {
      room = -2;
      const int nr = static_cast<int>(cs.rooms.size());
      for (int k = 0; k < std::min(nr, opt_.shiftRoomSample); ++k) {
        const int r = cs.rooms[rng_.below(static_cast<uint32_t>(nr))];
        if (st_.placementAllowed(m, day, bestT, cur.parity, r) &&
            (clashOk || roomClashes(m, day, bestT, cur.parity, r) == 0)) {
          room = r;
          break;
        }
      }
      if (room == -2) break;
    } else if (!st_.placementAllowed(m, day, bestT, cur.parity, room)) {
      break;
    }
    doPlace(m, Placement{static_cast<int8_t>(day), static_cast<int16_t>(bestT), cur.parity, room});
    moved = true;
  }
  if (!moved) return false;
  st_.flush();
  if (opt_.shiftRepair) {
    // lift every movable class the shifted ones now overlap with (in any of their entities, room
    // included) and re-insert it greedily: a one-level ejection that makes the shift feasible
    std::vector<int> movedSet;
    for (const auto& j : journal_) movedSet.push_back(j.first);
    std::sort(movedSet.begin(), movedSet.end());
    std::vector<int> lift;
    std::vector<int32_t> ents2;
    for (int mi : movedSet) {
      const Placement& pm = st_.placementOf(mi);
      const Mask& mu = in_.maskOf(pm.time, st_.durationIdx(mi));
      st_.entitiesOf(mi, pm, ents2);
      for (int32_t f : ents2) {
        if (in_.isAbstractEntity(f)) continue;
        for (int32_t x : st_.members(f, pm.day)) {
          if (x == mi || !in_.classes[x].movable) continue;
          if (std::binary_search(movedSet.begin(), movedSet.end(), x)) continue;
          const Placement& px = st_.placementOf(x);
          if (!weeksOverlap(pm.parity, px.parity)) continue;
          if (mu.intersects(in_.maskOf(px.time, st_.durationIdx(x)))) lift.push_back(x);
        }
      }
    }
    std::sort(lift.begin(), lift.end());
    lift.erase(std::unique(lift.begin(), lift.end()), lift.end());
    if (!lift.empty()) {
      for (int v : lift) {
        journal_.push_back({v, st_.placementOf(v)});
        st_.unplace(v);
      }
      st_.flush();
      recreate(lift);
    }
  }
  return true;
}

// ---- exact room re-assignment of one (day, time) cell ------------------------------------------

bool Worker::opRematch() {
  // Rooms enter the objective only through room clashes and journeys: with neither present the
  // room of a weekly class is objective-neutral and the operator has nothing to do.
  if (st_.term(2) + st_.term(3) + st_.term(4) <= 0) return false;
  ++rematchCalls_;
  const int c0 = pick();
  const Placement p0 = st_.placementOf(c0);
  if (!p0.placed() || p0.room < 0) return false;
  const int day = p0.day, time = p0.time;
  // The weekly classes holding a room in this cell.  Alternate-week classes are left alone: two of
  // them may legitimately share a room, which a one-to-one assignment cannot express.
  std::vector<int> cls;
  for (int r = 0; r < in_.nRooms; ++r)
    for (int32_t c : st_.members(in_.roomId(r), day)) {
      const Placement& p = st_.placementOf(c);
      if (p.time == time && p.parity == Parity::Weekly && in_.classes[c].movable &&
          in_.classes[c].kind == PlaceKind::Room && !in_.classes[c].rooms.empty())
        cls.push_back(c);
    }
  std::sort(cls.begin(), cls.end());
  cls.erase(std::unique(cls.begin(), cls.end()), cls.end());
  if (cls.size() < 2) return false;
  constexpr size_t kMaxRows = 24;
  if (cls.size() > kMaxRows) {
    for (size_t i = 0; i < kMaxRows; ++i)
      std::swap(cls[i], cls[i + rng_.below(static_cast<uint32_t>(cls.size() - i))]);
    cls.resize(kMaxRows);
  }
  // Columns: the union of the members' room domains that are open in this cell.
  std::vector<int> cols;
  for (int c : cls)
    for (int32_t r : in_.classes[c].rooms)
      if (in_.roomFree(r, day, time)) cols.push_back(r);
  std::sort(cols.begin(), cols.end());
  cols.erase(std::unique(cols.begin(), cols.end()), cols.end());
  const int m = static_cast<int>(cls.size()), q = static_cast<int>(cols.size());
  if (q < m) return false;

  std::vector<int32_t> original(m);
  for (int i = 0; i < m; ++i) {
    original[i] = st_.placementOf(cls[i]).room;
    journal_.push_back({cls[i], st_.placementOf(cls[i])});
    st_.unplace(cls[i]);
  }
  st_.flush();

  // The room-dependent part of the candidate score: room clashes with classes outside the set and
  // travel violations of the participants.  Both are sums over the members, so the assignment is
  // exact for this linearisation; the true quadratic cost is judged by the acceptance rule.
  const int n = q;
  const double kInf = 1e18;
  std::vector<double> cmat(static_cast<size_t>(n) * n, 0.0);
  for (int i = 0; i < n; ++i)
    for (int j = 0; j < n; ++j) {
      if (i >= m) continue;  // dummy row
      const int c = cls[i], r = cols[j];
      const ClassSpec& cs = in_.classes[c];
      if (std::find(cs.rooms.begin(), cs.rooms.end(), r) == cs.rooms.end() ||
          !st_.placementAllowed(c, day, time, Parity::Weekly, r)) {
        cmat[static_cast<size_t>(i) * n + j] = kInf;
        continue;
      }
      cmat[static_cast<size_t>(i) * n + j] =
          kClashPrice * roomClashes(c, day, time, Parity::Weekly, r) +
          kTravelPrice * travelViolations(c, day, time, Parity::Weekly, r) + 1e-6 * (r != original[i]);
    }
  std::vector<int> assign;
  hungarian(cmat, n, assign);
  bool identity = true;
  for (int i = 0; i < m; ++i) {
    const int j = assign[i];
    if (j < 0 || j >= n || cmat[static_cast<size_t>(i) * n + j] >= kInf) {
      rollback();
      return false;
    }
    if (cols[j] != original[i]) identity = false;
  }
  if (identity) {
    rollback();
    return false;
  }
  for (int i = 0; i < m; ++i)
    st_.place(cls[i], Placement{static_cast<int8_t>(day), static_cast<int16_t>(time), Parity::Weekly,
                                static_cast<int32_t>(cols[assign[i]])});
  st_.flush();
  if (!st_.allLegal(cls)) {
    rollback();
    return false;
  }
  return true;
}

bool Worker::apply(int op) {
  switch (op) {
    case kMove: return opMove();
    case kSwap: return opSwap();
    case kChain: return opChain();
    case kKempe: return opKempe();
    case kRuin: return opRuin();
    case kRepack: return opRepack();
    case kKopt: return opKopt();
    case kDayFix: return opDayFix();
    case kWinFix: return opWinFix();
    case kRematch: return opRematch();
    case kShift: return opShift();
    default: return false;
  }
}

// ---- adaptive operator selection -----------------------------------------------------------------

int Worker::selectOperator() {
  if (opt_.credit == Credit::None || active_.size() == 1)
    return active_[rng_.below(static_cast<uint32_t>(active_.size()))];
  double total = 0;
  for (int op : active_) total += weight_[op];
  double r = rng_.unit() * total;
  for (int op : active_) {
    r -= weight_[op];
    if (r <= 0) return op;
  }
  return active_.back();
}

void Worker::endSegment() {
  for (int op : active_) {
    double norm = 1.0;
    switch (opt_.credit) {
      case Credit::Application: norm = std::max(1.0, segDraws_[op]); break;
      case Credit::Work: norm = std::max(1.0, segWork_[op] / opt_.creditUnit); break;
      case Credit::Time: norm = std::max(1.0, segTime_[op] / opt_.creditUnit); break;
      default: norm = 1.0;
    }
    const double rate = opt_.banditScale * segReward_[op] / norm;
    weight_[op] = opt_.banditDecay * weight_[op] + (1.0 - opt_.banditDecay) * (1.0 + rate);
    weight_[op] = std::min(opt_.weightCeiling, std::max(opt_.weightFloor, weight_[op]));
    ++weightUpdates_;
    if (weight_[op] >= opt_.weightCeiling) ++ceilingHits_;
    if (weight_[op] <= opt_.weightFloor) ++floorHits_;
    segReward_[op] = segWork_[op] = segTime_[op] = segDraws_[op] = 0;
  }
  segApplied_ = 0;
}

// ---- escape ----------------------------------------------------------------------------------------

bool Worker::deepPhase() {
  ++deeps_;
  const double before = cost();
  for (int attempt = 0; attempt < 24; ++attempt) {
    begin();
    const double pre = st_.surrogate() + lambda_ * st_.hard();
    bool applied = false;
    const int which = attempt % 3;
    if (which == 0 && opt_.useKopt) applied = opKopt();
    else if (which == 1 && opt_.useLns) applied = opRuin();
    else if (opt_.useRepack) applied = opRepack();
    if (!applied) {
      rollback();
      continue;
    }
    st_.flush();
    const double post = st_.surrogate() + lambda_ * st_.hard();
    if (post >= pre - 1e-9) rollback();
  }
  st_.flush();
  const double after = cost();
  if (after < before - 1e-9) {
    koptWidth_ = std::max(4, koptWidth_ - 2);
    return true;
  }
  koptWidth_ = std::min(opt_.koptK, koptWidth_ + 4);
  return false;
}

void Worker::kickFromBest() {
  ++kicks_;
  if (opt_.kickFromBest && !incumbent_.empty()) st_.setAll(incumbent_);
  const int size = std::min(opt_.kickMax, std::max(opt_.kickMin, kickSize_));
  int broken = 0;
  for (int round = 0; round < 12 && broken < size; ++round) {
    // Shaw, bucket, community and idle-cost selectors; without a partition the community one is
    // skipped rather than drawn and left empty.
    static const int kNoCommunityKick[3] = {1, 2, 4};
    const int sel = clusterMembers_ ? 1 + static_cast<int>(rng_.below(4))
                                    : kNoCommunityKick[rng_.below(3)];
    journal_.clear();
    if (selectVictims(sel, std::min(size - broken, opt_.lnsMax), victims_) == 0) continue;
    for (int v : victims_) {
      journal_.push_back({v, st_.placementOf(v)});
      st_.unplace(v);
    }
    st_.flush();
    recreate(victims_);
    if (st_.allLegal(victims_)) broken += static_cast<int>(victims_.size());
    else rollback();
  }
  journal_.clear();
  st_.flush();
  if (opt_.kickHistoryPolicy == 0) refillHistory(cost());
  else if (opt_.kickHistoryPolicy == 2) refillHistory(lambda_ * incumbentKey_.hard + incumbentKey_.obj);
  temperature_ = opt_.saT0Factor * std::max(1.0, st_.surrogate()) * 0.5;
  sinceBest_ = 0;
  refreshLists();
}

void Worker::restartFresh() {
  ++fresh_;
  if (!incumbent_.empty()) {
    std::lock_guard<std::mutex> lk(shared_.mu);
    // The archive: the best schedule of the run must survive the restart whether or not the
    // workers cooperate (without this, a non-cooperating restart lost every earlier episode).
    if (incumbentKey_ < shared_.bestKey) {
      shared_.bestKey = incumbentKey_;
      shared_.best = incumbent_;
    }
    if (opt_.cooperate && static_cast<int>(shared_.pool.size()) < opt_.poolSize) {
      shared_.pool.push_back(incumbent_);
      shared_.poolKey.push_back(incumbentKey_);
    }
  }
  incumbent_.clear();
  incumbentKey_ = Key{};
  construct();
  refillHistory(cost());
  temperature_ = opt_.saT0Factor * std::max(1.0, st_.surrogate());
  sinceBest_ = 0;
  movesSinceIncumbent_ = 0;
  blockAdoptUntil_ = candidates_ + opt_.restartAfter;
  refreshLists();
}

bool Worker::adoptElite() {
  if (opt_.segments > 1) return false;   // independent segments
  if (candidates_ < blockAdoptUntil_) return false;
  std::vector<Placement> cand;
  {
    std::lock_guard<std::mutex> lk(shared_.mu);
    if (shared_.best.empty()) return false;
    if (!(shared_.bestKey < incumbentKey_)) return false;
    // Only adopt when the shared best is markedly better; otherwise the workers converge onto one
    // basin and the portfolio stops being a portfolio.
    if (incumbentKey_.obj < 1.03 * shared_.bestKey.obj) return false;
    cand = shared_.best;
  }
  st_.setAll(cand);
  refillHistory(cost());
  sinceAdopt_ = 0;
  ++adoptions_;
  refreshLists();
  return true;
}

bool Worker::noteIncumbent() {
  const Key k{st_.unplaced(), st_.hard(), st_.objective()};
  if (!(k < incumbentKey_)) return false;
  incumbentKey_ = k;
  incumbentSoft_ = st_.soft();
  incumbent_ = st_.placements();
  sinceBest_ = 0;
  movesSinceIncumbent_ = 0;
  kickSize_ = opt_.kickMin;
  if (opt_.cooperate) {
    std::lock_guard<std::mutex> lk(shared_.mu);
    if (k < shared_.bestKey) {
      shared_.bestKey = k;
      shared_.best = incumbent_;
    }
  }
  return true;
}

// ---- the loop -------------------------------------------------------------------------------------

void Worker::run(Clock::time_point deadline, SearchResult& out) {
  if (opt_.warmStart && opt_.warmStart->size() == in_.classes.size()) st_.setAll(*opt_.warmStart);
  else construct();
  constructedObjective_ = st_.objective();
  lambda_ = opt_.hardWeight > 0 ? opt_.hardWeight
                                : std::max(1e6, 0.02 * std::max(1.0, st_.surrogate()));
  refillHistory(cost());
  temperature_ = opt_.saT0Factor * std::max(1.0, st_.surrogate());
  saT0_ = temperature_;
  refreshLists();

  incumbent_ = st_.placements();
  incumbentKey_ = Key{st_.unplaced(), st_.hard(), st_.objective()};
  incumbentSoft_ = st_.soft();
  kickSize_ = opt_.kickMin;

  const auto started = Clock::now();
  auto nextSample = started;
  int64_t nextSampleCandidates = opt_.sampleEveryCandidates;
  int64_t sinceReheat = 0;

  while (true) {
    // A complete feasible schedule with f = 0 ends the run first, so that reaching the optimum on the last
    // candidate of the budget (or at the clock check) is reported as the optimum, not as the budget.
    if (st_.hard() <= 0 && st_.objective() <= 0 && st_.unplaced() == 0) { stopReason_ = 2; break; }
    if ((candidates_ & 1023) == 0) {
      const auto now = Clock::now();
      if (now >= deadline) {
        stopReason_ = 3;   // the clock: the budget, or the safety limit of a candidate-budget run
        break;
      }
      {
        const double total = std::chrono::duration<double>(deadline - started).count();
        double p = total > 0 ? std::chrono::duration<double>(now - started).count() / total : 0.0;
        // A candidate budget with deterministicBudget: the cooling follows the candidates alone, so the run
        // does not depend on the speed of the machine; the clock is only a safety limit.
        if (opt_.candidateLimit > 0 && opt_.deterministicBudget) p = double(candidates_) / double(opt_.candidateLimit);
        else if (opt_.candidateLimit > 0) p = std::max(p, double(candidates_) / double(opt_.candidateLimit));
        if (opt_.workLimit > 0) p = std::max(p, double(st_.work()) / double(opt_.workLimit));
        progress_ = std::min(1.0, std::max(0.0, p));
        if (opt_.reheatStall > 0) {
          if (incumbentKey_ < reheatSeenKey_) {
            reheatSeenKey_ = incumbentKey_;
            reheatLastImprove_ = progress_;
          } else if (progress_ - reheatLastImprove_ >= opt_.reheatStall) {
            reheatOffset_ = std::min(progress_, reheatOffset_ + opt_.reheatBack);
            reheatLastImprove_ = progress_;
            ++reheats_;
          }
        }
        double pSeg = progress_;
        if (opt_.segments > 1) {
          const int seg = std::min(opt_.segments - 1, static_cast<int>(progress_ * opt_.segments));
          if (seg != segment_) {
            segment_ = seg;
            restartFresh();
            noteIncumbent();
            saT0_ = temperature_;
            reheatSeenKey_ = Key{};
            reheatOffset_ = 0;
          }
          pSeg = std::min(1.0, progress_ * opt_.segments - seg);
        }
        const double pEff = std::max(0.0, pSeg - reheatOffset_);
        if (opt_.progressSchedule && opt_.engine == "sa") {
          const double base = opt_.relativeTemperature ? opt_.saT0Factor * std::max(1.0, cost()) : saT0_;
          temperature_ = base * std::pow(opt_.saFinalRatio, pEff);
        }
      }
      if (shared_.stop.load(std::memory_order_relaxed)) break;
      if (opt_.sampleEveryCandidates > 0 && candidates_ >= nextSampleCandidates) {
        TrajectoryPoint tp;
        tp.ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started).count();
        tp.candidates = candidates_;
        tp.hard = incumbentKey_.hard;
        tp.soft = incumbentSoft_;
        tp.objective = incumbentKey_.obj;
        out.trajectory.push_back(tp);
        nextSampleCandidates += opt_.sampleEveryCandidates;
      }
      if (opt_.sampleEveryMs > 0 && Clock::now() >= nextSample) {
        TrajectoryPoint tp;
        tp.ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started).count();
        tp.candidates = candidates_;
        tp.hard = incumbentKey_.hard;
        tp.soft = incumbentSoft_;
        tp.objective = incumbentKey_.obj;
        out.trajectory.push_back(tp);
        nextSample += std::chrono::milliseconds(opt_.sampleEveryMs);
      }
    }
    if (opt_.candidateLimit > 0 && candidates_ >= opt_.candidateLimit) { stopReason_ = 1; break; }
    if (opt_.workLimit > 0 && st_.work() >= opt_.workLimit) { stopReason_ = 4; break; }

    const int op = selectOperator();
    ++drawsTotal_;
    ++stats_[op].draws;
    segDraws_[op] += 1;

    const int64_t workBefore = st_.work();
    const auto tickBefore = (opt_.credit == Credit::Time) ? Clock::now() : Clock::time_point{};
    const double before = cost();
    hardBefore_ = st_.hard() + 8.0 * st_.unplaced();

    begin();
    const bool applied = apply(op);
    st_.flush();
    OperatorStat* sel = (op == kRuin && lastSelector_ >= 0) ? &selStats_[lastSelector_] : nullptr;
    if (sel) ++sel->draws;

    double reward = 0;
    if (!applied) {
      rollback();
    } else {
      ++candidates_;
      ++stats_[op].applied;
      if (sel) ++sel->applied;
      ++segApplied_;
      const double after = cost();
      const bool uphill = after > before + 1e-9;
      int traceBucket = -1;
      if (opt_.acceptanceTraceBucket > 0) {
        traceBucket = static_cast<int>(std::min<int64_t>(63, levelAge_ / opt_.acceptanceTraceBucket));
        ++traceTotal_[traceBucket];
        if (uphill) ++traceUpOffered_[traceBucket];
      }
      if (acceptTest(after, before)) {
        ++stats_[op].accepted;
        if (sel) ++sel->accepted;
        journal_.clear();
        if (traceBucket >= 0 && uphill) ++traceUpAccepted_[traceBucket];
        if (after < before - 1e-9) {
          ++stats_[op].improved;
          stats_[op].gain += before - after;
          if (sel) {
            ++sel->improved;
            sel->gain += before - after;
          }
          reward = 1.5;
        } else {
          reward = 0.3;
        }
        // The age of the cost *level*: the number of applied candidates since the working cost last
        // changed, in either direction.  That is the hypothesis of the bar-collapse theorem -- a
        // constant cost -- and not the same as the time since the last improvement, which is what an
        // earlier version of this instrumentation recorded.
        if (std::fabs(after - before) > 1e-9) levelAge_ = 0;
        else ++levelAge_;
        const Key k{st_.unplaced(), st_.hard(), st_.objective()};
        if (k < incumbentKey_) {
          incumbentKey_ = k;
          incumbentSoft_ = st_.soft();
          incumbent_ = st_.placements();
          sinceBest_ = 0;
          movesSinceIncumbent_ = 0;
          ++stats_[op].bests;
          if (sel) ++sel->bests;
          reward = 4.0;
          kickSize_ = opt_.kickMin;
          if (opt_.cooperate) {
            std::lock_guard<std::mutex> lk(shared_.mu);
            if (k < shared_.bestKey) {
              shared_.bestKey = k;
              shared_.best = incumbent_;
            }
          }
        }
      } else {
        rollback();
        ++levelAge_;   // a refused candidate leaves the cost where it was
      }
    }

    const int64_t workDone = st_.work() - workBefore;
    stats_[op].work += workDone;
    if (sel) sel->work += workDone;
    segWork_[op] += static_cast<double>(workDone);
    segReward_[op] += reward;
    if (opt_.credit == Credit::Time)
      segTime_[op] += std::chrono::duration<double, std::micro>(Clock::now() - tickBefore).count();

    ++sinceBest_;
    ++sinceDeep_;
    ++movesSinceIncumbent_;
    ++sinceAdopt_;
    ++sinceReheat;

    if (segApplied_ >= opt_.banditSegment) endSegment();
    if (candidates_ % opt_.hotRefresh == 0) refreshLists();

    if (opt_.collapseEscape > 0 && (opt_.engine == "lahc" || opt_.engine == "dlas") &&
        levelAge_ >= static_cast<int64_t>(opt_.collapseEscape) * static_cast<int64_t>(history_.size())) {
      // The bar has collapsed onto the current cost: from here on the rule is a plateau walk.
      levelAge_ = 0;
      ++collapseEscapes_;
      if (opt_.collapseMode == 1) {
        // re-open the history a little above the current cost instead of perturbing the schedule
        refillHistory(cost() * (1.0 + opt_.collapseLift));
      } else {
        sinceBest_ = std::max(sinceBest_, opt_.stagnationMoves);
        sinceDeep_ = std::max(sinceDeep_, opt_.deepEvery);
      }
    }

    if (opt_.engine == "sa" && !opt_.progressSchedule) {
      if ((candidates_ & 4095) == 0) temperature_ *= opt_.saCooling;
      const double floorT = 1e-4 * opt_.saT0Factor * std::max(1.0, constructedObjective_);
      if (temperature_ < floorT) temperature_ = floorT;
      if (sinceReheat > opt_.saReheatAfter) {
        temperature_ = 0.5 * opt_.saT0Factor * std::max(1.0, constructedObjective_);
        sinceReheat = 0;
      }
    }

    // ---- the three-level escape -------------------------------------------------------------
    if (sinceBest_ >= opt_.deepEvery && sinceDeep_ >= opt_.deepEvery) {
      sinceDeep_ = 0;
      if (opt_.useDeep && deepPhase()) {
        noteIncumbent();
        continue;
      }
      if (sinceBest_ < opt_.stagnationMoves) continue;
      if (opt_.useFresh && movesSinceIncumbent_ >= opt_.restartAfter) {
        restartFresh();
        noteIncumbent();
        continue;
      }
      if (opt_.cooperate && sinceAdopt_ > opt_.stagnationMoves && adoptElite()) {
        noteIncumbent();
        continue;
      }
      if (opt_.useKick) {
        kickFromBest();
        noteIncumbent();
        if (opt_.adaptiveKick) kickSize_ = std::min(opt_.kickMax, kickSize_ * 3 / 2 + opt_.kickMin);
      }
    }
  }

  out.candidates += candidates_;
  out.workUnits += st_.work();
  out.constructedObjective = constructedObjective_;
  out.traceTotal = traceTotal_;
  out.traceUphillOffered = traceUpOffered_;
  out.traceUphillAccepted = traceUpAccepted_;
  out.kicks += kicks_;
  out.freshRestarts += fresh_;
  out.deepPhases += deeps_;
  out.adoptions += adoptions_;
  out.collapseEscapes += collapseEscapes_;
  out.rematchCalls += rematchCalls_;
  // The additional terms die with this worker at the end of solve(); copy their counters now.
  if (extra_) out.extraCounters = extra_->counters();
  out.weightUpdates += weightUpdates_;
  out.ceilingHits += ceilingHits_;
  out.floorHits += floorHits_;
  out.draws += drawsTotal_;
  out.stopReason = std::max(out.stopReason, stopReason_);
  if (opt_.collectOperatorStats) {
    if (out.ops.empty()) out.ops.assign(kNumOperators, OperatorStat{});
    for (int i = 0; i < kNumOperators; ++i) {
      out.ops[i].draws += stats_[i].draws;
      out.ops[i].applied += stats_[i].applied;
      out.ops[i].accepted += stats_[i].accepted;
      out.ops[i].improved += stats_[i].improved;
      out.ops[i].work += stats_[i].work;
      out.ops[i].gain += stats_[i].gain;
      out.ops[i].bests += stats_[i].bests;
      out.ops[i].finalWeight = weight_[i];
    }
    if (out.selectors.empty()) out.selectors.assign(kNumSelectors, OperatorStat{});
    for (int i = 0; i < kNumSelectors; ++i) {
      out.selectors[i].draws += selStats_[i].draws;
      out.selectors[i].applied += selStats_[i].applied;
      out.selectors[i].accepted += selStats_[i].accepted;
      out.selectors[i].improved += selStats_[i].improved;
      out.selectors[i].work += selStats_[i].work;
      out.selectors[i].gain += selStats_[i].gain;
      out.selectors[i].bests += selStats_[i].bests;
    }
  }

  std::lock_guard<std::mutex> lk(shared_.mu);
  if (!incumbent_.empty() && incumbentKey_ < shared_.bestKey) {
    shared_.bestKey = incumbentKey_;
    shared_.best = incumbent_;
  }
}

/// The support relation of Proposition 1, checked on the implementation.  Starting from `start`,
/// random applied moves walk the schedule; after each step winfix is invoked and, if it proposes, the
/// proposal must be one that move can also propose: exactly one movable class relocated, to a slot of
/// its own domain, in the room it already holds, at a placement different from its current one.
/// Returns the number of violations; `proposals` counts the successful winfix proposals examined.
int winfixSupportCheck(const Instance& in, const std::vector<Placement>& start, uint64_t seed,
                       int steps, int& proposals) {
  SearchOptions opt;
  opt.cooperate = false;
  Shared sh;
  Worker w(in, opt, kDefaultBeta, seed, sh);
  w.st_.setAll(start);
  w.refreshLists();
  int bad = 0;
  for (int step = 0; step < steps; ++step) {
    if (step % 50 == 0) w.refreshLists();
    const std::vector<Placement> before = w.st_.placements();
    w.begin();
    if (w.opWinFix()) {
      w.st_.flush();
      ++proposals;
      const std::vector<Placement>& after = w.st_.placements();
      int changed = 0, c = -1;
      for (size_t i = 0; i < after.size(); ++i)
        if (!(after[i] == before[i])) {
          ++changed;
          c = static_cast<int>(i);
        }
      bool ok = changed == 1;
      if (ok) {
        const ClassSpec& cs = in.classes[c];
        const Placement& q = after[c];
        bool slotOk = false;
        for (const Slot& t : cs.slots)
          if (t.day == q.day && t.time == q.time && t.parity == q.parity) slotOk = true;
        const bool roomOk = (q.room < 0) ? cs.rooms.empty()
                                         : std::find(cs.rooms.begin(), cs.rooms.end(), q.room) !=
                                               cs.rooms.end();
        ok = cs.movable && slotOk && roomOk && q.room == before[c].room;
      }
      if (!ok) ++bad;
    }
    w.rollback();
    // Walk on: apply one move unconditionally, so that winfix is examined at many schedules.
    w.begin();
    if (!w.opMove()) w.rollback();
    w.st_.flush();
  }
  return bad;
}

}  // namespace

bool winfixCoveredByMove(int& proposals, int& violations, bool& counterexampleOk) {
  proposals = violations = 0;
  // 1. The configuration in which an earlier version returned the identity: one lecturer, one room,
  //    three classes; the numerator week has a gap at 10:00, and the only movable class is taught in
  //    the denominator week at 10:00 and has no other slot.  winfix must not propose here.
  {
    Instance in;
    in.nLecturers = 1;
    in.nDays = 1;
    in.nRooms = 1;
    in.nBuildings = 1;
    in.times = {{540, 0}, {600, 0}, {660, 0}};
    in.travel = {0};
    in.roomBuilding = {0};
    in.roomCapacity = {100};
    std::vector<Placement> p;
    for (int i = 0; i < 3; ++i) {
      ClassSpec c;
      c.lecturers = {0};
      c.rooms = {0};
      c.duration = 60;
      c.movable = (i == 1);
      const Parity parity = (i == 1) ? Parity::Denominator : Parity::Numerator;
      c.slots = {{1, static_cast<uint16_t>(i), parity}};
      c.fixed = {1, static_cast<int16_t>(i), parity, 0};
      p.push_back(c.fixed);
      in.classes.push_back(c);
    }
    in.finalise();
    int n = 0;
    const int bad = winfixSupportCheck(in, p, 123, 1, n);
    counterexampleOk = (bad == 0 && n == 0);
    violations += bad;
  }
  // 2. Generated instances, along random walks.
  for (int size : {200, 800}) {
    for (uint64_t seed = 1; seed <= 3; ++seed) {
      GenOptions go;
      go.nClasses = size;
      go.seed = seed;
      GeneratedInstance gi = generateInstance(go);
      violations += winfixSupportCheck(gi.instance, gi.planted, 1000 + seed, 4000, proposals);
    }
  }
  return violations == 0 && counterexampleOk && proposals > 0;
}

// =================================================================================================

namespace {
int64_t gBudgetCap = 0;
}  // namespace

void setBudgetCap(int64_t cap) { gBudgetCap = cap > 0 ? cap : 0; }
int64_t budgetCap() { return gBudgetCap; }

std::vector<Placement> constructSchedule(const Instance& inst, uint64_t seed,
                                         const std::string& how, const double* beta) {
  SearchOptions o;
  o.construction = how;
  o.cooperate = false;
  o.useClusters = false;
  Shared sh;
  Worker w(inst, o, beta, seed, sh);
  return w.constructOnly();
}

SearchResult solve(const Instance& inst, const SearchOptions& given, const double* beta) {
  // The ceiling is applied here rather than at each call site, because an experiment that fixes its
  // own budget is exactly the one a smaller --budget cannot shorten.  With no ceiling set this is
  // the identity, which is the state every reported number was produced in.
  SearchOptions capped = given;
  if (gBudgetCap > 0 && (capped.candidateLimit <= 0 || capped.candidateLimit > gBudgetCap))
    capped.candidateLimit = gBudgetCap;
  const SearchOptions& opt = capped;

  SearchResult out;
  Shared shared;
  const auto started = Clock::now();
  const auto deadline = started + std::chrono::milliseconds(opt.timeLimitMs);

  std::vector<int32_t> clusters;
  std::vector<std::vector<int32_t>> clusterMembers;
  if (opt.useClusters) {
    clusters = buildClusters(inst, opt.seed ^ 0x5DEECE66DULL);
    int maxLabel = 0;
    for (int32_t l : clusters) maxLabel = std::max(maxLabel, static_cast<int>(l));
    clusterMembers.assign(maxLabel + 1, {});
    for (int c = 0; c < inst.nClasses(); ++c)
      if (inst.classes[c].movable) clusterMembers[clusters[c]].push_back(c);
    clusterMembers.erase(std::remove_if(clusterMembers.begin(), clusterMembers.end(),
                                        [](const std::vector<int32_t>& v) { return v.empty(); }),
                         clusterMembers.end());
  }

  const int nThreads = std::max(1, opt.threads);
  std::vector<SearchResult> partial(nThreads);
  std::vector<std::unique_ptr<Worker>> workers;
  for (int i = 0; i < nThreads; ++i) {
    workers.push_back(std::make_unique<Worker>(inst, opt, beta, opt.seed + 7919ULL * i, shared));
    if (opt.useClusters && !clusterMembers.empty())
      workers.back()->setClusters(&clusters, &clusterMembers);
  }

  if (nThreads == 1) {
    workers[0]->run(deadline, partial[0]);
  } else {
    std::vector<std::thread> th;
    for (int i = 0; i < nThreads; ++i)
      th.emplace_back([&, i] { workers[i]->run(deadline, partial[i]); });
    for (auto& t : th) t.join();
  }

  out.ops.assign(kNumOperators, OperatorStat{});
  for (SearchResult& p : partial) {
    out.candidates += p.candidates;
    out.workUnits += p.workUnits;
    out.kicks += p.kicks;
    out.freshRestarts += p.freshRestarts;
    out.deepPhases += p.deepPhases;
    out.adoptions += p.adoptions;
    out.collapseEscapes += p.collapseEscapes;
    out.rematchCalls += p.rematchCalls;
    out.weightUpdates += p.weightUpdates;
    out.ceilingHits += p.ceilingHits;
    out.floorHits += p.floorHits;
    out.draws += p.draws;
    out.stopReason = std::max(out.stopReason, p.stopReason);
    for (int i = 0; i < kNumOperators && i < static_cast<int>(p.ops.size()); ++i) {
      out.ops[i].draws += p.ops[i].draws;
      out.ops[i].applied += p.ops[i].applied;
      out.ops[i].accepted += p.ops[i].accepted;
      out.ops[i].improved += p.ops[i].improved;
      out.ops[i].work += p.ops[i].work;
      out.ops[i].gain += p.ops[i].gain;
      out.ops[i].bests += p.ops[i].bests;
      out.ops[i].finalWeight = std::max(out.ops[i].finalWeight, p.ops[i].finalWeight);
    }
    if (out.selectors.size() < p.selectors.size()) out.selectors.resize(p.selectors.size());
    for (size_t i = 0; i < p.selectors.size(); ++i) {
      out.selectors[i].draws += p.selectors[i].draws;
      out.selectors[i].applied += p.selectors[i].applied;
      out.selectors[i].accepted += p.selectors[i].accepted;
      out.selectors[i].improved += p.selectors[i].improved;
      out.selectors[i].work += p.selectors[i].work;
      out.selectors[i].gain += p.selectors[i].gain;
      out.selectors[i].bests += p.selectors[i].bests;
    }
    if (out.extraCounters.size() < p.extraCounters.size())
      out.extraCounters.resize(p.extraCounters.size(), 0);
    for (size_t i = 0; i < p.extraCounters.size(); ++i) out.extraCounters[i] += p.extraCounters[i];
    if (out.trajectory.empty()) out.trajectory = p.trajectory;
    if (!p.traceTotal.empty()) {
      if (out.traceTotal.empty()) {
        out.traceTotal = p.traceTotal;
        out.traceUphillOffered = p.traceUphillOffered;
        out.traceUphillAccepted = p.traceUphillAccepted;
      } else {
        for (size_t i = 0; i < out.traceTotal.size(); ++i) {
          out.traceTotal[i] += p.traceTotal[i];
          out.traceUphillOffered[i] += p.traceUphillOffered[i];
          out.traceUphillAccepted[i] += p.traceUphillAccepted[i];
        }
      }
    }
  }
  out.constructedObjective = partial[0].constructedObjective;

  out.best = shared.best;
  if (out.best.empty()) {
    // No worker published -- only possible when the deadline had already passed on entry.  Return a
    // schedule that at least respects the immovable classes, rather than an empty one, so that the
    // caller never has to special-case it.
    State fallback(inst, beta);
    out.best = fallback.placements();
  }
  State check(inst, beta);
  check.setAll(out.best);
  out.hard = check.hard();
  out.soft = check.soft();
  out.objective = check.objective();
  out.unplaced = check.unplaced();
  out.elapsedMs =
      std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started).count();
  return out;
}

std::vector<int> closureVictimsForTest(const Instance& inst, const std::vector<Placement>& sched, int selector, int k,
                                       uint64_t seed, int& entity, int& day, int& day2) {
  SearchOptions o;
  o.hotShare = 1.0;   // the seed class is always drawn from a bucket with an idle period
  Shared shared;
  Worker w(inst, o, kDefaultBeta, seed, shared);
  std::vector<int> out;
  w.selectForTest(sched, selector, k, out, entity, day, day2);
  return out;
}

}  // namespace tt
