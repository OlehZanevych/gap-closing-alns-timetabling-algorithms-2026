// A generator of realistic course-timetabling instances shaped like the Ivan Franko National
// University of Lviv (LNU).
//
// What "realistic" means here, concretely, and where each ingredient comes from:
//
//   * the real campus: 18 LNU buildings and the directed travel times between them, the main bell
//     schedule (8 pairs from 08:30), the physical-education bell schedule (5 periods from 09:00),
//     the faculties and their home buildings -- read from data/calibration/*.csv, which were exported
//     from the anonymised snapshot of the university's timetabling database;
//   * the academic structure: faculties of four archetypes (computing, natural sciences,
//     humanities/social sciences, arts), degree programmes, bachelor years 1-4 and master years
//     1-2, academic groups of realistic size, laboratory subgroups, elective blocks, lecture streams
//     (потоки), a university foreign-language department and physical education;
//   * the curriculum: per (programme, year) a set of courses, each with lecture, practical/seminar
//     and laboratory pairs per week; half a pair per week is a class taught in alternate weeks
//     (чисельник/знаменник);
//   * the teaching staff: departments, lecturers with a target weekly load, lectures given by one
//     lecturer, a share of laboratory classes taught by two;
//   * the constraints a scheduler at LNU actually meets: lecturers' methodical days and part-time
//     availability, evening periods, rooms shared with other faculties, daily load caps, a share of
//     classes fixed in advance (physical education and some university-wide classes), online classes.
//
// The generator is *constructive with a hidden solution*: after the classes are derived from the
// curriculum, it plants a complete schedule with no hard violation -- walking the classes in
// order of difficulty, with a one-level ejection repair -- and derives every availability window
// and every daily cap so that the planted schedule respects them.  A feasible schedule therefore
// provably exists for every instance it writes, and its soft cost is a yardstick for every result.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "../core/model.hpp"

namespace lnu {

using tt::Instance;
using tt::Placement;

/// The four faculty archetypes, which differ in what kind of classes their curricula contain.
enum class Archetype { Computing = 0, Science = 1, Humanities = 2, Arts = 3 };

/// One class type, as a scheduler at LNU names it.
enum class ClassType { Lecture = 0, Practical = 1, Lab = 2, Elective = 3, Language = 4, Sport = 5 };

const char* classTypeName(ClassType t);

struct LnuOptions {
  std::string profile = "faculty";   ///< faculty | multi | university
  std::string calibDir = "data/calibration";
  /// Faculties to include (abbreviations from faculties.csv); empty = chosen by the profile.
  std::vector<std::string> faculties;
  int nFaculties = 4;                ///< for the multi profile when `faculties` is empty
  double scale = 1.0;                ///< multiplies the number of academic groups per year
  int nDays = 5;
  int nMainBells = 8;
  double roomSlack = 1.25;           ///< rooms above the expected peak demand
  double fixedShare = 0.03;          ///< classes, other than sport, fixed in advance
  double sportFixedShare = 0.7;      ///< share of physical-education classes fixed in advance
  double onlineShare = 0.04;
  double twoLecturerLabShare = 0.60;
  double methodicalDayShare = 0.25;  ///< lecturers with a whole free day
  double partTimeShare = 0.15;       ///< lecturers available on two or three days only
  double eveningAvoidShare = 0.4;    ///< lecturers who do not teach in periods 7-8
  double roomBlockShare = 0.10;      ///< rooms partly used by another faculty
  int lecturerCap = 4;               ///< pairs per day for a lecturer (raised to the planted peak)
  int groupCap = 5;                  ///< pairs per day for a group or subgroup
  int roomDomainMax = 16;            ///< rooms in a class's room domain (planted room included)
  /// Physical education on its own bell grid.  Switched off for the small instances of the exact
  /// study, whose model assumes one bell grid.
  bool withSport = true;
  uint64_t seed = 1;
};

/// What each class is, for analysis, figures and the human-readable export.  Indexed like
/// Instance::classes.
struct ClassMeta {
  int faculty = -1;
  int programme = -1;
  int year = 0;
  int course = -1;
  ClassType type = ClassType::Lecture;
  int department = -1;
  std::string label;   ///< e.g. "ПМі-3: Чисельні методи (лаб., підгр. 2)"
};

struct EntityMeta {
  std::string name;    ///< lecturer "Викл. ПМі/12", group "ПМі-31/1", room "Унів.1/215"
  int faculty = -1;
};

struct LnuInstance {
  Instance instance;
  std::vector<Placement> planted;
  std::vector<ClassMeta> classes;
  std::vector<EntityMeta> entities;      ///< indexed by entity id
  std::vector<std::string> buildingNames;
  std::vector<std::string> facultyNames;
  /// Diagnostics of the construction.
  int droppedClasses = 0;   ///< classes that could not be planted and were left out
  int addedRooms = 0;       ///< rooms added during planting beyond the initial inventory
  int ejections = 0;        ///< successful one-level ejections during planting
  std::string summary;      ///< a human-readable account of the instance
};

/// Build an instance. Throws std::runtime_error when the calibration files cannot be read.
LnuInstance generateLnu(const LnuOptions& opt);

/// Write the class and entity metadata as two TSV files next to an instance.
bool writeMeta(const std::string& stem, const LnuInstance& li);

}  // namespace lnu
