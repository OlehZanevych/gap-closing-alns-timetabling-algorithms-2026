#include "lnu_gen.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <map>
#include <numeric>
#include <set>
#include <sstream>
#include <stdexcept>

#include "../core/rng.hpp"

namespace lnu {

using tt::ClassSpec;
using tt::Parity;
using tt::PlaceKind;
using tt::Rng;
using tt::Slot;

const char* classTypeName(ClassType t) {
  switch (t) {
    case ClassType::Lecture: return "lecture";
    case ClassType::Practical: return "practical";
    case ClassType::Lab: return "lab";
    case ClassType::Elective: return "elective";
    case ClassType::Language: return "language";
    case ClassType::Sport: return "sport";
  }
  return "?";
}

namespace {

// ---------------------------------------------------------------------------------------------
// Calibration data
// ---------------------------------------------------------------------------------------------

/// A minimal CSV reader: comma-separated, double quotes around fields that contain commas.
std::vector<std::vector<std::string>> readCsv(const std::string& path) {
  std::ifstream f(path);
  if (!f) throw std::runtime_error("cannot read calibration file " + path);
  std::vector<std::vector<std::string>> rows;
  std::string line;
  bool header = true;
  while (std::getline(f, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty()) continue;
    std::vector<std::string> row;
    std::string cur;
    bool q = false;
    for (char ch : line) {
      if (ch == '"') q = !q;
      else if (ch == ',' && !q) { row.push_back(cur); cur.clear(); }
      else cur += ch;
    }
    row.push_back(cur);
    if (header) { header = false; continue; }
    rows.push_back(row);
  }
  return rows;
}

struct Campus {
  std::vector<std::string> buildingName;      ///< index = building id - 1
  std::vector<int32_t> travel;                ///< directed minutes, n x n
  std::vector<int> mainBells, sportBells;     ///< start minutes
  struct Fac { std::string abbr, name; int building; };
  std::vector<Fac> faculties;
};

int parseMinute(const std::string& hhmm) {
  const int h = std::stoi(hhmm.substr(0, hhmm.find(':')));
  const int m = std::stoi(hhmm.substr(hhmm.find(':') + 1));
  return h * 60 + m;
}

Campus loadCampus(const std::string& dir) {
  Campus c;
  for (auto& r : readCsv(dir + "/buildings.csv")) {
    const int id = std::stoi(r[0]);
    if (static_cast<int>(c.buildingName.size()) < id) c.buildingName.resize(id);
    c.buildingName[id - 1] = r[1];
  }
  const int nb = static_cast<int>(c.buildingName.size());
  c.travel.assign(static_cast<size_t>(nb) * nb, 0);
  for (auto& r : readCsv(dir + "/travel.csv")) {
    const int a = std::stoi(r[0]) - 1, b = std::stoi(r[1]) - 1;
    c.travel[static_cast<size_t>(a) * nb + b] = std::stoi(r[2]);
  }
  // Any pair the snapshot leaves out: the mean of the two directions known for the pair, or the
  // campus mean.
  long sum = 0, cnt = 0;
  for (int32_t v : c.travel) if (v > 0) { sum += v; ++cnt; }
  const int mean = cnt ? static_cast<int>(sum / cnt) : 15;
  for (int a = 0; a < nb; ++a)
    for (int b = 0; b < nb; ++b) {
      int32_t& v = c.travel[static_cast<size_t>(a) * nb + b];
      if (a == b) { v = 0; continue; }
      if (v == 0) {
        const int32_t rev = c.travel[static_cast<size_t>(b) * nb + a];
        v = rev > 0 ? rev : mean;
      }
    }
  for (auto& r : readCsv(dir + "/bells.csv")) {
    const std::string& set = r[0];
    const int minute = parseMinute(r[2]);
    if (set.find("Основний") != std::string::npos) c.mainBells.push_back(minute);
    else if (set.find("Фізичне") != std::string::npos) c.sportBells.push_back(minute);
  }
  std::sort(c.mainBells.begin(), c.mainBells.end());
  std::sort(c.sportBells.begin(), c.sportBells.end());
  for (auto& r : readCsv(dir + "/faculties.csv")) {
    int b = 0;
    for (int i = 0; i < nb; ++i)
      if (c.buildingName[i] == r[2]) b = i;
    c.faculties.push_back({r[0], r[1], b});
  }
  return c;
}

/// Facts about each LNU faculty used to size it: its archetype, academic groups per bachelor
/// year and per master year (the snapshot's own counts where it has them, otherwise a plausible
/// figure for a faculty of that kind), and the number of degree programmes.
struct FacultyFacts { const char* abbr; Archetype arche; int bachPerYear; int mastPerYear; int programmes; };
const FacultyFacts kFacts[] = {
    {"ФПМіІ", Archetype::Computing, 15, 9, 7},   {"ММФ", Archetype::Computing, 8, 4, 4},
    {"ФЕКТ", Archetype::Computing, 14, 6, 5},    {"ФзФ", Archetype::Science, 7, 3, 3},
    {"ЕкФ", Archetype::Humanities, 16, 8, 6},    {"БФ", Archetype::Science, 8, 4, 4},
    {"ГеогФ", Archetype::Science, 7, 3, 4},      {"ГеолФ", Archetype::Science, 2, 1, 1},
    {"ФЖ", Archetype::Humanities, 6, 3, 3},      {"ФІМ", Archetype::Humanities, 12, 5, 4},
    {"ІФ", Archetype::Humanities, 9, 5, 4},      {"ФКМ", Archetype::Arts, 8, 4, 6},
    {"ФМВ", Archetype::Humanities, 10, 5, 4},    {"ФПО", Archetype::Humanities, 6, 3, 3},
    {"ФУФБ", Archetype::Humanities, 9, 4, 4},    {"ФлФ", Archetype::Humanities, 28, 14, 8},
    {"ФсФ", Archetype::Humanities, 4, 3, 4},     {"ХФ", Archetype::Science, 5, 3, 2},
    {"ЮФ", Archetype::Humanities, 12, 6, 3},
};

const FacultyFacts* factsOf(const std::string& abbr) {
  for (const FacultyFacts& f : kFacts)
    if (abbr == f.abbr) return &f;
  return nullptr;
}

// Room kinds.  A class names the kinds it may use; a room has exactly one.
enum RoomKind { kHall = 0, kClassroom = 1, kComputerLab = 2, kScienceLab = 3, kStudio = 4, kNumKinds };
const char* kKindShort[kNumKinds] = {"ауд.", "ауд.", "комп.", "лаб.", "студ."};

// ---------------------------------------------------------------------------------------------
// The generator proper
// ---------------------------------------------------------------------------------------------

struct Group {            ///< an academic group
  int faculty, programme, year;
  int size;
  std::string name;
  std::vector<int> labSub;      ///< student-entity indices (group space) of its lab subgroups
  std::vector<int> elect;       ///< student-entity indices of its elective audiences
  std::vector<int> subSize, electSize;
  std::vector<int> all() const {
    std::vector<int> v = labSub;
    v.insert(v.end(), elect.begin(), elect.end());
    return v;
  }
};

struct Proto {            ///< a class before it becomes a ClassSpec
  int faculty, programme, year, course, department;
  ClassType type;
  bool biweekly = false;
  bool sport = false;
  bool online = false;
  int students = 0;
  std::vector<int> studentEntities;   ///< group-space indices
  std::vector<int> lecturers;         ///< lecturer indices
  std::vector<int> kinds;             ///< admissible room kinds
  std::vector<int> buildings;         ///< buildings whose rooms the class may use
  std::string label;
};

struct Gen {
  const LnuOptions& opt;
  Rng rng;
  Campus campus;
  LnuInstance out;

  // academic structure
  struct Fac { std::string abbr; Archetype arche; int home; std::vector<int> buildings; int firstDept, nDept; };
  std::vector<Fac> facs;
  std::vector<Group> groups;
  std::vector<std::string> studentName;   ///< group-space entity names
  std::vector<int> studentFaculty, studentSize;
  std::vector<int> studentYear;
  std::vector<std::string> lecturerName;
  std::vector<int> lecturerDept, lecturerLoad2;   ///< load in half-pairs per two weeks
  std::vector<int> deptFaculty;
  std::vector<std::vector<int>> deptLecturers;
  int languageDept = -1, sportDept = -1;
  std::vector<Proto> protos;

  explicit Gen(const LnuOptions& o) : opt(o), rng(o.seed * 0x9E3779B97F4A7C15ULL + 7) {}

  // ---- sizes -----------------------------------------------------------------------------------
  int scaled(int base) {
    const double v = base * opt.scale;
    int k = static_cast<int>(std::floor(v));
    if (rng.coin(v - k)) ++k;
    return std::max(1, k);
  }

  int groupSize(int year, Archetype a) {
    // Junior years are larger, master groups smaller; arts groups are small.
    double mu = year <= 2 ? 26 : year <= 4 ? 23 : 16;
    if (a == Archetype::Arts) mu -= 8;
    const double u = rng.unit() + rng.unit() + rng.unit() - 1.5;   // approximately normal, sd 0.5
    return std::clamp(static_cast<int>(std::lround(mu + 8.0 * u)), 8, 34);
  }

  // ---- faculties, programmes, groups -------------------------------------------------------------
  void chooseFaculties() {
    std::vector<std::string> names = opt.faculties;
    if (names.empty()) {
      if (opt.profile == "faculty") names = {"ФПМіІ"};
      else if (opt.profile == "university") for (const FacultyFacts& f : kFacts) names.push_back(f.abbr);
      else {
        // A realistic neighbourhood: faculties that share buildings or are close to one another.
        std::vector<std::string> pool = {"ФПМіІ", "ММФ", "ФлФ", "ІФ", "ФсФ", "ФІМ", "ФЕКТ", "ФзФ", "ХФ"};
        for (int i = 0; i < opt.nFaculties && i < static_cast<int>(pool.size()); ++i) names.push_back(pool[i]);
      }
    }
    for (const std::string& n : names) {
      const FacultyFacts* ff = factsOf(n);
      if (!ff) throw std::runtime_error("unknown faculty " + n);
      Fac f;
      f.abbr = n;
      f.arche = ff->arche;
      f.home = 0;
      for (const auto& cf : campus.faculties)
        if (cf.abbr == n) f.home = cf.building;
      // The faculty also uses the one or two buildings nearest to its home.
      const int nb = static_cast<int>(campus.buildingName.size());
      std::vector<std::pair<int, int>> near;
      for (int b = 0; b < nb; ++b)
        if (b != f.home) near.push_back({campus.travel[static_cast<size_t>(f.home) * nb + b], b});
      std::sort(near.begin(), near.end());
      f.buildings = {f.home};
      const int extra = 2 + static_cast<int>(rng.below(3));
      for (int i = 0; i < extra && i < static_cast<int>(near.size()); ++i) f.buildings.push_back(near[i].second);
      facs.push_back(f);
      out.facultyNames.push_back(n);
    }
  }

  int addStudentEntity(const std::string& name, int faculty, int size, int year) {
    studentName.push_back(name);
    studentFaculty.push_back(faculty);
    studentSize.push_back(size);
    studentYear.push_back(year);
    return static_cast<int>(studentName.size()) - 1;
  }

  int addLecturer(int dept) {
    const int id = static_cast<int>(lecturerName.size());
    std::ostringstream s;
    s << "Викл. " << facs[deptFaculty[dept]].abbr << "/" << dept << "/" << deptLecturers[dept].size() + 1;
    if (dept == languageDept) { s.str(""); s << "Викл. ін.мов/" << deptLecturers[dept].size() + 1; }
    if (dept == sportDept) { s.str(""); s << "Викл. фізвих./" << deptLecturers[dept].size() + 1; }
    lecturerName.push_back(s.str());
    lecturerDept.push_back(dept);
    lecturerLoad2.push_back(0);
    deptLecturers[dept].push_back(id);
    return id;
  }

  /// The lecturer of a department with the lightest load, hiring one when everybody is at the
  /// target load.  Loads are counted in half-pairs per fortnight (a weekly pair is 4).
  int pickLecturer(int dept, int addLoad, std::vector<int> avoid = {}) {
    const int target = 4 * 8;    // eight pairs per week
    int best = -1;
    for (int l : deptLecturers[dept]) {
      if (std::find(avoid.begin(), avoid.end(), l) != avoid.end()) continue;
      if (lecturerLoad2[l] + addLoad > target + 8) continue;
      if (best < 0 || lecturerLoad2[l] < lecturerLoad2[best] ||
          (lecturerLoad2[l] == lecturerLoad2[best] && rng.coin(0.5)))
        best = l;
    }
    if (best < 0 || lecturerLoad2[best] + addLoad > target) {
      if (best < 0 || rng.coin(0.6)) best = addLecturer(dept);
    }
    lecturerLoad2[best] += addLoad;
    return best;
  }

  void buildStructure() {
    // Departments: a university foreign-language department and a physical-education department
    // serve every faculty, as at LNU.
    const int nFac = static_cast<int>(facs.size());
    for (int f = 0; f < nFac; ++f) {
      const FacultyFacts* ff = factsOf(facs[f].abbr);
      facs[f].firstDept = static_cast<int>(deptFaculty.size());
      facs[f].nDept = std::max(3, ff->programmes / 2 + 3);
      for (int d = 0; d < facs[f].nDept; ++d) { deptFaculty.push_back(f); deptLecturers.push_back({}); }
    }
    languageDept = static_cast<int>(deptFaculty.size());
    deptFaculty.push_back(0); deptLecturers.push_back({});
    sportDept = static_cast<int>(deptFaculty.size());
    deptFaculty.push_back(0); deptLecturers.push_back({});

    static const char* kSuffix[] = {"і", "п", "а", "о", "к", "м", "с", "т", "е", "д", "н", "р"};
    for (int f = 0; f < nFac; ++f) {
      const FacultyFacts* ff = factsOf(facs[f].abbr);
      // Programme prefix: two letters of the faculty abbreviation, skipping a leading "Ф"
      // (факультет) when the abbreviation is longer than two letters -- "ПМ" for ФПМіІ.  Cut on
      // UTF-8 code points, never on bytes.
      std::vector<std::string> cps;
      for (size_t i = 0; i < facs[f].abbr.size();) {
        const unsigned char b = static_cast<unsigned char>(facs[f].abbr[i]);
        const size_t len = b < 0x80 ? 1 : (b >> 5) == 6 ? 2 : (b >> 4) == 14 ? 3 : 4;
        cps.push_back(facs[f].abbr.substr(i, len));
        i += len;
      }
      const size_t skip = (cps.size() > 2 && cps[0] == "Ф") ? 1 : 0;
      std::string pre;
      for (size_t i = skip; i < cps.size() && i < skip + 2; ++i) pre += cps[i];
      const int nProg = std::max(1, std::min(ff->programmes, std::max(2, scaled(ff->programmes) )));
      // Spread the faculty's groups over its programmes.
      const int bach = scaled(ff->bachPerYear), mast = scaled(ff->mastPerYear);
      std::vector<int> bachPer(nProg, 0), mastPer(nProg, 0);
      // Programmes differ in size: the groups are spread with weights 1/(p+1), so that a faculty has
      // one or two large programmes lectured in streams of several groups and a tail of small ones.
      auto spread = [&](int total, std::vector<int>& per, int shift) {
        std::vector<double> w(nProg);
        double sw = 0;
        for (int q = 0; q < nProg; ++q) sw += (w[q] = 1.0 / (((q + shift) % nProg) + 1));
        std::vector<std::pair<double, int>> rem;
        int given = 0;
        for (int q = 0; q < nProg; ++q) {
          const double x = total * w[q] / sw;
          per[q] = static_cast<int>(x);
          given += per[q];
          rem.push_back({x - per[q], q});
        }
        std::sort(rem.rbegin(), rem.rend());
        for (int i = 0; given < total; ++i, ++given) per[rem[i % rem.size()].second]++;
      };
      spread(bach, bachPer, 0);
      spread(mast, mastPer, 1);
      for (int p = 0; p < nProg; ++p) {
        const std::string code = pre + kSuffix[p % 12] + (p >= 12 ? std::to_string(p / 12) : "");
        for (int year = 1; year <= 6; ++year) {
          int n = year <= 4 ? bachPer[p] : mastPer[p];
          if (year == 4) n = std::max(n > 0 ? 1 : 0, n - (n >= 3 ? 1 : 0));   // attrition
          for (int gi = 0; gi < n; ++gi) {
            Group g;
            g.faculty = f; g.programme = p; g.year = year;
            g.size = groupSize(year, facs[f].arche);
            std::ostringstream nm;
            nm << code << "-" << (year <= 4 ? year : year - 4) << (gi + 1) << (year > 4 ? "м" : "");
            g.name = nm.str();
            const bool labs = facs[f].arche != Archetype::Humanities || rng.coin(0.25);
            const int nSub = (labs && g.size >= 16) ? 2 : 1;
            for (int s = 0; s < nSub; ++s) {
              const int sz = nSub == 1 ? g.size : (s == 0 ? (g.size + 1) / 2 : g.size / 2);
              g.labSub.push_back(addStudentEntity(g.name + (nSub > 1 ? "/п" + std::to_string(s + 1) : ""), f, sz, year));
              g.subSize.push_back(sz);
            }
            groups.push_back(g);
          }
        }
      }
    }
  }

  // ---- the curriculum --------------------------------------------------------------------------
  /// Pairs per week drawn from a small distribution: values are in half-pairs (1 = alternate weeks).
  int drawHalfPairs(const std::vector<std::pair<int, double>>& dist) {
    double u = rng.unit(), acc = 0;
    for (auto& [v, p] : dist) { acc += p; if (u < acc) return v; }
    return dist.back().first;
  }

  void addClasses(Proto proto, int halfPairs, int dept, int lecturersPerClass = 1) {
    // halfPairs = 2 is a weekly class, 1 an alternate-week one, 3 a weekly plus an alternate-week.
    while (halfPairs > 0) {
      Proto p = proto;
      p.biweekly = halfPairs == 1;
      const int load = p.biweekly ? 2 : 4;
      p.lecturers.clear();
      p.lecturers.push_back(pickLecturer(dept, load));
      if (lecturersPerClass > 1) p.lecturers.push_back(pickLecturer(dept, load, p.lecturers));
      protos.push_back(p);
      halfPairs -= p.biweekly ? 1 : 2;
    }
  }

  /// Faculty-wide courses per bachelor year (mathematics, programming, history of Ukraine...),
  /// lectured to streams that combine the groups of several programmes.
  static int commonCourses(int year) { return year <= 2 ? 2 : year == 3 ? 1 : 0; }

  void buildCommonCourses(int& courseId) {
    std::map<std::pair<int, int>, std::vector<int>> years;   // (faculty, year) -> groups
    for (size_t gi = 0; gi < groups.size(); ++gi)
      if (groups[gi].year <= 3) years[{groups[gi].faculty, groups[gi].year}].push_back(static_cast<int>(gi));
    for (auto& [key, gidx] : years) {
      const auto [f, year] = key;
      const Fac& fac = facs[f];
      if (gidx.size() < 2) continue;
      const int nStreams = static_cast<int>((gidx.size() + 5) / 6);
      for (int k = 0; k < commonCourses(year); ++k, ++courseId) {
        const int dept = fac.firstDept + static_cast<int>(rng.below(fac.nDept));
        for (int st = 0; st < nStreams; ++st) {
          std::vector<int> sg;
          for (size_t i = st; i < gidx.size(); i += nStreams) sg.push_back(gidx[i]);
          Proto pr;
          pr.faculty = f; pr.programme = groups[sg[0]].programme; pr.year = year; pr.course = courseId;
          pr.department = dept;
          pr.buildings = fac.buildings;
          std::ostringstream lbl;
          lbl << fac.abbr << "-" << year << " загальний курс " << (k + 1) << ", потік " << (st + 1);
          pr.type = ClassType::Lecture;
          pr.students = 0;
          for (int g : sg) { pr.students += groups[g].size; for (int e : groups[g].all()) pr.studentEntities.push_back(e); }
          pr.kinds = pr.students > 40 ? std::vector<int>{kHall} : std::vector<int>{kHall, kClassroom};
          pr.label = lbl.str() + " (лекц.)";
          addClasses(pr, drawHalfPairs({{2, 0.85}, {1, 0.05}, {3, 0.10}}), dept);
          const int prac = drawHalfPairs({{2, 0.60}, {0, 0.35}, {1, 0.05}});
          if (prac > 0)
            for (int g : sg) {
              Proto pp = pr;
              pp.type = ClassType::Practical;
              pp.students = groups[g].size;
              pp.studentEntities = groups[g].all();
              pp.kinds = {kClassroom};
              pp.label = lbl.str() + " (практ., " + groups[g].name + ")";
              addClasses(pp, prac, dept);
            }
        }
      }
    }
  }

  void buildCurriculum() {
    std::map<std::tuple<int, int, int>, std::vector<int>> cohorts;   // (faculty, programme, year) -> groups
    for (size_t gi = 0; gi < groups.size(); ++gi)
      cohorts[{groups[gi].faculty, groups[gi].programme, groups[gi].year}].push_back(static_cast<int>(gi));

    int courseId = 0;
    for (auto& [key, gidx] : cohorts) {
      const auto [f, p, year] = key;
      const Fac& fac = facs[f];
      const Archetype a = fac.arche;
      const bool master = year > 4;
      int nCourses = master ? (year == 5 ? 5 + rng.below(2) : 3 + rng.below(2))
                            : (year <= 3 ? 7 + rng.below(2) : 5 + rng.below(2));
      // Elective blocks from the third bachelor year: two or three alternative courses each.
      int nBlocks = (year >= 3) ? 1 + (rng.coin(0.4) ? 1 : 0) : 0;
      if (gidx.size() == 1 && nBlocks > 1) nBlocks = 1;
      nCourses -= nBlocks;
      // Faculty-wide courses of the first bachelor years replace some programme courses; they are
      // generated after this loop, for streams that combine several programmes.
      nCourses -= commonCourses(year);

      std::vector<std::pair<int, double>> lecDist = {{2, 0.70}, {1, 0.08}, {3, 0.12}, {4, 0.10}};
      std::vector<std::pair<int, double>> pracDist, labDist;
      std::vector<int> labKinds;
      switch (a) {
        case Archetype::Computing:
          pracDist = {{0, 0.55}, {1, 0.08}, {2, 0.37}};
          labDist = {{2, 0.67}, {1, 0.08}, {0, 0.25}};
          labKinds = {kComputerLab};
          break;
        case Archetype::Science:
          pracDist = {{0, 0.45}, {1, 0.10}, {2, 0.45}};
          labDist = {{2, 0.55}, {1, 0.10}, {0, 0.35}};
          labKinds = {kScienceLab};
          break;
        case Archetype::Humanities:
          pracDist = {{2, 0.70}, {1, 0.10}, {0, 0.20}};
          labDist = {{0, 0.94}, {1, 0.06}};
          labKinds = {kComputerLab};
          break;
        case Archetype::Arts:
          pracDist = {{2, 0.62}, {1, 0.08}, {0, 0.30}};
          labDist = {{2, 0.62}, {1, 0.08}, {0, 0.30}};
          labKinds = {kStudio};
          break;
      }

      int streamSize = 0;
      std::vector<int> allEntities;
      for (int g : gidx) { streamSize += groups[g].size; for (int e : groups[g].all()) allEntities.push_back(e); }
      const std::string progName = groups[gidx[0]].name.substr(0, groups[gidx[0]].name.find('-'));

      for (int k = 0; k < nCourses; ++k, ++courseId) {
        const int dept = fac.firstDept + static_cast<int>(rng.below(fac.nDept));
        Proto base;
        base.faculty = f; base.programme = p; base.year = year; base.course = courseId; base.department = dept;
        base.buildings = fac.buildings;
        std::ostringstream lbl;
        lbl << progName << "-" << (master ? year - 4 : year) << " курс " << (k + 1);
        // Lecture to the whole cohort (the stream).
        {
          Proto pr = base;
          pr.type = ClassType::Lecture;
          pr.students = streamSize;
          for (int g : gidx) for (int e : groups[g].all()) pr.studentEntities.push_back(e);
          pr.kinds = streamSize > 40 ? std::vector<int>{kHall} : std::vector<int>{kHall, kClassroom};
          pr.online = master && rng.coin(opt.onlineShare * 3);
          pr.label = lbl.str() + " (лекц.)";
          addClasses(pr, drawHalfPairs(lecDist), dept);
        }
        // Practical or seminar per group.
        const int prac = drawHalfPairs(pracDist);
        if (prac > 0)
          for (int g : gidx) {
            Proto pr = base;
            pr.type = ClassType::Practical;
            pr.students = groups[g].size;
            pr.studentEntities = groups[g].all();
            pr.kinds = a == Archetype::Computing ? std::vector<int>{kClassroom, kComputerLab}
                                                 : std::vector<int>{kClassroom};
            pr.label = lbl.str() + " (практ., " + groups[g].name + ")";
            addClasses(pr, prac, dept);
          }
        // Laboratory per subgroup.
        const int lab = drawHalfPairs(labDist);
        if (lab > 0)
          for (int g : gidx)
            for (size_t s = 0; s < groups[g].labSub.size(); ++s) {
              Proto pr = base;
              pr.type = ClassType::Lab;
              pr.students = groups[g].subSize[s];
              pr.studentEntities = {groups[g].labSub[s]};
              for (int e : groups[g].elect) pr.studentEntities.push_back(e);
              pr.kinds = labKinds;
              pr.label = lbl.str() + " (лаб., " + studentName[groups[g].labSub[s]] + ")";
              addClasses(pr, lab, dept, rng.coin(opt.twoLecturerLabShare) ? 2 : 1);
            }
      }

      // Elective blocks.  Each alternative has its own audience entity in every group of the cohort,
      // so two alternatives may run at the same time while each still clashes with the group's
      // compulsory classes and laboratory subgroups.
      for (int b = 0; b < nBlocks; ++b, ++courseId) {
        const int alts = 2 + static_cast<int>(rng.below(2));
        std::vector<std::vector<int>> audience(alts);
        std::vector<int> audSize(alts, 0);
        for (int g : gidx) {
          std::vector<int> shares(alts, 1);
          for (int s = alts; s < groups[g].size; ++s) shares[rng.below(alts)]++;
          for (int al = 0; al < alts; ++al) {
            const int e = addStudentEntity(groups[g].name + "/в" + std::to_string(b + 1) + "." + std::to_string(al + 1),
                                           f, shares[al], year);
            groups[g].elect.push_back(e);
            groups[g].electSize.push_back(shares[al]);
            audience[al].push_back(e);
            audSize[al] += shares[al];
          }
        }
        for (int al = 0; al < alts; ++al) {
          const int dept = fac.firstDept + static_cast<int>(rng.below(fac.nDept));
          Proto pr;
          pr.faculty = f; pr.programme = p; pr.year = year; pr.course = courseId * 10 + al; pr.department = dept;
          pr.type = ClassType::Elective;
          pr.buildings = fac.buildings;
          pr.students = audSize[al];
          pr.studentEntities = audience[al];
          for (int g : gidx) for (int e : groups[g].labSub) pr.studentEntities.push_back(e);
          pr.kinds = audSize[al] > 40 ? std::vector<int>{kHall} : std::vector<int>{kClassroom, kHall};
          pr.label = progName + "-" + std::to_string(master ? year - 4 : year) + " вибіркова " +
                     std::to_string(b + 1) + "." + std::to_string(al + 1);
          addClasses(pr, drawHalfPairs({{2, 0.80}, {3, 0.08}, {1, 0.12}}), dept);
        }
      }

      // Foreign language for bachelor years 1-2, per group, from the university department; and
      // physical education for years 1-2, in pairs of groups, on the sport bell grid.
      if (!master && year <= 2) {
        for (int g : gidx) {
          Proto pr;
          pr.faculty = f; pr.programme = p; pr.year = year; pr.course = -1; pr.department = languageDept;
          pr.type = ClassType::Language;
          pr.buildings = fac.buildings;
          pr.students = groups[g].size;
          pr.studentEntities = groups[g].all();
          pr.kinds = {kClassroom};
          pr.label = "Іноземна мова (" + groups[g].name + ")";
          addClasses(pr, 2, languageDept);
        }
        for (size_t i = 0; opt.withSport && i < gidx.size(); i += 2) {
          Proto pr;
          pr.faculty = f; pr.programme = p; pr.year = year; pr.course = -2; pr.department = sportDept;
          pr.type = ClassType::Sport;
          pr.sport = true;
          pr.students = 0;
          std::string names;
          for (size_t j = i; j < std::min(gidx.size(), i + 2); ++j) {
            const Group& gg = groups[gidx[j]];
            pr.students += gg.size;
            for (int e : gg.all()) pr.studentEntities.push_back(e);
            names += (names.empty() ? "" : ", ") + gg.name;
          }
          pr.label = "Фізичне виховання (" + names + ")";
          addClasses(pr, 2, sportDept);
        }
      }
    }
    buildCommonCourses(courseId);
  }

  // ---- rooms -----------------------------------------------------------------------------------
  struct RoomInfo { int building, kind, capacity, faculty; };
  std::vector<RoomInfo> rooms;
  struct SportInfo { int building, capacity; std::string name; };
  std::vector<SportInfo> sportPlaces;

  int drawCapacity(int kind) {
    switch (kind) {
      case kHall: return 60 + 10 * static_cast<int>(rng.below(10));
      case kClassroom: return 25 + 5 * static_cast<int>(rng.below(5));
      case kComputerLab: return 14 + 2 * static_cast<int>(rng.below(8));
      case kScienceLab: return 12 + 2 * static_cast<int>(rng.below(7));
      default: return 10 + 2 * static_cast<int>(rng.below(8));
    }
  }

  int addRoom(int building, int kind, int capacity, int faculty) {
    rooms.push_back({building, kind, capacity, faculty});
    return static_cast<int>(rooms.size()) - 1;
  }

  void buildRooms() {
    // Demand per (faculty, kind) in pair-slots per fortnight, and the largest headcount.
    const int nFac = static_cast<int>(facs.size());
    std::vector<double> demand(static_cast<size_t>(nFac) * kNumKinds, 0);
    std::vector<int> maxHead(static_cast<size_t>(nFac) * kNumKinds, 0);
    for (const Proto& p : protos) {
      if (p.sport || p.online) continue;
      const int k = p.kinds.back() == kHall && p.kinds.size() == 1 ? kHall : p.kinds.front();
      demand[static_cast<size_t>(p.faculty) * kNumKinds + k] += p.biweekly ? 1 : 2;
      maxHead[static_cast<size_t>(p.faculty) * kNumKinds + k] =
          std::max(maxHead[static_cast<size_t>(p.faculty) * kNumKinds + k], p.students);
    }
    const double perRoom = 2.0 * opt.nDays * 6.0;   // fortnight slots a room is realistically used
    for (int f = 0; f < nFac; ++f)
      for (int k = 0; k < kNumKinds; ++k) {
        const double d = demand[static_cast<size_t>(f) * kNumKinds + k];
        if (d <= 0) continue;
        const int n = std::max(1, static_cast<int>(std::ceil(d / perRoom * opt.roomSlack)));
        const std::vector<int>& bs = facs[f].buildings;
        for (int i = 0; i < n; ++i) {
          // Most rooms are in the home building.
          const int b = (i % 3 == 2 && bs.size() > 1) ? bs[1 + rng.below(static_cast<uint32_t>(bs.size() - 1))] : bs[0];
          int cap = drawCapacity(k);
          if (i == 0) cap = std::max(cap, maxHead[static_cast<size_t>(f) * kNumKinds + k]);
          addRoom(b, k, cap, f);
        }
      }
    // Sports places: the university sports complex, a second hall, and an outdoor ground with
    // no address of its own in the model.
    int sportDemand = 0;
    for (const Proto& p : protos) if (p.sport) sportDemand += p.students;
    int sc = 0;
    for (size_t b = 0; b < campus.buildingName.size(); ++b)
      if (campus.buildingName[b].find("Черемшини") != std::string::npos) sc = static_cast<int>(b);
    const int halls = std::max(2, sportDemand / 900 + 1);
    for (int i = 0; i < halls; ++i)
      sportPlaces.push_back({i % 2 == 0 ? sc : facs[0].home, 90 + 30 * static_cast<int>(rng.below(3)),
                             "Спортзал " + std::to_string(i + 1)});
    sportPlaces.push_back({-1, 150, "Стадіон"});
  }

  // ---- planting --------------------------------------------------------------------------------
  int nL = 0, nG = 0, nR = 0, nA = 0, nT = 0;
  std::vector<int> timeStart, timeGrid, timeOrdinal;
  struct Busy { int start, end, cls; };
  std::vector<std::vector<Busy>> occ;      // [(entity * (nDays+1) + day) * 2 + week-1]
  std::vector<int> dayCount;               // [entity * (nDays+1) + day] classes in the bucket
  std::vector<Placement> planted;
  std::vector<int> buildingOfPlaced;       // per proto: building of its room, -1 online, -2 none
  std::vector<int> classEntities0;         // scratch

  int lecE(int l) const { return l; }
  int stuE(int s) const { return nL + s; }
  int roomE(int r) const { return nL + nG + r; }        // kernel layout (assembly)
  int absE(int a) const { return nL + nG + nR + a; }
  // Planting layout: sports places first, then rooms, so that adding a room shifts nothing.
  int pAbsE(int a) const { return nL + nG + a; }
  int pRoomE(int r) const { return nL + nG + nA + r; }
  size_t oi(int e, int d, int w) const { return (static_cast<size_t>(e) * (opt.nDays + 1) + d) * 2 + (w - 1); }

  std::vector<int> entitiesOf(const Proto& p) const {
    std::vector<int> v;
    for (int l : p.lecturers) v.push_back(lecE(l));
    for (int s : p.studentEntities) v.push_back(stuE(s));
    return v;
  }

  bool overlaps(int e, int d, Parity par, int s, int en) const {
    for (int w = 1; w <= 2; ++w) {
      if (!tt::inWeek(par, w)) continue;
      for (const Busy& b : occ[oi(e, d, w)])
        if (b.start < en && s < b.end) return true;
    }
    return false;
  }

  int buildingOf(int cls) const { return buildingOfPlaced[cls]; }

  /// Directed journey time between two placed classes' locations (minutes).
  int journey(int fromB, int toB, bool fromOnline, bool toOnline) const {
    if (fromOnline && toOnline) return 0;
    if (fromOnline != toOnline) return 25;
    if (fromB == -3 || toB == -3) return 30;      // the stadium: no address
    if (fromB < 0 || toB < 0 || fromB == toB) return 0;
    const int nb = static_cast<int>(campus.buildingName.size());
    return campus.travel[static_cast<size_t>(fromB) * nb + toB];
  }

  bool travelOk(int e, int d, Parity par, int s, int en, int building, bool online) const {
    for (int w = 1; w <= 2; ++w) {
      if (!tt::inWeek(par, w)) continue;
      for (const Busy& b : occ[oi(e, d, w)]) {
        const bool bOn = protos[b.cls].online;
        const int bb = buildingOf(b.cls);
        if (b.end <= s) { if (s - b.end < journey(bb, building, bOn, online)) return false; }
        else if (en <= b.start) { if (b.start - en < journey(building, bb, online, bOn)) return false; }
        else return false;
      }
    }
    return true;
  }

  bool sportFits(int a, int d, Parity par, int s, int en, int head) const {
    const int cap = sportPlaces[a].capacity;
    for (int w = 1; w <= 2; ++w) {
      if (!tt::inWeek(par, w)) continue;
      int total = head;
      for (const Busy& b : occ[oi(pAbsE(a), d, w)])
        if (b.start < en && s < b.end) total += protos[b.cls].students;
      if (total > cap) return false;
    }
    return true;
  }

  void mark(int cls, const Placement& p, int abstractIdx, bool add) {
    const Proto& pr = protos[cls];
    const int s = timeStart[p.time], en = s + 80;
    std::vector<int> es = entitiesOf(pr);
    if (p.room >= 0) es.push_back(pRoomE(p.room));
    if (abstractIdx >= 0) es.push_back(pAbsE(abstractIdx));
    for (int e : es) {
      for (int w = 1; w <= 2; ++w) {
        if (!tt::inWeek(p.parity, w)) continue;
        auto& v = occ[oi(e, p.day, w)];
        if (add) v.push_back({s, en, cls});
        else
          for (size_t i = 0; i < v.size(); ++i)
            if (v[i].cls == cls) { v.erase(v.begin() + i); break; }
      }
      dayCount[static_cast<size_t>(e) * (opt.nDays + 1) + p.day] += add ? 1 : -1;
    }
  }

  std::vector<int> sportPlaceOf;   // per proto: abstract index, -1

  double bellWeight(int t) const {
    if (timeGrid[t] == 1) return 1.0;
    static const double w[] = {0.88, 1.0, 0.95, 0.95, 0.90, 0.90, 0.86, 0.70, 0.1, 0.1};
    return w[std::min(timeOrdinal[t], 9)];
  }

  /// Try to place a class; returns true and commits on success.
  bool tryPlace(int cls, bool& sawRoomShortage, bool allowSoftCaps) {
    const Proto& pr = protos[cls];
    const std::vector<int> es = entitiesOf(pr);
    const int grid = pr.sport ? 1 : 0;
    struct Cand { double score; int d, t; Parity par; };
    std::vector<Cand> cands;
    for (int d = 1; d <= opt.nDays; ++d)
      for (int t = 0; t < nT; ++t) {
        if (timeGrid[t] != grid) continue;
        std::vector<Parity> pars = pr.biweekly ? std::vector<Parity>{Parity::Numerator, Parity::Denominator}
                                               : std::vector<Parity>{Parity::Weekly};
        for (Parity par : pars) {
          // Compactness: prefer days and periods next to classes the students already have.
          double adj = 0;
          for (int e : es)
            if (e >= nL) {
              for (int w = 1; w <= 2; ++w)
                for (const Busy& b : occ[oi(e, d, w)])
                  if (std::abs(b.start - timeStart[t]) <= 110) adj += 0.15;
            }
          const double score = bellWeight(t) * (0.5 + rng.unit()) + std::min(adj, 1.2);
          cands.push_back({score, d, t, par});
        }
      }
    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.score > b.score; });

    for (const Cand& c : cands) {
      const int s = timeStart[c.t], en = s + 80;
      bool ok = true;
      for (int e : es) {
        const int cap = e < nL ? opt.lecturerCap : opt.groupCap;
        if (!allowSoftCaps && dayCount[static_cast<size_t>(e) * (opt.nDays + 1) + c.d] + 1 > cap) { ok = false; break; }
        if (overlaps(e, c.d, c.par, s, en)) { ok = false; break; }
      }
      if (!ok) continue;
      Placement pl;
      pl.day = static_cast<int8_t>(c.d);
      pl.time = static_cast<int16_t>(c.t);
      pl.parity = c.par;
      pl.room = -1;
      int building = -2, sportIdx = -1;
      if (pr.sport) {
        std::vector<int> order(sportPlaces.size());
        std::iota(order.begin(), order.end(), 0);
        rng.shuffle(order);
        for (int a : order) {
          if (!sportFits(a, c.d, c.par, s, en, pr.students)) continue;
          const int bb = sportPlaces[a].building < 0 ? -3 : sportPlaces[a].building;
          buildingOfPlaced[cls] = bb;
          bool tok = true;
          for (int e : es) if (!travelOk(e, c.d, c.par, s, en, bb, false)) { tok = false; break; }
          if (tok) { sportIdx = a; building = bb; break; }
        }
        if (sportIdx < 0) continue;
      } else if (pr.online) {
        building = -1;
        bool tok = true;
        buildingOfPlaced[cls] = -1;
        for (int e : es) if (!travelOk(e, c.d, c.par, s, en, -1, true)) { tok = false; break; }
        if (!tok) continue;
      } else {
        // A free room of an admissible kind, large enough, in one of the class's buildings;
        // rooms in the home building first.
        std::vector<int> cand;
        for (int r = 0; r < nR; ++r) {
          const RoomInfo& ri = rooms[r];
          if (ri.capacity < pr.students) continue;
          if (std::find(pr.kinds.begin(), pr.kinds.end(), ri.kind) == pr.kinds.end()) continue;
          if (std::find(pr.buildings.begin(), pr.buildings.end(), ri.building) == pr.buildings.end()) continue;
          if (overlaps(pRoomE(r), c.d, c.par, s, en)) continue;
          cand.push_back(r);
        }
        if (cand.empty()) { sawRoomShortage = true; continue; }
        rng.shuffle(cand);
        std::stable_sort(cand.begin(), cand.end(), [&](int a, int b) {
          return (rooms[a].building == pr.buildings[0]) > (rooms[b].building == pr.buildings[0]);
        });
        int chosen = -1;
        for (int r : cand) {
          buildingOfPlaced[cls] = rooms[r].building;
          bool tok = true;
          for (int e : es) if (!travelOk(e, c.d, c.par, s, en, rooms[r].building, false)) { tok = false; break; }
          if (tok) { chosen = r; break; }
        }
        if (chosen < 0) continue;
        pl.room = chosen;
        building = rooms[chosen].building;
      }
      (void)building;
      planted[cls] = pl;
      sportPlaceOf[cls] = sportIdx;
      mark(cls, pl, sportIdx, true);
      return true;
    }
    buildingOfPlaced[cls] = -2;
    return false;
  }

  void unplace(int cls) {
    mark(cls, planted[cls], sportPlaceOf[cls], false);
    planted[cls] = Placement{};
    sportPlaceOf[cls] = -1;
    buildingOfPlaced[cls] = -2;
  }

  /// One-level ejection: free one class that blocks this one somewhere, place this one, and try to
  /// put the ejected class elsewhere.
  bool ejectAndPlace(int cls) {
    const Proto& pr = protos[cls];
    const std::vector<int> es = entitiesOf(pr);
    std::vector<int> blockers;
    for (int e : es)
      for (int d = 1; d <= opt.nDays; ++d)
        for (int w = 1; w <= 2; ++w)
          for (const Busy& b : occ[oi(e, d, w)]) blockers.push_back(b.cls);
    std::sort(blockers.begin(), blockers.end());
    blockers.erase(std::unique(blockers.begin(), blockers.end()), blockers.end());
    rng.shuffle(blockers);
    int tries = 0;
    for (int b : blockers) {
      if (++tries > 40) break;
      if (protos[b].sport != pr.sport) continue;
      const Placement saved = planted[b];
      const int savedSport = sportPlaceOf[b];
      unplace(b);
      bool shortage = false;
      if (tryPlace(cls, shortage, false)) {
        if (tryPlace(b, shortage, false)) return true;
        unplace(cls);
      }
      // restore b exactly where it was
      planted[b] = saved;
      sportPlaceOf[b] = savedSport;
      buildingOfPlaced[b] = saved.room >= 0 ? rooms[saved.room].building
                          : protos[b].online ? -1
                          : savedSport >= 0 ? (sportPlaces[savedSport].building < 0 ? -3 : sportPlaces[savedSport].building)
                          : -2;
      mark(b, saved, savedSport, true);
    }
    return false;
  }

  void plant() {
    // Times: the main grid, then the sport grid.
    for (size_t i = 0; i < campus.mainBells.size() && static_cast<int>(i) < opt.nMainBells; ++i) {
      timeStart.push_back(campus.mainBells[i]); timeGrid.push_back(0); timeOrdinal.push_back(static_cast<int>(i));
    }
    for (size_t i = 0; opt.withSport && i < campus.sportBells.size(); ++i) {
      timeStart.push_back(campus.sportBells[i]); timeGrid.push_back(1); timeOrdinal.push_back(static_cast<int>(i));
    }
    nT = static_cast<int>(timeStart.size());
    nL = static_cast<int>(lecturerName.size());
    nG = static_cast<int>(studentName.size());
    nA = static_cast<int>(sportPlaces.size());

    // Difficulty order: sport, then classes touching many entities, then the rest; random ties.
    std::vector<int> order(protos.size());
    std::iota(order.begin(), order.end(), 0);
    std::vector<double> key(protos.size());
    for (size_t i = 0; i < protos.size(); ++i) {
      const Proto& p = protos[i];
      key[i] = (p.sport ? 1000 : 0) + 3.0 * p.studentEntities.size() + 5.0 * p.lecturers.size() +
               (p.biweekly ? 0 : 2) + (p.kinds.size() == 1 ? 4 : 0) + rng.unit();
    }
    std::sort(order.begin(), order.end(), [&](int a, int b) { return key[a] > key[b]; });

    planted.assign(protos.size(), Placement{});
    sportPlaceOf.assign(protos.size(), -1);
    buildingOfPlaced.assign(protos.size(), -2);
    std::vector<bool> dropped(protos.size(), false);

    for (int pass = 0; pass < 2; ++pass) {
      nR = static_cast<int>(rooms.size());
      occ.assign(static_cast<size_t>(nL + nG + nA + 4000) * (opt.nDays + 1) * 2, {});
      dayCount.assign(static_cast<size_t>(nL + nG + nA + 4000) * (opt.nDays + 1), 0);
      // rooms may be added below: reserve entity space for up to 4000 rooms
      for (int cls : order) {
        if (dropped[cls]) continue;
        bool shortage = false;
        if (tryPlace(cls, shortage, false)) continue;
        if (ejectAndPlace(cls)) { ++out.ejections; continue; }
        if (shortage && nR < 4000) {
          // Add a room of the first admissible kind in the home building and try again.
          const Proto& pr = protos[cls];
          addRoom(pr.buildings[0], pr.kinds.front(), std::max(pr.students, drawCapacity(pr.kinds.front())), pr.faculty);
          ++out.addedRooms;
          nR = static_cast<int>(rooms.size());
          if (tryPlace(cls, shortage, false)) continue;
        }
        if (tryPlace(cls, shortage, true)) continue;   // the daily cap will be raised to fit
        dropped[cls] = true;
      }
      break;
    }
    // Remove dropped classes.
    std::vector<Proto> keep;
    std::vector<Placement> keepP;
    std::vector<int> keepS;
    for (size_t i = 0; i < protos.size(); ++i) {
      if (dropped[i]) { ++out.droppedClasses; continue; }
      keep.push_back(protos[i]); keepP.push_back(planted[i]); keepS.push_back(sportPlaceOf[i]);
    }
    protos.swap(keep);
    planted.swap(keepP);
    sportPlaceOf.swap(keepS);
  }

  // ---- the instance ------------------------------------------------------------------------------
  void assemble() {
    Instance& in = out.instance;
    in.name = "lnu-" + opt.profile;
    in.nDays = opt.nDays;
    nR = static_cast<int>(rooms.size());
    in.nLecturers = nL; in.nGroups = nG; in.nRooms = nR; in.nAbstract = nA;
    in.nBuildings = static_cast<int>(campus.buildingName.size());
    in.travel = campus.travel;
    in.commute = 25;
    in.abstractTravel = 30;
    for (int t = 0; t < nT; ++t) in.times.push_back({timeStart[t], timeGrid[t]});
    for (const RoomInfo& r : rooms) { in.roomBuilding.push_back(r.building); in.roomCapacity.push_back(r.capacity); }
    for (const SportInfo& s : sportPlaces) { in.abstractBuilding.push_back(s.building); in.abstractCapacity.push_back(s.capacity); }

    const int nE = nL + nG + nR + nA;
    const int D = opt.nDays + 1;
    // ---- peaks, caps --------------------------------------------------------------------------
    std::vector<int> peak(static_cast<size_t>(nE) * D, 0);
    std::vector<uint8_t> used(static_cast<size_t>(nE) * D * nT, 0);
    for (size_t c = 0; c < protos.size(); ++c) {
      const Placement& p = planted[c];
      std::vector<int> es = entitiesOf(protos[c]);
      if (p.room >= 0) es.push_back(roomE(p.room));
      for (int e : es) {
        ++peak[static_cast<size_t>(e) * D + p.day];
        used[(static_cast<size_t>(e) * D + p.day) * nT + p.time] = 1;
      }
    }
    in.maxPerDay.assign(nE, 1 << 20);
    for (int e = 0; e < nL + nG; ++e) {
      int mx = 0;
      for (int d = 1; d <= opt.nDays; ++d) mx = std::max(mx, peak[static_cast<size_t>(e) * D + d]);
      const int base = e < nL ? opt.lecturerCap : opt.groupCap;
      in.maxPerDay[e] = std::max(base, mx);
    }

    // ---- availability -------------------------------------------------------------------------
    std::vector<uint8_t> blocked(static_cast<size_t>(nL + nG) * D * nT, 0);
    auto blockIfFree = [&](int e, int d, int t) {
      if (used[(static_cast<size_t>(e) * D + d) * nT + t]) return;
      blocked[(static_cast<size_t>(e) * D + d) * nT + t] = 1;
    };
    for (int l = 0; l < nL; ++l) {
      std::vector<int> days;
      for (int d = 1; d <= opt.nDays; ++d) if (peak[static_cast<size_t>(l) * D + d] > 0) days.push_back(d);
      // Part-time lecturers: available only on the days they teach, when those are at most three.
      if (rng.coin(opt.partTimeShare) && days.size() <= 3) {
        for (int d = 1; d <= opt.nDays; ++d)
          if (std::find(days.begin(), days.end(), d) == days.end())
            for (int t = 0; t < nT; ++t) blockIfFree(l, d, t);
      } else if (rng.coin(opt.methodicalDayShare)) {
        // A methodical day: one weekday on which the lecturer does not teach.
        std::vector<int> free;
        for (int d = 1; d <= opt.nDays; ++d) if (peak[static_cast<size_t>(l) * D + d] == 0) free.push_back(d);
        if (!free.empty()) {
          const int d = free[rng.below(static_cast<uint32_t>(free.size()))];
          for (int t = 0; t < nT; ++t) blockIfFree(l, d, t);
        }
      }
      if (rng.coin(opt.eveningAvoidShare))
        for (int d = 1; d <= opt.nDays; ++d)
          for (int t = 0; t < nT; ++t)
            if (timeGrid[t] == 0 && timeOrdinal[t] >= 6) blockIfFree(l, d, t);
    }
    for (int s = 0; s < nG; ++s) {
      // First- and second-year students do not study in the last period of the day.
      if (studentYear[s] <= 2)
        for (int d = 1; d <= opt.nDays; ++d)
          for (int t = 0; t < nT; ++t)
            if (timeGrid[t] == 0 && timeOrdinal[t] >= 7) blockIfFree(nL + s, d, t);
    }
    in.roomBlocked.assign(static_cast<size_t>(nR) * D * nT, 0);
    for (int r = 0; r < nR; ++r) {
      if (!rng.coin(opt.roomBlockShare)) continue;
      // Used by another faculty on one or two days, for a run of periods.
      const int days = 1 + static_cast<int>(rng.below(2));
      for (int k = 0; k < days; ++k) {
        const int d = 1 + static_cast<int>(rng.below(opt.nDays));
        const int from = static_cast<int>(rng.below(6));
        const int len = 2 + static_cast<int>(rng.below(3));
        for (int t = 0; t < nT; ++t) {
          if (timeGrid[t] != 0 || timeOrdinal[t] < from || timeOrdinal[t] >= from + len) continue;
          if (used[(static_cast<size_t>(roomE(r)) * D + d) * nT + t]) continue;
          in.roomBlocked[(static_cast<size_t>(r) * D + d) * nT + t] = 1;
        }
      }
    }

    // ---- classes, domains ---------------------------------------------------------------------
    for (size_t c = 0; c < protos.size(); ++c) {
      const Proto& pr = protos[c];
      const Placement& p = planted[c];
      ClassSpec cs;
      for (int l : pr.lecturers) cs.lecturers.push_back(lecE(l));
      for (int s : pr.studentEntities) cs.groups.push_back(stuE(s));
      std::sort(cs.groups.begin(), cs.groups.end());
      cs.groups.erase(std::unique(cs.groups.begin(), cs.groups.end()), cs.groups.end());
      cs.duration = 80;
      cs.students = pr.students;
      if (pr.sport) {
        const int a = sportPlaceOf[c];
        cs.abstractRoom = absE(a);
        cs.kind = sportPlaces[a].building >= 0 ? PlaceKind::AbstractHere : PlaceKind::AbstractNowhere;
      } else if (pr.online) {
        cs.kind = PlaceKind::Online;
      } else {
        cs.kind = PlaceKind::Room;
      }
      const int grid = pr.sport ? 1 : 0;
      std::vector<Parity> pars = pr.biweekly ? std::vector<Parity>{Parity::Numerator, Parity::Denominator}
                                             : std::vector<Parity>{Parity::Weekly};
      for (int d = 1; d <= opt.nDays; ++d)
        for (int t = 0; t < nT; ++t) {
          if (timeGrid[t] != grid) continue;
          bool ok = true;
          for (int e : cs.lecturers) ok = ok && !blocked[(static_cast<size_t>(e) * D + d) * nT + t];
          for (int e : cs.groups) ok = ok && !blocked[(static_cast<size_t>(e) * D + d) * nT + t];
          if (!ok) continue;
          for (Parity pp : pars) cs.slots.push_back({static_cast<uint8_t>(d), static_cast<uint16_t>(t), pp});
        }
      if (cs.kind == PlaceKind::Room) {
        std::vector<int> elig;
        for (int r = 0; r < nR; ++r) {
          const RoomInfo& ri = rooms[r];
          if (ri.capacity < pr.students) continue;
          if (std::find(pr.kinds.begin(), pr.kinds.end(), ri.kind) == pr.kinds.end()) continue;
          if (std::find(pr.buildings.begin(), pr.buildings.end(), ri.building) == pr.buildings.end()) continue;
          elig.push_back(r);
        }
        rng.shuffle(elig);
        if (static_cast<int>(elig.size()) > opt.roomDomainMax) elig.resize(opt.roomDomainMax);
        if (std::find(elig.begin(), elig.end(), p.room) == elig.end()) elig.push_back(p.room);
        std::sort(elig.begin(), elig.end());
        cs.rooms = elig;
      }
      const double fixedP = pr.sport ? opt.sportFixedShare : opt.fixedShare;
      cs.movable = !rng.coin(fixedP);
      if (!cs.movable) cs.fixed = p;
      in.classes.push_back(cs);

      ClassMeta m;
      m.faculty = pr.faculty; m.programme = pr.programme; m.year = pr.year; m.course = pr.course;
      m.type = pr.type; m.department = pr.department; m.label = pr.label;
      out.classes.push_back(m);
    }
    in.finalise();
    out.planted = planted;

    // ---- entity names -------------------------------------------------------------------------
    out.entities.resize(nE);
    for (int l = 0; l < nL; ++l) out.entities[lecE(l)] = {lecturerName[l], deptFaculty[lecturerDept[l]]};
    for (int s = 0; s < nG; ++s) out.entities[stuE(s)] = {studentName[s], studentFaculty[s]};
    std::map<int, int> perBuilding;
    for (int r = 0; r < nR; ++r) {
      const int no = 100 + (++perBuilding[rooms[r].building]);
      std::string bn = campus.buildingName[rooms[r].building];
      const size_t pos = bn.find("вул. ");
      if (pos != std::string::npos) bn = bn.substr(pos + 8);
      out.entities[roomE(r)] = {bn + "/" + kKindShort[rooms[r].kind] + std::to_string(no), rooms[r].faculty};
    }
    for (int a = 0; a < nA; ++a) out.entities[absE(a)] = {sportPlaces[a].name, -1};
    out.buildingNames = campus.buildingName;
  }

  void summarise() {
    const Instance& in = out.instance;
    std::ostringstream s;
    int byType[6] = {0, 0, 0, 0, 0, 0};
    int biweekly = 0, multi = 0, fixed = 0, online = 0;
    for (size_t c = 0; c < in.classes.size(); ++c) {
      byType[static_cast<int>(out.classes[c].type)]++;
      if (out.planted[c].parity != Parity::Weekly) ++biweekly;
      if (in.classes[c].kind == PlaceKind::Online) ++online;
      if (!in.classes[c].movable) ++fixed;
      std::set<std::string> gnames;
      for (int32_t g : in.classes[c].groups) {
        std::string nm = out.entities[g].name;
        gnames.insert(nm.substr(0, nm.find('/')));
      }
      if (gnames.size() > 1) ++multi;
    }
    s << "instance " << in.name << " seed " << opt.seed << "\n";
    s << "faculties";
    for (const std::string& f : out.facultyNames) s << " " << f;
    s << "\nclasses " << in.nClasses() << " (movable " << in.movable.size() << ", fixed " << fixed
      << ", online " << online << ", alternate-week " << biweekly << ", multi-group " << multi << ")\n";
    s << "by type: lecture " << byType[0] << ", practical " << byType[1] << ", lab " << byType[2]
      << ", elective " << byType[3] << ", language " << byType[4] << ", sport " << byType[5] << "\n";
    s << "lecturers " << in.nLecturers << ", student entities " << in.nGroups << " (academic groups "
      << groups.size() << "), rooms " << in.nRooms << ", sports places " << in.nAbstract
      << ", buildings used " << in.nBuildings << "\n";
    s << "planting: dropped " << out.droppedClasses << ", rooms added " << out.addedRooms
      << ", ejections " << out.ejections << "\n";
    out.summary = s.str();
  }
};

}  // namespace

LnuInstance generateLnu(const LnuOptions& opt) {
  Gen g(opt);
  g.campus = loadCampus(opt.calibDir);
  g.chooseFaculties();
  g.buildStructure();
  g.buildCurriculum();
  g.buildRooms();
  g.plant();
  g.assemble();
  g.summarise();
  return std::move(g.out);
}

bool writeMeta(const std::string& stem, const LnuInstance& li) {
  {
    std::ofstream f(stem + ".classes.tsv");
    if (!f) return false;
    f << "class\tfaculty\tprogramme\tyear\tcourse\ttype\tdepartment\tlabel\n";
    for (size_t c = 0; c < li.classes.size(); ++c) {
      const ClassMeta& m = li.classes[c];
      f << c << "\t" << (m.faculty >= 0 ? li.facultyNames[m.faculty] : "-") << "\t" << m.programme << "\t"
        << m.year << "\t" << m.course << "\t" << classTypeName(m.type) << "\t" << m.department << "\t"
        << m.label << "\n";
    }
  }
  {
    std::ofstream f(stem + ".entities.tsv");
    if (!f) return false;
    f << "entity\tname\tfaculty\n";
    for (size_t e = 0; e < li.entities.size(); ++e)
      f << e << "\t" << li.entities[e].name << "\t"
        << (li.entities[e].faculty >= 0 && li.entities[e].faculty < static_cast<int>(li.facultyNames.size())
                ? li.facultyNames[li.entities[e].faculty] : "-")
        << "\n";
  }
  return true;
}

}  // namespace lnu
