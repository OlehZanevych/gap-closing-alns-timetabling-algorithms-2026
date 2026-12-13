// Small utilities shared by the experiment programs: a typed parameter map and a JSON writer.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace tx {

/// Method parameters given as key=value strings.  Every read is recorded, so a run's JSON lists
/// exactly the parameters the method consulted together with the value it used (default or given),
/// and a key that was given but never read is reported as an error rather than silently ignored.
class Params {
 public:
  void set(const std::string& k, const std::string& v) { given_[k] = v; }
  void parseList(const std::string& list) {  // "a=1,b=x"
    std::stringstream ss(list);
    std::string kv;
    while (std::getline(ss, kv, ',')) {
      if (kv.empty()) continue;
      const size_t eq = kv.find('=');
      if (eq == std::string::npos) throw std::runtime_error("parameter without '=': " + kv);
      set(kv.substr(0, eq), kv.substr(eq + 1));
    }
  }
  bool has(const std::string& k) const { return given_.count(k) > 0; }
  std::string str(const std::string& k, const std::string& d) {
    auto it = given_.find(k);
    const std::string v = it == given_.end() ? d : it->second;
    used_[k] = v;
    return v;
  }
  double num(const std::string& k, double d) {
    auto it = given_.find(k);
    double v = d;
    if (it != given_.end()) v = std::stod(it->second);
    std::ostringstream o;
    o.precision(12);
    o << v;
    used_[k] = o.str();
    return v;
  }
  int64_t integer(const std::string& k, int64_t d) { return static_cast<int64_t>(std::llround(num(k, double(d)))); }
  bool flag(const std::string& k, bool d) { return integer(k, d ? 1 : 0) != 0; }
  const std::map<std::string, std::string>& used() const { return used_; }
  std::vector<std::string> unused() const {
    std::vector<std::string> u;
    for (auto& [k, v] : given_)
      if (!used_.count(k)) u.push_back(k);
    return u;
  }

 private:
  std::map<std::string, std::string> given_, used_;
};

/// A minimal streaming JSON writer (objects, arrays, numbers, strings, booleans).
class Json {
 public:
  Json& beginObject() { sep(); out_ << "{"; first_.push_back(true); return *this; }
  Json& endObject() { out_ << "}"; first_.pop_back(); return *this; }
  Json& beginArray() { sep(); out_ << "["; first_.push_back(true); return *this; }
  Json& endArray() { out_ << "]"; first_.pop_back(); return *this; }
  Json& key(const std::string& k) { sep(); str(k); out_ << ":"; pendingValue_ = true; return *this; }
  Json& value(double v) {
    sep();
    if (!std::isfinite(v)) out_ << "null";
    else if (v == std::floor(v) && std::fabs(v) < 9e15) out_ << static_cast<long long>(v);
    else { char b[40]; std::snprintf(b, sizeof b, "%.10g", v); out_ << b; }
    return *this;
  }
  Json& value(int64_t v) { sep(); out_ << v; return *this; }
  Json& value(int v) { return value(static_cast<int64_t>(v)); }
  Json& value(bool v) { sep(); out_ << (v ? "true" : "false"); return *this; }
  Json& value(const std::string& v) { sep(); str(v); return *this; }
  Json& value(const char* v) { return value(std::string(v)); }
  template <class T> Json& kv(const std::string& k, const T& v) { key(k); return value(v); }
  std::string text() const { return out_.str(); }

 private:
  void sep() {
    if (pendingValue_) { pendingValue_ = false; return; }
    if (!first_.empty()) {
      if (!first_.back()) out_ << ",";
      first_.back() = false;
    }
  }
  void str(const std::string& s) {
    out_ << '"';
    for (unsigned char c : s) {
      if (c == '"' || c == '\\') out_ << '\\' << c;
      else if (c == '\n') out_ << "\\n";
      else if (c == '\t') out_ << "\\t";
      else if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); out_ << b; }
      else out_ << c;
    }
    out_ << '"';
  }
  std::ostringstream out_;
  std::vector<bool> first_;
  bool pendingValue_ = false;
};

}  // namespace tx
