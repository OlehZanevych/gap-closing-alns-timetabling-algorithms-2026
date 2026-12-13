// gcalns -- the application of the article "Gap-Closing Adaptive Large Neighbourhood Search for
// university course timetabling".
//
//   gcalns instances [--data DIR]          write every instance the experiments use (and check its
//                                          planted schedule with the independent validator)
//   gcalns selftest [--data DIR]           the implementation checks (README, "Checking the implementation")
//   gcalns plan EXP [--quick] [--data DIR] [--results DIR]
//                                          the jobs of one experiment, one TSV line per run
//   gcalns run --instance X --method M --seed S [--time-ms T] [--candidates C] [--params k=v,...]
//              [--gap-scale G] [--init SCHEDULE] [--sample-ms MS] [--sample-candidates N]
//              --out RUN.json [--sol RUN.sol]
//                                          one run; the result is re-scored by the independent
//                                          validator and written to RUN.json when it is complete
//   gcalns configs [--results DIR]         the named configurations and the list of Experiment 0
//   gcalns experiments                     the experiments
//   gcalns validate X.tt S.sol             score a schedule with the independent validator (JSON)
//   gcalns windows X.tt S.sol              where the idle periods of a schedule are (JSON)
//   gcalns info X.tt                       instance statistics (JSON)
//   gcalns closure-coverage X.tt S.sol     how completely the closure selectors free their days at the
//                                          ruin sizes of a run (JSON)
//
// One process is one run.  scripts/run_jobs.py executes the lines of `plan`, skips every run whose
// record already exists, and never runs more processes than it is told to; so an interrupted
// experiment is resumed by running it again.
#include <sys/utsname.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "core/io.hpp"
#include "core/rng.hpp"
#include "core/search.hpp"
#include "core/selftest.hpp"
#include "core/state.hpp"
#include "core/validate.hpp"
#include "design.hpp"
#include "gen/lnu_gen.hpp"
#include "itc/ctt.hpp"
#include "methods.hpp"
#include "params.hpp"

using namespace tt;

namespace {

const char* kVersion = "gcalns 1.0";

using Args = std::map<std::string, std::string>;

Args parseArgs(int argc, char** argv, int from) {
  Args a;
  int pos = 0;
  for (int i = from; i < argc; ++i) {
    std::string k = argv[i];
    if (k.rfind("--", 0) != 0) { a["_" + std::to_string(pos++)] = k; continue; }
    k = k.substr(2);
    if (i + 1 < argc && std::string(argv[i + 1]).rfind("--", 0) != 0) a[k] = argv[++i];
    else a[k] = "1";
  }
  return a;
}

std::string get(const Args& a, const std::string& k, const std::string& d) {
  auto it = a.find(k);
  return it == a.end() ? d : it->second;
}

/// Every option a subcommand accepts; anything else is an error rather than a silent no-op.
void allowOnly(const Args& a, const std::set<std::string>& ok, int positional) {
  for (const auto& [k, v] : a) {
    if (k[0] == '_') {
      if (std::stoi(k.substr(1)) >= positional) throw std::runtime_error("unexpected argument " + v);
      continue;
    }
    if (!ok.count(k)) throw std::runtime_error("unknown option --" + k);
  }
}

bool endsWith(const std::string& s, const std::string& suf) {
  return s.size() >= suf.size() && s.compare(s.size() - suf.size(), suf.size(), suf) == 0;
}

bool loadInstance(const std::string& path, Instance& in) {
  if (!readInstance(path, in)) return false;
  in.finalise();
  return true;
}

/// A schedule read from a file must fit the instance (class count, day, time and room indices) before any
/// evaluator touches it: a schedule of another instance must be an error, not undefined behaviour.
void requireShape(const Instance& in, const std::vector<Placement>& s, const std::string& what) {
  if (s.size() != in.classes.size())
    throw std::runtime_error(what + ": " + std::to_string(s.size()) + " placements for " +
                             std::to_string(in.classes.size()) + " classes");
  for (size_t c = 0; c < s.size(); ++c) {
    const Placement& p = s[c];
    if (!p.placed()) continue;
    if (p.day < 1 || p.day > in.nDays || p.time < 0 || p.time >= static_cast<int>(in.times.size()) ||
        p.room < -1 || p.room >= in.nRooms || static_cast<int>(p.parity) > 2)
      throw std::runtime_error(what + ": placement of class " + std::to_string(c) + " is outside the instance");
  }
}

std::string hostName() {
  struct utsname u;
  if (uname(&u) == 0) return std::string(u.nodename) + " " + u.machine;
  return "unknown";
}

std::string cpuModel() {
  std::ifstream f("/proc/cpuinfo");
  std::string line;
  while (std::getline(f, line))
    if (line.rfind("model name", 0) == 0) return line.substr(line.find(':') + 2);
  return "unknown";
}

void writeScore(tx::Json& j, const Score& s, const double* beta) {
  j.key("score").beginObject();
  j.kv("hard", s.hard()).kv("soft", s.soft());
  j.kv("objective", s.objective(beta)).kv("objective_default_beta", s.objective(kDefaultBeta));
  j.kv("unplaced", s.unplaced).kv("domain_breaches", s.domainBreaches);
  j.kv("availability_breaches", s.availabilityBreaches).kv("cap_breaches", s.capBreaches);
  j.kv("immovable_moved", s.immovableMoved).kv("clean", s.clean());
  j.kv("feasible", s.clean() && s.unplaced == 0 && s.hard() == 0);
  j.key("pi").beginArray();
  for (int i = 0; i < 9; ++i) j.value(s.pi[i]);
  j.endArray();
  j.endObject();
}

// ---- where the idle periods are ----------------------------------------------------------------

/// Idle periods of a schedule per kind of person (0 lecturers, 1 groups): buckets with an idle period,
/// idle bells in both calendar weeks and in one week only, and how many of those buckets contain a
/// fixed (immovable) class -- an *anchored* idle period, which no rearrangement of the movable classes
/// inside the day can always remove -- or an alternate-week class.
struct WindowReport {
  long buckets[2] = {0, 0}, bellsBoth[2] = {0, 0}, bellsOne[2] = {0, 0};
  long anchored[2] = {0, 0}, alternate[2] = {0, 0}, allFixed[2] = {0, 0};
  long anchoredBells[2] = {0, 0};
  /// Gaps as maximal idle stretches of one person, day and calendar week, and those of them whose class
  /// immediately before or immediately after is fixed (anchored by adjacency, not merely by co-occurrence).
  long gaps[2] = {0, 0}, gapsNextToFixed[2] = {0, 0};
  double pi7 = 0, pi8 = 0;
};

WindowReport windowReport(const Instance& in, const std::vector<Placement>& s) {
  State st(in);
  st.setAll(s);
  st.flush();
  WindowReport r;
  r.pi7 = st.term(kLecturerWindow);
  r.pi8 = st.term(kGroupWindow);
  for (int e = 0; e < in.nLecturers + in.nGroups; ++e) {
    if (in.isAbstractEntity(e) || in.isRoomEntity(e)) continue;
    const int kind = e < in.nLecturers ? 0 : 1;
    for (int d = 1; d <= in.nDays; ++d) {
      const BucketStat& b = st.stat(e, d);
      if (!b.winNum && !b.winDen) continue;
      ++r.buckets[kind];
      const Mask idleN = b.occNum.span().andNot(b.occNum) & in.bells;
      const Mask idleD = b.occDen.span().andNot(b.occDen) & in.bells;
      const long both = (idleN & idleD).count();
      const long one = idleN.andNot(idleD).count() + idleD.andNot(idleN).count();
      r.bellsBoth[kind] += both;
      r.bellsOne[kind] += one;
      bool fx = false, alt = false, allFx = true;
      for (int32_t c : st.members(e, d)) {
        if (!in.classes[c].movable) fx = true;
        else allFx = false;
        if (st.placementOf(c).parity != Parity::Weekly) alt = true;
      }
      if (fx) {
        ++r.anchored[kind];
        r.anchoredBells[kind] += both + one;
      }
      for (int w = 1; w <= 2; ++w) {
        const Mask idle = (w == 1) ? idleN : idleD;
        if (idle.empty()) continue;
        struct Iv { int start, end; bool fixed; };
        std::vector<Iv> iv;
        for (int32_t c : st.members(e, d)) {
          const Placement& pc = st.placementOf(c);
          if (!inWeek(pc.parity, w)) continue;
          const int s0 = in.times[pc.time].startMinute;
          iv.push_back({s0, s0 + in.classes[c].duration, !in.classes[c].movable});
        }
        std::set<std::pair<int, int>> seen;   // (predecessor, successor) indices: one entry per gap
        for (int t = 0; t < static_cast<int>(in.ticks.size()); ++t) {
          if (!idle.test(t)) continue;
          const int b = in.ticks[t];
          int pred = -1, succ = -1;
          for (int k = 0; k < static_cast<int>(iv.size()); ++k) {
            if (iv[k].end <= b && (pred < 0 || iv[k].end > iv[pred].end)) pred = k;
            if (iv[k].start > b && (succ < 0 || iv[k].start < iv[succ].start)) succ = k;
          }
          if (!seen.insert({pred, succ}).second) continue;
          ++r.gaps[kind];
          if ((pred >= 0 && iv[pred].fixed) || (succ >= 0 && iv[succ].fixed)) ++r.gapsNextToFixed[kind];
        }
      }
      r.alternate[kind] += alt;
      r.allFixed[kind] += allFx;
    }
  }
  return r;
}

void writeWindows(tx::Json& j, const WindowReport& r, const double* beta) {
  j.key("windows").beginObject();
  const char* names[2] = {"lecturers", "groups"};
  for (int k = 0; k < 2; ++k) {
    j.key(names[k]).beginObject();
    j.kv("buckets", static_cast<int64_t>(r.buckets[k])).kv("idle_bells_both_weeks", static_cast<int64_t>(r.bellsBoth[k]));
    j.kv("idle_bells_one_week", static_cast<int64_t>(r.bellsOne[k]));
    j.kv("anchored_buckets", static_cast<int64_t>(r.anchored[k])).kv("anchored_bells", static_cast<int64_t>(r.anchoredBells[k]));
    j.kv("alternate_buckets", static_cast<int64_t>(r.alternate[k])).kv("all_fixed_buckets", static_cast<int64_t>(r.allFixed[k]));
    j.kv("gaps", static_cast<int64_t>(r.gaps[k])).kv("gaps_next_to_fixed", static_cast<int64_t>(r.gapsNextToFixed[k]));
    j.endObject();
  }
  // the marginal price of one more half idle period (Proposition 2): w_i = beta_i (2 Pi_i + 1/2)
  j.kv("pi7", r.pi7).kv("pi8", r.pi8);
  j.kv("w7", beta[kLecturerWindow] * (2 * r.pi7 + 0.5)).kv("w8", beta[kGroupWindow] * (2 * r.pi8 + 0.5));
  j.endObject();
}

// ---- the window-migration family I_m -----------------------------------------------------------

constexpr int kHoleDay = 1;

/// I_m (Definition 1): one student group, a fixed class z at bell 0 and movable classes c_1..c_m with
/// time domains {bell i, bell i+1} on one day; each class has its own lecturer and its own room, so the
/// only interaction is the group.  Bells are 5 minutes apart and classes last 5 minutes.
std::string holesInstance(int m) {
  const int nb = m + 2, L = m + 1, g = L;
  std::ostringstream o;
  o << "tt-instance 1\nname holes-m" << m << "\ndays 5\ntimes " << nb << "\n";
  for (int b = 0; b < nb; ++b) o << 480 + 5 * b << " 0\n";
  o << "buildings 1\n0\ncommute 0\nabstract_travel 0\nrooms " << m + 1 << "\n";
  for (int r = 0; r <= m; ++r) o << "0 100\n";
  o << "abstract 0\nlecturers " << L << "\ngroups 1\nmax_per_day " << L + 1 << "\n";
  for (int i = 0; i <= L; ++i) o << (i ? " " : "") << m + 5;
  o << "\nroom_blocked 0\nclasses " << m + 1 << "\n";
  o << "0 0 5 20 -1\n  L 1 0\n  G 1 " << g << "\n  S 1 " << kHoleDay << " 0 0\n  R 1 0\n  F " << kHoleDay << " 0 0 0\n";
  for (int i = 1; i <= m; ++i)
    o << "1 0 5 20 -1\n  L 1 " << i << "\n  G 1 " << g << "\n  S 2 " << kHoleDay << " " << i << " 0 " << kHoleDay << " "
      << i + 1 << " 0\n  R 1 " << i << "\n";
  return o.str();
}

/// sigma_h: c_1..c_h in the lower position, c_{h+1}..c_m in the upper one (h = 0: the one-window start).
std::vector<Placement> holesSchedule(int m, int h) {
  std::vector<Placement> s(m + 1);
  s[0] = Placement{kHoleDay, 0, Parity::Weekly, 0};
  for (int i = 1; i <= m; ++i) s[i] = Placement{kHoleDay, static_cast<int16_t>(i <= h ? i : i + 1), Parity::Weekly, i};
  return s;
}

bool writeText(const std::string& path, const std::string& text) {
  std::ofstream f(path);
  f << text;
  return static_cast<bool>(f);
}

// ---- subcommands -------------------------------------------------------------------------------

std::string plantedReport(const Instance& in, const std::vector<Placement>& planted, bool& ok) {
  const Score s = validate(in, planted);
  ok = s.clean() && s.unplaced == 0 && s.hard() == 0;
  std::ostringstream o;
  o << (ok ? "OK  " : "FAIL") << " classes " << in.nClasses() << " movable " << in.movable.size() << " hard " << s.hard()
    << " unplaced " << s.unplaced << " soft " << s.soft() << " f " << s.objective(kDefaultBeta);
  return o.str();
}

int cmdInstances(const Args& a) {
  allowOnly(a, {"data", "calib", "only"}, 0);
  const std::string data = get(a, "data", "data");
  const std::string calib = get(a, "calib", data + "/calibration");
  const std::string only = get(a, "only", "");
  int bad = 0, n = 0;
  for (const auto& spec : design::instances()) {
    if (!only.empty() && spec.role != only && spec.name() != only) continue;
    const std::string stem = data + "/" + spec.stem;
    std::filesystem::create_directories(std::filesystem::path(stem).parent_path());
    Instance in;
    std::vector<Placement> planted;
    std::string summary;
    if (spec.profile == "holes") {
      const int m = spec.seed;
      if (!writeText(stem + ".tt", holesInstance(m)) || !writeSchedule(stem + ".h0", holesSchedule(m, 0)) ||
          !writeSchedule(stem + ".opt", holesSchedule(m, m)))
        throw std::runtime_error("cannot write " + stem);
      if (!loadInstance(stem + ".tt", in)) throw std::runtime_error("cannot read back " + stem);
      planted = holesSchedule(m, m);
      summary = "instance holes-m" + std::to_string(m) + " (window-migration family I_m)\n";
    } else {
      lnu::LnuOptions o;
      o.profile = spec.profile;
      o.calibDir = calib;
      if (!spec.faculty.empty()) o.faculties = {spec.faculty};
      if (spec.nFaculties > 0) o.nFaculties = spec.nFaculties;
      o.seed = static_cast<uint64_t>(spec.seed);
      lnu::LnuInstance li = lnu::generateLnu(o);
      li.instance.name = spec.name();
      in = li.instance;
      planted = li.planted;
      summary = li.summary;
      if (!writeInstance(stem + ".tt", in) || !writeSchedule(stem + ".planted", planted))
        throw std::runtime_error("cannot write " + stem);
      // the file is what the experiments read: check the planted schedule against the file, not the
      // in-memory instance
      Instance back;
      if (!loadInstance(stem + ".tt", back)) throw std::runtime_error("cannot read back " + stem);
      in = back;
    }
    bool ok = false;
    const std::string rep = plantedReport(in, planted, ok);
    if (!writeText(stem + ".summary.txt", summary + "planted: " + rep + "\n")) throw std::runtime_error("cannot write summary");
    std::printf("%-22s %s\n", spec.stem.c_str(), rep.c_str());
    ++n;
    if (!ok) ++bad;
  }
  std::printf("instances: %d written, %d with an infeasible planted schedule\n", n, bad);
  return bad ? 2 : 0;
}

int cmdRun(const Args& a) {
  allowOnly(a, {"instance", "method", "seed", "time-ms", "candidates", "params", "gap-scale", "init", "sample-ms",
                "sample-candidates", "out", "sol"}, 0);
  const std::string instPath = get(a, "instance", "");
  const std::string method = get(a, "method", "");
  const uint64_t seed = std::stoull(get(a, "seed", "1"));
  const std::string outPath = get(a, "out", "");
  if (instPath.empty() || outPath.empty() || method.empty())
    throw std::runtime_error("run: --instance, --method and --out are required");
  const double gapScale = std::stod(get(a, "gap-scale", "1"));
  double beta[kNumTerms];
  for (int i = 0; i < kNumTerms; ++i) beta[i] = kDefaultBeta[i];
  beta[kLecturerWindow] *= gapScale;
  beta[kGroupWindow] *= gapScale;

  Instance in;
  // ITC-2007 curriculum-based course timetabling (.ctt): mapped onto the model with the official soft
  // constraints carried as additional terms and the nine native weights set to zero.
  const bool isCtt = endsWith(instPath, ".ctt");
  static constexpr double kZeroBeta[kNumTerms] = {0, 0, 0, 0, 0, 0, 0, 0, 0};
  std::unique_ptr<ctt::Problem> prob;
  std::unique_ptr<ctt::Mapped> mapped;
  tx::Context ctx;
  ctx.beta = beta;
  if (isCtt) {
    if (gapScale != 1) throw std::runtime_error("--gap-scale does not apply to ITC-2007");
    prob = std::make_unique<ctt::Problem>(ctt::readProblem(instPath));
    mapped = std::make_unique<ctt::Mapped>(ctt::mapToInstance(*prob));
    in = mapped->instance;
    ctx.beta = kZeroBeta;
    const ctt::Problem* pp = prob.get();
    const ctt::Mapped* mp = mapped.get();
    ctx.extra = [pp, mp]() {
      auto t = std::make_unique<ctt::SoftTerms>(*pp, *mp);
      t->setSight(ctt::SoftTerms::Sight::All);
      return t;
    };
  } else if (!loadInstance(instPath, in)) {
    throw std::runtime_error("cannot read " + instPath);
  }
  tx::Budget b;
  b.timeMs = std::stoll(get(a, "time-ms", "60000"));
  b.candidates = std::stoll(get(a, "candidates", "0"));
  const int64_t sampleMs = std::stoll(get(a, "sample-ms", "0"));
  tx::Params p;
  p.parseList(get(a, "params", ""));
  std::vector<Placement> warm;
  const std::string initPath = get(a, "init", "");
  if (!initPath.empty()) {
    if (isCtt || !readSchedule(initPath, warm))
      throw std::runtime_error("cannot use " + initPath + " as the initial schedule");
    requireShape(in, warm, initPath);
    ctx.warmStart = &warm;
  }
  ctx.sampleEveryCandidates = std::stoll(get(a, "sample-candidates", "0"));

  const auto wall0 = std::chrono::system_clock::now();
  tx::Outcome o = tx::runMethod(method, in, b, seed, p, sampleMs, ctx);
  if (!o.ok) throw std::runtime_error("run failed: " + o.error);
  const auto unused = p.unused();
  if (!unused.empty()) {
    std::string u;
    for (auto& k : unused) u += " " + k;
    throw std::runtime_error("parameters not read by method " + method + ":" + u);
  }
  if (o.best.size() != in.classes.size()) o.best.resize(in.classes.size());
  const Score sc = validate(in, o.best);

  tx::Json j;
  j.beginObject();
  j.kv("version", kVersion);
  j.kv("instance", instPath).kv("instance_name", in.name).kv("classes", in.nClasses());
  j.kv("movable", static_cast<int64_t>(in.movable.size()));
  j.kv("method", method).kv("seed", static_cast<int64_t>(seed));
  j.key("budget").beginObject().kv("time_ms", b.timeMs).kv("candidates", b.candidates).endObject();
  j.key("params").beginObject();
  for (auto& [k, v] : p.used()) j.kv(k, v);
  j.endObject();
  j.kv("gap_scale", gapScale);
  if (!initPath.empty()) j.kv("init", initPath);
  writeScore(j, sc, isCtt ? kZeroBeta : beta);
  if (isCtt) {
    const ctt::Score cs = ctt::validate(*prob, *mapped, o.best);
    j.key("ctt").beginObject().kv("hard", cs.hard()).kv("unplaced", cs.unplaced).kv("cost", cs.cost());
    j.kv("s1", cs.s1).kv("s2", cs.s2).kv("s3", cs.s3).kv("s4", cs.s4).kv("feasible", cs.feasible()).endObject();
  } else {
    writeWindows(j, windowReport(in, o.best), beta);
  }
  j.kv("elapsed_ms", o.elapsedMs).kv("work", o.work).kv("evaluations", o.evaluations);
  {
    static const char* kStop[] = {"none", "candidates", "optimum", "clock", "work"};
    const int sr = o.stats.count("stop_reason") ? static_cast<int>(o.stats.at("stop_reason")) : 0;
    j.kv("stop_reason", kStop[std::max(0, std::min(4, sr))]);
  }
  j.key("stats").beginObject();
  for (auto& [k, v] : o.stats) j.kv(k, v);
  j.endObject();
  auto writeStats = [&](const char* name, const std::vector<OperatorStat>& v, const char* (*label)(int)) {
    if (v.empty()) return;
    j.key(name).beginArray();
    for (int i = 0; i < static_cast<int>(v.size()); ++i) {
      const OperatorStat& s = v[i];
      if (s.draws == 0) continue;
      j.beginObject().kv("name", label(i)).kv("draws", s.draws).kv("applied", s.applied);
      j.kv("accepted", s.accepted).kv("improved", s.improved).kv("bests", s.bests).kv("work", s.work);
      j.kv("gain", s.gain).kv("final_weight", s.finalWeight).endObject();
    }
    j.endArray();
  };
  writeStats("operators", o.ops, operatorName);
  writeStats("selectors", o.selectors, selectorName);
  if (!o.trajectory.empty()) {
    j.key("trajectory").beginArray();
    for (const auto& t : o.trajectory)
      j.beginArray().value(t.ms).value(t.candidates).value(t.hard).value(t.soft).value(t.objective).endArray();
    j.endArray();
  }
  j.key("host").beginObject().kv("name", hostName()).kv("cpu", cpuModel()).endObject();
  j.kv("started_unix", static_cast<int64_t>(std::chrono::system_clock::to_time_t(wall0)));
  j.endObject();

  const std::filesystem::path op(outPath);
  if (op.has_parent_path()) std::filesystem::create_directories(op.parent_path());
  const std::string tmp = outPath + ".tmp";
  {
    std::ofstream f(tmp);
    f << j.text() << "\n";
    if (!f) throw std::runtime_error("cannot write " + tmp);
  }
  const std::string solPath = get(a, "sol", "");
  if (!solPath.empty() && !writeSchedule(solPath, o.best)) throw std::runtime_error("cannot write " + solPath);
  std::filesystem::rename(tmp, outPath);  // the record appears only when the run is complete
  if (isCtt) {
    const ctt::Score cs = ctt::validate(*prob, *mapped, o.best);
    std::printf("%s %s seed %llu: ITC-2007 hard %d cost %d  (%lld ms)\n", in.name.c_str(), method.c_str(),
                (unsigned long long)seed, cs.hard(), cs.cost(), (long long)o.elapsedMs);
  } else {
    std::printf("%s %s seed %llu: unplaced %d hard %g f %g  (%lld ms, %lld candidates)\n", in.name.c_str(), method.c_str(),
                (unsigned long long)seed, sc.unplaced, sc.hard(), sc.objective(beta), (long long)o.elapsedMs,
                (long long)o.evaluations);
  }
  return 0;
}

int cmdPlan(const Args& a) {
  allowOnly(a, {"quick", "data", "results"}, 1);
  const std::string exp = get(a, "_0", "");
  const auto jobs = design::plan(exp, get(a, "data", "data"), get(a, "results", "results"), get(a, "quick", "0") == "1");
  for (const auto& j : jobs) {
    std::ostringstream g;
    g << j.gapScale;
    std::printf("%s\t%s\t%s\t%d\t%ld\t%ld\t%s\t%s\t%s\t%ld\t%ld\t%d\n", j.out.c_str(), j.instance.c_str(), j.method.c_str(),
                j.seed, j.timeMs, j.candidates, j.params.c_str(), g.str().c_str(), j.init.empty() ? "-" : j.init.c_str(),
                j.sampleMs, j.sampleCandidates, j.saveSchedule ? 1 : 0);
  }
  return 0;
}

int cmdConfigs(const Args& a) {
  allowOnly(a, {"results"}, 0);
  const std::string res = get(a, "results", "results");
  for (const char* t : {"sa", "alns", "alns-star", "base", "gc-alns", "L1-shift", "L2-closure", "gc-no-pricing",
                        "gc-no-shift", "gc-no-closure", "gc-no-twoday", "twoday-only"}) {
    try {
      const auto c = design::config(t, res);
      std::printf("%s\t%s\t%s\t%s\n", c.tag.c_str(), c.label.c_str(), c.method.c_str(), c.params.c_str());
    } catch (const std::exception& e) {
      std::printf("%s\t(%s)\n", t, e.what());
    }
  }
  const auto cs = design::tuningConfigs();
  for (size_t i = 0; i < cs.size(); ++i) std::printf("c%02zu\t%s\n", i, design::tuningParams(cs[i], false).c_str());
  return 0;
}

int cmdValidate(const Args& a) {
  allowOnly(a, {}, 2);
  Instance in;
  std::vector<Placement> s;
  if (!loadInstance(get(a, "_0", ""), in) || !readSchedule(get(a, "_1", ""), s)) throw std::runtime_error("cannot read");
  requireShape(in, s, get(a, "_1", ""));
  tx::Json j;
  j.beginObject();
  writeScore(j, validate(in, s), kDefaultBeta);
  j.endObject();
  std::printf("%s\n", j.text().c_str());
  return 0;
}

int cmdWindows(const Args& a) {
  allowOnly(a, {}, 2);
  Instance in;
  std::vector<Placement> s;
  if (!loadInstance(get(a, "_0", ""), in) || !readSchedule(get(a, "_1", ""), s)) throw std::runtime_error("cannot read");
  requireShape(in, s, get(a, "_1", ""));
  tx::Json j;
  j.beginObject();
  writeWindows(j, windowReport(in, s), kDefaultBeta);
  j.endObject();
  std::printf("%s\n", j.text().c_str());
  return 0;
}

/// How completely the closure selectors free their day(s) at the ruin sizes a run actually draws: k uniform in
/// [k_min, k_max] with k_max = max(k_min + 1, round(c sqrt(movable))).  For each selector, the share of draws
/// in which every movable class of the person on the chosen day(s) was removed (own), and in which the whole
/// set K of Propositions 5 and 6 was removed (full).
int cmdClosureCoverage(const Args& a) {
  allowOnly(a, {"kmin", "ksqrt", "draws", "seed"}, 2);
  Instance in;
  std::vector<Placement> s;
  if (!loadInstance(get(a, "_0", ""), in) || !readSchedule(get(a, "_1", ""), s)) throw std::runtime_error("cannot read");
  requireShape(in, s, get(a, "_1", ""));
  const int kmin = std::stoi(get(a, "kmin", "3"));
  const double c = std::stod(get(a, "ksqrt", "0.55"));
  const int kmax = std::max(kmin + 1, static_cast<int>(std::lround(c * std::sqrt(static_cast<double>(in.movable.size())))));
  const int draws = std::stoi(get(a, "draws", "300"));
  Rng rng(std::stoull(get(a, "seed", "1")));
  State st(in);
  st.setAll(s);
  st.flush();
  const int persons = in.nLecturers + in.nGroups;
  tx::Json j;
  j.beginObject().kv("instance", in.name).kv("kmin", kmin).kv("kmax", kmax).kv("draws", draws);
  for (int sel : {5, 6}) {
    long n = 0, ownFull = 0, allFull = 0, withGap = 0, ownFullGap = 0, allFullGap = 0, sameDay = 0;
    double sumV = 0, sumK = 0;
    for (int i = 0; i < draws; ++i) {
      const int k = kmin + static_cast<int>(rng.below(static_cast<uint32_t>(kmax - kmin + 1)));
      int e = -1, d = -1, d2 = -1;
      const std::vector<int> v = closureVictimsForTest(in, s, sel, k, 1000 + static_cast<uint64_t>(i), e, d, d2);
      if (v.empty() || e < 0 || e >= persons) continue;
      ++n;
      const BucketStat& b = st.stat(e, d);
      const bool gap = b.winNum || b.winDen;   // the focal person's source day has an idle bell
      withGap += gap ? 1 : 0;
      if (sel == 6 && d2 == d) ++sameDay;      // no other occupied day: the two-day selector reuses the day
      std::set<int> own, K;
      std::vector<int> days{d};
      if (sel == 6 && d2 != d && d2 >= 1) days.push_back(d2);
      for (int dd : days)
        for (int32_t x : st.members(e, dd)) {
          if (in.classes[x].movable) { own.insert(x); K.insert(x); }
          for (int32_t f : in.classes[x].staticEntities) {
            if (f == e || in.isAbstractEntity(f)) continue;
            for (int32_t y : st.members(f, dd))
              if (in.classes[y].movable) K.insert(y);
          }
        }
      const std::set<int> V(v.begin(), v.end());
      bool o = true, all = true;
      for (int x : own) o &= V.count(x) > 0;
      for (int x : K) all &= V.count(x) > 0;
      ownFull += o;
      allFull += all;
      if (gap) {
        ownFullGap += o;
        allFullGap += all;
      }
      sumV += static_cast<double>(v.size());
      sumK += static_cast<double>(K.size());
    }
    j.key(sel == 5 ? "one_day" : "two_day").beginObject();
    j.kv("draws", static_cast<int64_t>(n)).kv("with_gap", static_cast<int64_t>(withGap));
    j.kv("own_full", static_cast<int64_t>(ownFull)).kv("all_full", static_cast<int64_t>(allFull));
    j.kv("own_full_with_gap", static_cast<int64_t>(ownFullGap)).kv("all_full_with_gap", static_cast<int64_t>(allFullGap));
    j.kv("same_day", static_cast<int64_t>(sameDay));
    j.kv("mean_victims", n ? sumV / n : 0.0).kv("mean_closure_set", n ? sumK / n : 0.0).endObject();
  }
  j.endObject();
  std::printf("%s\n", j.text().c_str());
  return 0;
}

int cmdInfo(const Args& a) {
  allowOnly(a, {}, 1);
  Instance in;
  const std::string path = get(a, "_0", "");
  if (!loadInstance(path, in)) throw std::runtime_error("cannot read " + path);
  long fixed = 0, alt = 0, streams = 0;
  for (const auto& c : in.classes) {
    if (!c.movable) ++fixed;
    if (c.groups.size() > 1) ++streams;
    bool a2 = false;
    for (const auto& s : c.slots) a2 |= s.parity != Parity::Weekly;
    alt += a2;
  }
  tx::Json j;
  j.beginObject().kv("name", in.name).kv("classes", in.nClasses()).kv("movable", static_cast<int64_t>(in.movable.size()));
  j.kv("fixed", static_cast<int64_t>(fixed)).kv("multi_group", static_cast<int64_t>(streams));
  j.kv("alternate_week_capable", static_cast<int64_t>(alt));
  j.kv("lecturers", in.nLecturers).kv("groups", in.nGroups).kv("rooms", in.nRooms).kv("days", in.nDays);
  j.kv("kmax_gc", std::max(4, static_cast<int>(std::lround(0.55 * std::sqrt(static_cast<double>(in.movable.size()))))));
  std::vector<Placement> planted;
  const std::string stem = path.substr(0, path.size() - 3);
  if (readSchedule(stem + ".planted", planted) && planted.size() == in.classes.size()) {
    const Score s = validate(in, planted);
    j.kv("planted_hard", s.hard()).kv("planted_unplaced", s.unplaced).kv("planted_objective", s.objective(kDefaultBeta));
    const WindowReport w = windowReport(in, planted);
    j.kv("planted_pi7", w.pi7).kv("planted_pi8", w.pi8);
  }
  j.endObject();
  std::printf("%s\n", j.text().c_str());
  return 0;
}

// ---- the article's own checks ------------------------------------------------------------------

int check(bool ok, const std::string& what) {
  std::printf("  %s  %s\n", ok ? "PASS" : "FAIL", what.c_str());
  return ok ? 0 : 1;
}

/// Proposition 1(a,b) on I_m by enumeration: the complete schedules without hard violation are exactly
/// sigma_0..sigma_m, f(sigma_h) = f_1 > 0 for h < m and f(sigma_m) = 0, and from sigma_h exactly the
/// single moves of c_{h+1} down and c_h up are free of hard violations.
int checkHoleStructure(int m) {
  Instance in;
  {
    std::istringstream is(holesInstance(m));
    const std::string path = std::filesystem::temp_directory_path() / ("gcalns-holes-" + std::to_string(m) + ".tt");
    writeText(path, holesInstance(m));
    if (!loadInstance(path, in)) return check(false, "I_m instance reads back");
    std::filesystem::remove(path);
  }
  int bad = 0;
  std::set<int> feasibleMasks;
  double f1 = -1;
  for (int mask = 0; mask < (1 << m); ++mask) {   // bit i-1 set: c_i upper
    std::vector<Placement> s = holesSchedule(m, 0);
    for (int i = 1; i <= m; ++i) s[i].time = static_cast<int16_t>((mask >> (i - 1)) & 1 ? i + 1 : i);
    const Score sc = validate(in, s);
    if (sc.hard() == 0 && sc.clean() && sc.unplaced == 0) feasibleMasks.insert(mask);
  }
  // sigma_h has c_{h+1}..c_m upper: mask with bits h..m-1 set
  std::set<int> expected;
  for (int h = 0; h <= m; ++h) expected.insert(((1 << m) - 1) & ~((1 << h) - 1));
  bad += check(feasibleMasks == expected, "I_" + std::to_string(m) + ": the feasible complete schedules are exactly sigma_0..sigma_m");
  bool flat = true;
  for (int h = 0; h < m; ++h) {
    const double f = validate(in, holesSchedule(m, h)).objective(kDefaultBeta);
    if (f1 < 0) f1 = f;
    flat &= f > 0 && std::fabs(f - f1) < 1e-9;
  }
  flat &= validate(in, holesSchedule(m, m)).objective(kDefaultBeta) == 0;
  bad += check(flat, "I_" + std::to_string(m) + ": f(sigma_h) = f_1 > 0 for h < m, f(sigma_m) = 0 (f_1 = " +
                         std::to_string(static_cast<long>(f1)) + ")");
  bool moves = true;
  for (int h = 0; h <= m; ++h) {
    std::set<int> freeMoves;
    const auto base = holesSchedule(m, h);
    for (int i = 1; i <= m; ++i) {
      auto s = base;
      s[i].time = static_cast<int16_t>(s[i].time == i ? i + 1 : i);
      const Score sc = validate(in, s);
      if (sc.hard() == 0 && sc.clean()) freeMoves.insert(i);
    }
    std::set<int> want;
    if (h < m) want.insert(h + 1);
    if (h > 0) want.insert(h);
    moves &= freeMoves == want;
  }
  bad += check(moves, "I_" + std::to_string(m) + ": from sigma_h only c_{h+1} (down) and c_h (up) move without a clash");
  return bad;
}

/// Proposition 3 on I_m: the block shift alone, from the one-window start sigma_0, closes the window with
/// its first applied candidate, in every seed.
int checkShiftOnHoles(int m, const std::string& dir) {
  const std::string stem = dir + "/gcalns-check-holes-m" + std::to_string(m);
  writeText(stem + ".tt", holesInstance(m));
  Instance in;
  if (!loadInstance(stem + ".tt", in)) return check(false, "I_m reads back");
  const auto start = holesSchedule(m, 0);
  int closedFirst = 0, n = 0;
  double draws = 0;
  for (uint64_t seed = 1; seed <= 50; ++seed) {
    SearchOptions so;
    so.timeLimitMs = 10000;
    so.candidateLimit = 1;
    so.seed = seed;
    so.engine = "sa";
    so.progressSchedule = true;
    so.useMove = so.useSwap = so.useKempe = so.useChain = so.useLns = so.useRepack = so.useKopt = false;
    so.useDayFix = so.useWinFix = so.useRematch = so.useDeep = so.useKick = so.useFresh = false;
    so.useShift = so.shiftRepair = so.shiftPickWindowed = true;
    so.credit = Credit::Application;
    so.warmStart = &start;
    const SearchResult r = solve(in, so);
    const Score sc = validate(in, r.best);
    ++n;
    if (sc.hard() == 0 && sc.objective(kDefaultBeta) == 0 && r.candidates == 1) ++closedFirst;
    draws += static_cast<double>(r.draws);
  }
  std::filesystem::remove(stem + ".tt");
  char b[160];
  std::snprintf(b, sizeof b, "I_%d: one applied block shift closes the window from sigma_0 (%d of %d seeds; %.2f draws on average)",
                m, closedFirst, n, draws / n);
  return check(closedFirst == n, b);
}

/// Propositions 5 and 6 on the implementation: the victim sets the kernel's day-closure (selector 5) and
/// two-day-closure (selector 6) selectors draw on a schedule, with no limit on their size.  After the
/// victims are removed, (3) every class of B(e,d) can take any slot of its domain on day d without a
/// lecturer or group clash with a remaining movable class; (4a) the same on both days for the two-day
/// selector, and (4b) a class of B(e,d) moved to any slot of its domain on day d' never clashes with a
/// remaining movable class through e itself.
int checkClosure(const Instance& in, const std::vector<Placement>& sched) {
  State st(in);
  st.setAll(sched);
  st.flush();
  const int persons = in.nLecturers + in.nGroups;
  auto personsOf = [&](int c) {
    std::vector<int32_t> v;
    for (int32_t e : in.classes[c].staticEntities)
      if (e < persons) v.push_back(e);
    return v;
  };
  // would class c at slot s clash, through a person in `via` (all persons of c when empty), with placed x?
  auto clashes = [&](int c, const Slot& s, int x, int via) {
    const Placement& px = sched[x];
    if (!px.placed() || px.day != s.day || x == c) return false;
    bool common = false;
    for (int32_t e : personsOf(c))
      if (via < 0 || e == via)
        for (int32_t f : personsOf(x)) common |= e == f;
    if (!common) return false;
    bool week = false;
    for (int w = 1; w <= 2; ++w) week |= inWeek(s.parity, w) && inWeek(px.parity, w);
    if (!week) return false;
    return !(in.maskOf(s.time, st.durationIdx(c)) & in.maskOf(px.time, st.durationIdx(x))).empty();
  };
  long draws[2] = {0, 0}, viol3 = 0, viol4a = 0, viol4b = 0, notOwn = 0, withWindow = 0;
  for (int sel : {5, 6}) {
    for (uint64_t seed = 1; seed <= 150; ++seed) {
      int e = -1, d = -1, d2 = -1;
      const std::vector<int> v = closureVictimsForTest(in, sched, sel, 1 << 30, seed, e, d, d2);
      if (v.empty() || e < 0 || e >= persons) continue;
      ++draws[sel - 5];
      const BucketStat& b = st.stat(e, d);
      withWindow += (b.winNum || b.winDen) ? 1 : 0;
      const std::set<int> V(v.begin(), v.end());
      std::vector<int> days{d};
      if (sel == 6 && d2 != d) days.push_back(d2);
      for (int dd : days)
        for (int32_t c : st.members(e, dd)) {
          if (!in.classes[c].movable) continue;
          if (!V.count(c)) ++notOwn;
          for (const Slot& s : in.classes[c].slots) {
            if (s.day != dd) continue;
            for (int32_t x : in.movable)
              if (!V.count(x) && clashes(c, s, x, -1)) ++(sel == 5 ? viol3 : viol4a);
          }
        }
      if (sel == 6 && d2 != d)
        for (int32_t c : st.members(e, d)) {
          if (!in.classes[c].movable) continue;
          for (const Slot& s : in.classes[c].slots) {
            if (s.day != d2) continue;
            for (int32_t x : in.movable)
              if (!V.count(x) && clashes(c, s, x, e)) ++viol4b;
          }
        }
    }
  }
  int bad = 0;
  char b[200];
  std::snprintf(b, sizeof b, "Proposition 5 on %s: %ld day-closure victim sets, every own class removed, no clash on day d (%ld of %ld buckets with an idle period)",
                in.name.c_str(), draws[0], withWindow, draws[0] + draws[1]);
  bad += check(draws[0] > 50 && viol3 == 0 && notOwn == 0, b);
  std::snprintf(b, sizeof b, "Proposition 6 on %s: %ld two-day victim sets, no clash on either day (a), e never blocks a transfer (b)",
                in.name.c_str(), draws[1]);
  bad += check(draws[1] > 50 && viol4a == 0 && viol4b == 0, b);
  if (viol3 || viol4a || viol4b || notOwn)
    std::printf("    violations: P3 %ld, P4a %ld, P4b %ld, own classes kept %ld\n", viol3, viol4a, viol4b, notOwn);
  return bad;
}

/// The reported objective f and the search surrogate f~ on hand-computable half-week cases.  One group,
/// 5-minute bells and classes.  Day 1: a weekly class at bell 0, an odd-week class at bell 2 and an
/// even-week class at bell 1, so the group has one idle bell in the odd week only (Pi_8 = 1/2).  With a
/// second day holding classes at bells 0 and 2 in both weeks, Pi_8 = 1/2 + 1 = 3/2.  Each class has its own
/// lecturer and room, so no other counter moves.  Expected: f = 20 round(Pi_8)^2 (round half away from zero)
/// and f~ = 20 Pi_8^2, i.e. (f, f~) = (20, 5) and (80, 45).
int checkObjectiveFixture(const std::string& dir) {
  int bad = 0;
  for (int variant = 0; variant < 2; ++variant) {
    struct C { int day, bell, parity; };
    std::vector<C> cs = {{1, 0, 0}, {1, 2, 1}, {1, 1, 2}};
    if (variant == 1) { cs.push_back({2, 0, 0}); cs.push_back({2, 2, 0}); }
    const int n = static_cast<int>(cs.size()), L = n, g = L, nb = 3;
    std::ostringstream o;
    o << "tt-instance 1\nname objective-fixture\ndays 5\ntimes " << nb << "\n";
    for (int b = 0; b < nb; ++b) o << 480 + 5 * b << " 0\n";
    o << "buildings 1\n0\ncommute 0\nabstract_travel 0\nrooms " << n << "\n";
    for (int r = 0; r < n; ++r) o << "0 100\n";
    o << "abstract 0\nlecturers " << L << "\ngroups 1\nmax_per_day " << L + 1 << "\n";
    for (int i = 0; i <= L; ++i) o << (i ? " " : "") << 10;
    o << "\nroom_blocked 0\nclasses " << n << "\n";
    for (int i = 0; i < n; ++i)
      o << "1 0 5 20 -1\n  L 1 " << i << "\n  G 1 " << g << "\n  S 1 " << cs[i].day << " " << cs[i].bell << " "
        << cs[i].parity << "\n  R 1 " << i << "\n";
    const std::string path = dir + "/gcalns-objective-fixture.tt";
    writeText(path, o.str());
    Instance in;
    if (!loadInstance(path, in)) return check(false, "objective fixture reads back");
    std::filesystem::remove(path);
    std::vector<Placement> sched;
    for (int i = 0; i < n; ++i)
      sched.push_back(Placement{static_cast<int8_t>(cs[i].day), static_cast<int16_t>(cs[i].bell),
                                static_cast<Parity>(cs[i].parity), i});
    const Score sc = validate(in, sched);
    State st(in);
    st.setAll(sched);
    st.flush();
    const double wantPi = variant == 0 ? 0.5 : 1.5, wantF = variant == 0 ? 20 : 80, wantS = variant == 0 ? 5 : 45;
    const bool ok = sc.hard() == 0 && sc.unplaced == 0 && sc.pi[kGroupWindow] == wantPi && sc.pi[kLecturerWindow] == 0 &&
                    sc.objective(kDefaultBeta) == wantF && st.objective() == wantF && st.surrogate() == wantS &&
                    st.term(kGroupWindow) == wantPi;
    char b[200];
    std::snprintf(b, sizeof b, "half-week objective fixture %d: Pi_8 = %.1f, reported f = %.0f (validator) / %.0f (evaluator), surrogate %.2f",
                  variant + 1, sc.pi[kGroupWindow], sc.objective(kDefaultBeta), st.objective(), st.surrogate());
    bad += check(ok, b);
  }
  return bad;
}

/// Proposition 2: the marginal price w = beta (2 Pi + 1/2) of a half idle period, against the exact change of
/// beta Pi^2, on a grid of states and changes.
int checkPricing() {
  double worst = 0;
  bool ok = true;
  for (double beta : {5.0, 20.0})
    for (int twoPi = 0; twoPi <= 400; ++twoPi)
      for (int twoDelta = -6; twoDelta <= 6; ++twoDelta) {
        const double pi = twoPi / 2.0, delta = twoDelta / 2.0;
        if (pi + delta < 0) continue;
        const double exact = beta * ((pi + delta) * (pi + delta) - pi * pi);
        const double priced = beta * (2 * pi + 0.5) * delta;
        const double err = exact - priced;
        ok &= std::fabs(err - beta * delta * (delta - 0.5)) < 1e-9;
        if (twoDelta == 0 || twoDelta == 1) ok &= std::fabs(err) < 1e-9;
        worst = std::max(worst, std::fabs(err));
      }
  return check(ok, "Proposition 2: Delta f - w delta = beta delta (delta - 1/2), exact for delta in {0, 1/2}");
}

/// Every named configuration reads every parameter it is given, and switches on exactly the components
/// its name says: a few hundred candidates on a development instance, operator and selector counts.
int checkConfigs(const Instance& in, const std::string& resultsDir) {
  int bad = 0;
  std::vector<design::Config> cs;
  for (const char* t : {"sa", "alns", "base", "gc-alns", "L1-shift", "L2-closure", "gc-no-pricing", "gc-no-shift",
                        "gc-no-closure", "gc-no-twoday", "twoday-only"})
    cs.push_back(design::config(t, resultsDir));
  const auto tune = design::tuningConfigs();
  for (size_t i = 0; i < tune.size(); ++i)
    for (int arm = 0; arm < 2; ++arm)
      cs.push_back({"c" + std::to_string(i) + (arm ? "-gc" : "-plain"), "", "alns", design::tuningParams(tune[i], arm == 1)});
  for (const auto& c : cs) {
    tx::Params p;
    p.parseList(c.params);
    tx::Budget b;
    b.timeMs = 20000;
    b.candidates = c.method == "sa" ? 2000 : 400;
    const tx::Outcome o = tx::runMethod(c.method, in, b, 1, p, 0);
    const bool used = o.ok && p.unused().empty();
    auto has = [&](const std::string& key) { return c.params.find(key) != std::string::npos; };
    auto opDraws = [&](int op) { return op < static_cast<int>(o.ops.size()) ? o.ops[op].draws : 0; };
    auto selDraws = [&](int s) { return s < static_cast<int>(o.selectors.size()) ? o.selectors[s].draws : 0; };
    bool consistent = true;
    if (c.method == "sa") {
      consistent = opDraws(kRuin) == 0 && opDraws(kShift) == 0 && opDraws(kMove) > 0;
    } else {
      consistent &= (opDraws(kShift) > 0) == has("shift=1");
      consistent &= (selDraws(kSelDayClosure) > 0) == has("closure=1");
      consistent &= (selDraws(kSelTwoDayClosure) > 0) == has("twoDay=");
      consistent &= opDraws(kMove) == 0 && opDraws(kRuin) > 0;
    }
    if (!used || !consistent) {
      std::printf("    %s: ok %d unused %zu consistent %d (%s)\n", c.tag.c_str(), o.ok, p.unused().size(), consistent,
                  o.error.c_str());
      ++bad;
    }
  }
  check(bad == 0, std::to_string(cs.size()) + " configurations read every parameter and switch on exactly their components");
  return bad;
}

/// Stop precedence: a run that reaches the optimum on the last candidate its budget allows reports
/// "optimum", not "candidates". On I_4 from sigma_3 with budgets of 1 to 3 candidates, every run whose
/// final schedule is optimal must say so, and at least one such run must occur.
int checkStopPrecedence() {
  const int m = 4;
  Instance in;
  const std::string path = std::filesystem::temp_directory_path() / "gcalns-holes-stop.tt";
  writeText(path, holesInstance(m));
  if (!loadInstance(path, in)) return check(false, "I_4 instance reads back");
  std::filesystem::remove(path);
  const std::vector<Placement> start = holesSchedule(m, m - 1);
  int optimal = 0, mislabelled = 0;
  for (const char* cfg : {"alns", "sa"})
    for (int cap = 1; cap <= 3; ++cap)
      for (uint64_t seed = 1; seed <= 20; ++seed) {
        tx::Params p;
        p.parseList(design::config(cfg, "results").params);
        tx::Budget b;
        b.timeMs = 60000;
        b.candidates = cap;
        tx::Context ctx;
        ctx.warmStart = &start;
        const tx::Outcome o = tx::runMethod(design::config(cfg, "results").method, in, b, seed, p, 0, ctx);
        const Score sc = validate(in, o.best);
        if (sc.hard() == 0 && sc.unplaced == 0 && sc.objective(kDefaultBeta) == 0) {
          ++optimal;
          const auto it = o.stats.find("stop_reason");
          if (it == o.stats.end() || it->second != 2) ++mislabelled;
        }
      }
  return check(optimal > 0 && mislabelled == 0,
               "a run that reaches the optimum within its candidate budget reports stop reason \"optimum\" (" +
                   std::to_string(optimal) + " such runs on I_4 with budgets of 1-3 candidates)");
}

/// Same seed, same candidate budget: the same schedule, twice.
int checkDeterminism(const Instance& in, const std::string& resultsDir) {
  const auto c = design::config("gc-alns", resultsDir);
  std::vector<Placement> first;
  bool same = true;
  for (int rep = 0; rep < 2; ++rep) {
    tx::Params p;
    p.parseList(c.params);
    tx::Budget b;
    b.timeMs = 60000;
    b.candidates = 3000;
    const tx::Outcome o = tx::runMethod("alns", in, b, 42, p, 0);
    if (rep == 0) first = o.best;
    else same = o.best == first;
  }
  return check(same, "GC-ALNS under a candidate budget is deterministic (same seed, same schedule)");
}

int cmdSelftest(const Args& a) {
  allowOnly(a, {"data", "results", "scratch"}, 0);
  const std::string data = get(a, "data", "data");
  const std::string results = get(a, "results", "results");
  const std::string scratch = get(a, "scratch", std::filesystem::temp_directory_path().string());
  int bad = 0;
  std::printf("kernel self-test (planted feasibility, format round trip, evaluator against validator):\n");
  bad += runSelfTest(scratch) != 0;
  std::printf("the propositions of the article:\n");
  for (int m : {3, 6, 10}) bad += checkHoleStructure(m);
  for (int m : {4, 16, 64}) bad += checkShiftOnHoles(m, scratch);
  bad += checkPricing();
  bad += checkObjectiveFixture(scratch);
  bad += checkStopPrecedence();
  Instance dev;
  const std::string devPath = data + "/dev/fpmi-3.tt";
  if (!loadInstance(devPath, dev)) {
    std::printf("  FAIL  %s is missing: run `gcalns instances` first\n", devPath.c_str());
    return 1;
  }
  for (const std::string name : {"dev/fpmi-3", "test/multi4-11"}) {
    Instance in;
    std::vector<Placement> planted;
    if (!loadInstance(data + "/" + name + ".tt", in) || !readSchedule(data + "/" + name + ".planted", planted)) {
      bad += check(false, name + " is readable");
      continue;
    }
    bad += checkClosure(in, planted);
  }
  std::printf("the configurations of the experiments:\n");
  bad += checkConfigs(dev, results);
  bad += checkDeterminism(dev, results);
  std::printf("selftest: %s\n", bad ? "FAILED" : "all checks passed");
  return bad ? 1 : 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: gcalns instances|selftest|plan|run|configs|experiments|validate|windows|info ...\n");
    return 1;
  }
  const std::string cmd = argv[1];
  try {
    const Args a = parseArgs(argc, argv, 2);
    if (cmd == "instances") return cmdInstances(a);
    if (cmd == "selftest") return cmdSelftest(a);
    if (cmd == "plan") return cmdPlan(a);
    if (cmd == "run") return cmdRun(a);
    if (cmd == "configs") return cmdConfigs(a);
    if (cmd == "experiments") {
      for (const auto& [k, v] : design::experimentList()) std::printf("%s\t%s\n", k.c_str(), v.c_str());
      return 0;
    }
    if (cmd == "validate") return cmdValidate(a);
    if (cmd == "windows") return cmdWindows(a);
    if (cmd == "info") return cmdInfo(a);
    if (cmd == "closure-coverage") return cmdClosureCoverage(a);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "error: %s\n", e.what());
    return 1;
  }
  std::fprintf(stderr, "unknown command %s\n", cmd.c_str());
  return 1;
}
