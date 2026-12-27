/// @file
/// @brief Fair weighted scheduling for statement families.
///
/// Fixed weights alone let a few heavy families (such as broad SELECT
/// templates) consume most query slots, while dozens of weight=1 families see
/// almost no samples.  The scheduler keeps weighted proportionality but
/// applies:
///   * smooth weighted-fair-queue selection (minimum picks/weight first),
///   * a soft cap on extreme weights,
///   * temporary cooldown + virtual-pick penalty after statement timeouts,
///   * per-family SQL-shape frequency limiting.

#ifndef FAMILY_SCHEDULER_HH
#define FAMILY_SCHEDULER_HH

#include <cstdint>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "sql_shape.hh"

namespace family_scheduler {

struct candidate {
  std::string name;
  int weight = 1;
};

class scheduler {
public:
  struct state {
    std::uint64_t picks = 0;
    long double virtual_picks = 0;
    std::uint64_t timeouts = 0;
    std::uint64_t unexpected = 0;
    std::uint64_t mismatches = 0;
    std::uint64_t generation_failures = 0;
    std::uint64_t last_step = 0;
    std::uint64_t skip_until = 0;
    int cooldown_streak = 0;
  };

  void configure(int max_per_family_shape, int max_weight_cap = 4);
  void reset();

  /// Pick a family name.  Returns an empty string only for an empty input.
  /// The pick counts immediately so repeated generation failures or duplicate
  /// shapes move on to other families.
  std::string pick(const std::vector<candidate> &candidates,
                   std::mt19937_64 &rng);

  /// Record the execution status of a family: ok, expected_error, timeout,
  /// unexpected_error, result_mismatch, or other driver status strings.
  void record_result(const std::string &family, const std::string &status);
  void record_generation_failure(const std::string &family);

  bool try_accept_shape(const std::string &family, const std::string &sql);

  std::uint64_t total_picks() const { return step_; }
  std::uint64_t picks_for(const std::string &family) const;
  std::uint64_t timeouts_for(const std::string &family) const;
  const sql_shape::shape_limiter &shapes() const { return shapes_; }

  std::string stats_json() const;
  static scheduler &global();

private:
  int max_weight_cap_ = 4;
  std::uint64_t step_ = 0;
  std::map<std::string, state> states_;
  std::set<std::string> seen_candidates_;
  sql_shape::shape_limiter shapes_;
};

} // namespace family_scheduler

#endif