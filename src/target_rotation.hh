/// @file
/// @brief Fair rotation over builtin catalog targets.
///
/// The original builtin target picker sampled every call independently from
/// all targetable catalog entries, so a 10-minute run touched only ~7% of the
/// inventory.  This rotator remembers which targets were already exercised
/// and prefers the least-used ones while still varying order randomly.

#ifndef TARGET_ROTATION_HH
#define TARGET_ROTATION_HH

#include <cstdint>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace target_rotation {

struct target_entry {
  std::string id;
  int weight = 1;
};

class rotator {
public:
  void configure(bool enabled, bool rotate);
  bool enabled() const { return enabled_; }
  bool rotate() const { return rotate_; }
  void reset();

  /// Pick a target id; records the pick in the use counters.  Returns an
  /// empty string only for an empty input.
  std::string pick(const std::vector<target_entry> &entries,
                   std::mt19937_64 &rng);

  void record_used(const std::string &id);
  std::uint64_t uses_for(const std::string &id) const;
  std::uint64_t unique_used() const { return used_; }
  std::string stats_json() const;
  static rotator &global();

private:
  bool enabled_ = true;
  bool rotate_ = true;
  std::map<std::string, std::uint64_t> uses_;
  std::set<std::string> seen_;
  std::set<std::string> cycle_seen_;
  std::uint64_t used_ = 0;
  std::uint64_t total_picks_ = 0;
  bool sweep_counts_ = false;
};

} // namespace target_rotation

#endif