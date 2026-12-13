#include "design.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>

#include "core/rng.hpp"

namespace design {

// ---- instances --------------------------------------------------------------------------------

const std::vector<InstanceSpec>& instances() {
  static const std::vector<InstanceSpec> v = [] {
    std::vector<InstanceSpec> s;
    auto fac = [&](const std::string& stem, const std::string& f, int seed, const std::string& role) {
      s.push_back({stem, "faculty", f, 0, seed, 60000, role});
    };
    // development instances: the only ones Experiment 0 (configuration search) sees
    fac("dev/fpmi-3", "ФПМіІ", 3, "dev");
    fac("dev/flf-3", "ФлФ", 3, "dev");
    fac("dev/ekf-3", "ЕкФ", 3, "dev");
    fac("dev/bf-3", "БФ", 3, "dev");
    s.push_back({"dev/multi4-3", "multi", "", 4, 3, 120000, "dev"});
    // test instances: generator seeds 11 and 12, used by no design decision.  Six faculties of the four
    // archetypes, two faculties of no earlier development set, four multi-faculty groups, two universities
    fac("test/fpmi-11", "ФПМіІ", 11, "test");
    fac("test/flf-11", "ФлФ", 11, "test");
    fac("test/khf-11", "ХФ", 11, "test");
    fac("test/fkm-11", "ФКМ", 11, "test");
    fac("test/ekf-11", "ЕкФ", 11, "test");
    fac("test/bf-11", "БФ", 11, "test");
    fac("test/fekt-11", "ФЕКТ", 11, "test");
    fac("test/yuf-11", "ЮФ", 11, "test");
    for (int seed : {11, 12})
      for (int k : {4, 6})
        s.push_back({"test/multi" + std::to_string(k) + "-" + std::to_string(seed), "multi", "", k, seed, 120000, "test"});
    for (int seed : {11, 12})
      s.push_back({"test/univ-" + std::to_string(seed), "university", "", 0, seed, 300000, "test"});
    // the window-migration family I_m (Proposition 1)
    for (int m : {4, 8, 16, 32, 48, 64})
      s.push_back({"holes/holes-m" + std::to_string(m), "holes", "", 0, m, 120000, "holes"});
    return s;
  }();
  return v;
}

const InstanceSpec& instanceByName(const std::string& name) {
  for (const auto& s : instances())
    if (s.name() == name) return s;
  throw std::runtime_error("unknown instance " + name);
}

// ---- configurations ---------------------------------------------------------------------------

// theta_GC: the shared ALNS parameters of GC-ALNS.  `lnsMax=16` is read but overridden by lnsSqrt
// (k_max = round(0.55 sqrt(movable classes))); it is kept so that the parameter list is exactly the
// one GC-ALNS was frozen with.
const char* kSharedGC =
    "decay=0.95,kopt=1,lnsMax=16,lnsMin=3,lnsSqrt=0.55,order=2,polish=0,rescue=1,rescueRuin=0.05,"
    "saFinal=0.00003,saT0=0.0003";

const std::map<std::string, std::string> kComponents = {
    {"pricing", "aligned=1"},
    {"shift", "shift=1,shiftRepair=1,shiftPick=1"},
    {"closure", "closure=1"},
    {"twoday", "twoDay=0.5"},
};

namespace {

std::string join(const std::vector<std::string>& parts) {
  std::string s;
  for (const auto& p : parts) {
    if (p.empty()) continue;
    if (!s.empty()) s += ",";
    s += p;
  }
  return s;
}

std::string withComponents(const std::vector<std::string>& names) {
  std::vector<std::string> parts{kSharedGC};
  for (const auto& n : names) parts.push_back(kComponents.at(n));
  return join(parts);
}

const std::vector<std::string> kAll = {"pricing", "shift", "closure", "twoday"};

std::vector<std::string> without(const std::string& drop) {
  std::vector<std::string> v;
  for (const auto& n : kAll)
    if (n != drop) v.push_back(n);
  return v;
}

}  // namespace

Config config(const std::string& tag, const std::string& resultsDir) {
  if (tag == "sa") return {tag, "SA", "sa", "saFinal=0.001,saT0=0.001"};
  if (tag == "alns") return {tag, "ALNS", "alns", "decay=0.9,lnsMax=20,saFinal=0.001,saT0=0.001"};
  if (tag == "gc-alns") return {tag, "GC-ALNS", "alns", withComponents(kAll)};
  if (tag == "base") return {tag, "ALNS(theta_GC)", "alns", withComponents({})};
  if (tag == "L1-shift") return {tag, "+shift", "alns", withComponents({"shift"})};
  if (tag == "L2-closure") return {tag, "+shift+closure", "alns", withComponents({"shift", "closure"})};
  if (tag == "twoday-only") return {tag, "ALNS(theta_GC) + two-day closure", "alns", withComponents({"twoday"})};
  for (const auto& n : kAll)
    if (tag == "gc-no-" + n) return {tag, "GC-ALNS without " + n, "alns", withComponents(without(n))};
  if (tag == "alns-star") {
    const std::string path = resultsDir + "/E0-tune/selected.tsv";
    std::ifstream f(path);
    std::string line;
    while (std::getline(f, line)) {
      std::istringstream ls(line);
      std::string k, v;
      std::getline(ls, k, '\t');
      std::getline(ls, v, '\t');
      if (k == "alns-star" && !v.empty()) return {tag, "ALNS*", "alns", v};
    }
    throw std::runtime_error("ALNS* is the result of Experiment 0: " + path +
                             " is missing or has no alns-star line (run E0 and scripts/select_tuned.py first)");
  }
  throw std::runtime_error("unknown configuration " + tag);
}

// ---- Experiment 0: configuration search ------------------------------------------------------

std::vector<std::map<std::string, std::string>> tuningConfigs() {
  using M = std::map<std::string, std::string>;
  // kmax: a fixed largest ruin, or one growing with the instance (sqrt rule)
  const std::vector<std::pair<std::string, std::vector<std::string>>> space = {
      {"saT0", {"0.0001", "0.0003", "0.001"}},
      {"saFinal", {"0.00003", "0.0001", "0.0003", "0.001"}},
      {"lnsMin", {"3", "4", "6"}},
      {"kmax", {"8", "12", "16", "20", "s0.4", "s0.55", "s0.8"}},
      {"decay", {"0.9", "0.95", "0.98"}},
      {"kopt", {"0", "1"}},
      {"order", {"0", "2", "4"}},
      {"polish", {"0", "1"}},
      {"rescueRuin", {"0", "0.05"}},
  };
  std::vector<M> out;
  out.push_back(M{{"saT0", "0.0003"}, {"saFinal", "0.00003"}, {"lnsMin", "3"}, {"kmax", "s0.55"}, {"decay", "0.95"},
                  {"kopt", "1"}, {"order", "2"}, {"polish", "0"}, {"rescueRuin", "0.05"}, {"rescue", "1"}});
  out.push_back(M{{"saT0", "0.001"}, {"saFinal", "0.001"}, {"lnsMin", "6"}, {"kmax", "20"}, {"decay", "0.9"},
                  {"kopt", "1"}, {"order", "0"}, {"polish", "0"}, {"rescueRuin", "0"}, {"rescue", "0"}});
  tt::Rng rng(20261128);
  while (out.size() < 20) {
    M c;
    for (const auto& [k, vals] : space) c[k] = vals[rng.below(static_cast<uint32_t>(vals.size()))];
    c["rescue"] = "1";
    if (std::find(out.begin(), out.end(), c) == out.end()) out.push_back(c);
  }
  return out;
}

std::string tuningParams(const std::map<std::string, std::string>& c, bool withGap) {
  std::vector<std::string> parts;
  for (const auto& [k, v] : c) {
    if (k == "kmax") {
      if (v[0] == 's') parts.push_back("lnsMax=16,lnsSqrt=" + v.substr(1));
      else parts.push_back("lnsMax=" + v);
    } else {
      parts.push_back(k + "=" + v);
    }
  }
  if (withGap)
    for (const auto& n : kAll) parts.push_back(kComponents.at(n));
  return join(parts);
}

// ---- experiments ------------------------------------------------------------------------------

const std::vector<std::pair<std::string, std::string>>& experimentList() {
  static const std::vector<std::pair<std::string, std::string>> v = {
      {"E0-tune", "configuration search with equal effort: 20 shared configurations, without and with the gap components"},
      {"E1-compare", "main comparison: SA, ALNS, ALNS*, GC-ALNS on 14 test instances, 10 runs"},
      {"E2-ablation", "ladder and leave-one-out of the four gap-closing components, 10 test instances, 10 runs"},
      {"E2x-twoday-only", "exploratory, added after review: ALNS(theta_GC) with the two-day closure alone, E2's instances and seeds"},
      {"E3-weights", "dose-response: gap weights scaled by 0, 1/4 and 4; base, GC-ALNS and GC-ALNS without pricing, 8 faculties"},
      {"E4-holes", "window migration on I_m, m = 4..64, from the one-window start"},
      {"E5-budget", "budget response on univ-11: 75, 150, 600 and 1200 s (300 s is in E1)"},
      {"E6-itc", "transfer to ITC-2007 (no idle-time term): base and GC-ALNS, 21 instances"},
      {"E6x-itc-pricing", "exploratory, added after E6: GC-ALNS without pricing on ITC-2007, the same runs as E6"},
  };
  return v;
}

namespace {

std::string seedName(int s) {
  char b[16];
  std::snprintf(b, sizeof b, "s%02d.json", s);
  return b;
}

std::vector<const InstanceSpec*> byRole(const std::string& role) {
  std::vector<const InstanceSpec*> v;
  for (const auto& s : instances())
    if (s.role == role) v.push_back(&s);
  return v;
}

std::vector<const InstanceSpec*> testFaculties() {
  std::vector<const InstanceSpec*> v;
  for (const auto* s : byRole("test"))
    if (s->profile == "faculty") v.push_back(s);
  return v;
}

std::string fmtScale(double g) {
  std::ostringstream o;
  o << g;
  return "g" + o.str();
}

}  // namespace

std::vector<Job> plan(const std::string& exp, const std::string& dataDir, const std::string& resultsDir, bool quick) {
  std::vector<Job> jobs;
  const std::string runs = resultsDir + "/runs/" + exp + "/";
  const long div = quick ? 10 : 1;
  auto seeds = [&](int n) {
    std::vector<int> v;
    for (int s = 1; s <= (quick ? std::min(n, 2) : n); ++s) v.push_back(s);
    return v;
  };
  auto job = [&](const InstanceSpec& in, const Config& c, int seed, const std::string& sub) {
    Job j;
    j.out = runs + in.name() + "/" + sub + c.tag + "/" + seedName(seed);
    j.instance = dataDir + "/" + in.stem + ".tt";
    j.method = c.method;
    j.seed = seed;
    j.timeMs = in.timeMs / div;
    j.params = c.params;
    return j;
  };

  if (exp == "E0-tune") {
    const auto cs = tuningConfigs();
    const std::vector<int> tuneSeeds = quick ? std::vector<int>{201} : std::vector<int>{201, 202, 203};
    for (int s : tuneSeeds)
      for (size_t ci = 0; ci < (quick ? 3 : cs.size()); ++ci)
        for (const auto* in : byRole("dev"))
          for (int arm = 0; arm < 2; ++arm) {
            char tag[32];
            std::snprintf(tag, sizeof tag, "c%02zu", ci);
            Job j;
            j.out = runs + in->name() + "/" + (arm ? "gc" : "plain") + "/" + tag + "/s" + std::to_string(s) + ".json";
            j.instance = dataDir + "/" + in->stem + ".tt";
            j.method = "alns";
            j.seed = s;
            j.timeMs = in->timeMs / div;
            j.params = tuningParams(cs[ci], arm == 1);
            jobs.push_back(j);
          }
  } else if (exp == "E1-compare") {
    std::vector<Config> cs;
    for (const char* t : {"sa", "alns", "alns-star", "gc-alns"}) cs.push_back(config(t, resultsDir));
    for (int s : seeds(10))
      for (const auto* in : byRole("test"))
        for (const auto& c : cs) {
          Job j = job(*in, c, s, "");
          j.saveSchedule = true;
          jobs.push_back(j);
        }
  } else if (exp == "E2-ablation") {
    std::vector<const InstanceSpec*> ins = testFaculties();
    ins.push_back(&instanceByName("multi4-11"));
    ins.push_back(&instanceByName("multi6-11"));
    std::vector<Config> cs;
    for (const char* t : {"base", "L1-shift", "L2-closure", "gc-no-pricing", "gc-no-shift", "gc-no-closure", "gc-no-twoday"})
      cs.push_back(config(t, resultsDir));
    for (int s : seeds(10))
      for (const auto* in : ins)
        for (const auto& c : cs) jobs.push_back(job(*in, c, s, ""));
  } else if (exp == "E2x-twoday-only") {
    std::vector<const InstanceSpec*> ins = testFaculties();
    ins.push_back(&instanceByName("multi4-11"));
    ins.push_back(&instanceByName("multi6-11"));
    const Config c = config("twoday-only", resultsDir);
    for (int s : seeds(10))
      for (const auto* in : ins) jobs.push_back(job(*in, c, s, ""));
  } else if (exp == "E3-weights") {
    const std::vector<Config> cs = {config("base", resultsDir), config("gc-alns", resultsDir),
                                    config("gc-no-pricing", resultsDir)};
    for (int s : seeds(10))
      for (double g : {0.0, 0.25, 4.0})
        for (const auto* in : testFaculties())
          for (const auto& c : cs) {
            Job j = job(*in, c, s, fmtScale(g) + "/");
            j.gapScale = g;
            jobs.push_back(j);
          }
  } else if (exp == "E4-holes") {
    std::vector<Config> cs;
    for (const char* t : {"sa", "alns", "base", "gc-alns", "gc-no-shift"}) cs.push_back(config(t, resultsDir));
    for (const auto* in : byRole("holes")) {
      const long m = in->seed;
      if (quick && m > 16) continue;
      for (int s : seeds(10))
        for (const auto& c : cs) {
          Job j = job(*in, c, s, "");
          j.timeMs = in->timeMs;
          j.candidates = 40 * m * m * m;
          j.init = dataDir + "/" + in->stem + ".h0";
          jobs.push_back(j);
        }
    }
  } else if (exp == "E5-budget") {
    const InstanceSpec* u = &instanceByName("univ-11");
    std::vector<Config> cs;
    for (const char* t : {"alns", "alns-star", "gc-alns"}) cs.push_back(config(t, resultsDir));
    for (int s : seeds(5))
      for (long t : {75000L, 150000L, 600000L, 1200000L})
        for (const auto& c : cs) {
          Job j = job(*u, c, s, "t" + std::to_string(t / 1000) + "/");
          j.timeMs = t / div;
          jobs.push_back(j);
        }
  } else if (exp == "E6-itc" || exp == "E6x-itc-pricing") {
    const std::vector<Config> cs = exp == "E6-itc"
                                       ? std::vector<Config>{config("base", resultsDir), config("gc-alns", resultsDir)}
                                       : std::vector<Config>{config("gc-no-pricing", resultsDir)};
    // The 21 files are third-party data (data/itc2007/README.md). A plan with some of them missing would be an
    // incomplete design, so a missing file is an error, never a silently shorter plan.
    std::string missing;
    for (int k = 1; k <= 21; ++k) {
      char name[16];
      std::snprintf(name, sizeof name, "comp%02d", k);
      if (!std::filesystem::exists(dataDir + "/itc2007/" + name + ".ctt")) missing += std::string(missing.empty() ? "" : ", ") + name;
    }
    if (!missing.empty())
      throw std::runtime_error(exp + " needs the ITC-2007 files " + missing + ".ctt in " + dataDir +
                               "/itc2007/ (third-party data; see data/itc2007/README.md)");
    for (int s : seeds(5))
      for (int k = 1; k <= 21; ++k) {
        char name[16];
        std::snprintf(name, sizeof name, "comp%02d", k);
        const std::string path = dataDir + "/itc2007/" + name + ".ctt";
        for (const auto& c : cs) {
          Job j;
          j.out = runs + name + "/" + c.tag + "/" + seedName(s);
          j.instance = path;
          j.method = c.method;
          j.seed = s;
          j.timeMs = 120000 / div;
          j.params = c.params;
          jobs.push_back(j);
        }
      }
  } else {
    throw std::runtime_error("unknown experiment " + exp);
  }
  return jobs;
}

}  // namespace design
