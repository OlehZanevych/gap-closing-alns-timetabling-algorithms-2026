// The experimental design of the article, in one place: the instances, the named configurations,
// and the jobs of every experiment.  Nothing an experiment runs is decided anywhere else.
#pragma once

#include <map>
#include <string>
#include <vector>

namespace design {

/// One generated instance: where it is written (relative to the data directory), how it is made,
/// and the time budget every experiment gives it.
struct InstanceSpec {
  std::string stem;       ///< e.g. "test/fpmi-11"
  std::string profile;    ///< faculty | multi | university | holes
  std::string faculty;    ///< for the faculty profile (abbreviation from faculties.csv)
  int nFaculties = 0;     ///< for the multi profile
  int seed = 0;           ///< generator seed; for holes, m
  long timeMs = 0;        ///< the budget of a run on it
  std::string role;       ///< dev | test | holes
  std::string name() const { return stem.substr(stem.rfind('/') + 1); }
};

const std::vector<InstanceSpec>& instances();
const InstanceSpec& instanceByName(const std::string& name);

/// A named configuration of one of the two methods.
struct Config {
  std::string tag;        ///< directory name in the results: alns, alns-star, gc-alns, ...
  std::string label;      ///< as the article names it
  std::string method;     ///< sa | alns
  std::string params;     ///< key=value list passed to the method
};

/// The shared parameters of GC-ALNS (theta_GC) and the four gap-closing components.
extern const char* kSharedGC;
extern const std::map<std::string, std::string> kComponents;   ///< pricing, shift, closure, twoday

/// Every fixed configuration, by tag.  ALNS* is not among them: it is the result of Experiment 0 and
/// is read from <results>/E0-tune/selected.tsv by config("alns-star", results).
Config config(const std::string& tag, const std::string& resultsDir);

/// The configuration list of Experiment 0 (index 0 = theta_GC, 1 = the original ALNS, 2.. random).
std::vector<std::map<std::string, std::string>> tuningConfigs();
std::string tuningParams(const std::map<std::string, std::string>& c, bool withComponents);

/// One run: everything the runner needs, and where its record goes.
struct Job {
  std::string out;        ///< results/runs/<exp>/.../sNN.json
  std::string instance;   ///< path of the .tt or .ctt file
  std::string method;
  int seed = 1;
  long timeMs = 0;
  long candidates = 0;
  std::string params;
  double gapScale = 1;    ///< multiplies beta_7 and beta_8 (Experiment 3)
  std::string init;       ///< warm start schedule (Experiment 4)
  long sampleMs = 0;      ///< trajectory sampling (Experiment 5)
  long sampleCandidates = 0;
  bool saveSchedule = false;
};

/// The experiments, in the order run_all.sh runs them.
const std::vector<std::pair<std::string, std::string>>& experimentList();

/// The jobs of one experiment.  `quick` gives a reduced design (fewer seeds, budgets / 10) for a smoke
/// test.  Throws when the experiment depends on a result that is missing (ALNS* before E0).
std::vector<Job> plan(const std::string& exp, const std::string& dataDir, const std::string& resultsDir, bool quick);

}  // namespace design
