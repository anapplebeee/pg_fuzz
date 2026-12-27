/// @file
/// @brief Fair rotation over builtin catalog targets.

#include "target_rotation.hh"

#include <algorithm>
#include <cmath>
#include <limits>
#include <sstream>

namespace target_rotation {

void rotator::configure(bool enabled, bool rotate)
{
  enabled_ = enabled;
  rotate_ = rotate;
  if (!enabled_)
    cycle_seen_.clear();
}

void rotator::reset()
{
  uses_.clear();
  seen_.clear();
  cycle_seen_.clear();
  used_ = 0;
  total_picks_ = 0;
  sweep_counts_ = false;
}

void rotator::record_used(const std::string &id)
{
  if (id.empty())
    return;
  seen_.insert(id);
  auto &uses = uses_[id];
  if (uses == 0)
    ++used_;
  ++uses;
  ++total_picks_;
}

std::uint64_t rotator::uses_for(const std::string &id) const
{
  auto it = uses_.find(id);
  return it == uses_.end() ? 0 : it->second;
}

std::string rotator::pick(const std::vector<target_entry> &entries,
                          std::mt19937_64 &rng)
{
  if (entries.empty())
    return "";
  for (const auto &entry : entries)
    seen_.insert(entry.id);

  if (!enabled_ || !rotate_) {
    // Plain weighted random selection.
    std::uint64_t total = 0;
    for (const auto &entry : entries)
      total += static_cast<std::uint64_t>(entry.weight > 0 ? entry.weight : 1);
    std::uniform_int_distribution<std::uint64_t> dist(1, total);
    std::uint64_t roll = dist(rng);
    for (const auto &entry : entries) {
      std::uint64_t w =
          static_cast<std::uint64_t>(entry.weight > 0 ? entry.weight : 1);
      if (roll <= w) {
        record_used(entry.id);
        return entry.id;
      }
      roll -= w;
    }
    record_used(entries.back().id);
    return entries.back().id;
  }

  // Start a new cycle once every candidate in the current pool has been
  // picked, so all targets rotate instead of a lucky subset repeating.
  bool all_seen = true;
  for (const auto &entry : entries) {
    if (cycle_seen_.count(entry.id) == 0) {
      all_seen = false;
      break;
    }
  }
  if (all_seen)
    cycle_seen_.clear();

  std::string chosen;
  long double best = std::numeric_limits<long double>::infinity();
  std::uint64_t ties = 0;
  for (const auto &entry : entries) {
    if (cycle_seen_.count(entry.id) != 0)
      continue;
    std::uint64_t uses = uses_for(entry.id);
    long double weight =
        static_cast<long double>(entry.weight > 0 ? entry.weight : 1);
    long double score = (static_cast<long double>(uses) + 1.0L) / weight;
    if (chosen.empty() || score < best - 1e-18L) {
      chosen = entry.id;
      best = score;
      ties = 1;
    } else if (std::fabs(score - best) <= 1e-18L) {
      ++ties;
      std::uniform_int_distribution<std::uint64_t> dist(1, ties);
      if (dist(rng) == 1)
        chosen = entry.id;
    }
  }
  if (chosen.empty()) {
    // Defensive fallback; should not happen after cycle reset.
    chosen = entries.front().id;
  }
  cycle_seen_.insert(chosen);
  record_used(chosen);
  return chosen;
}

std::string rotator::stats_json() const
{
  std::uint64_t zero_used = 0;
  std::uint64_t max_uses = 0;
  std::uint64_t min_uses = 0;
  for (const auto &id : seen_) {
    std::uint64_t uses = uses_for(id);
    if (uses == 0)
      ++zero_used;
    else {
      if (min_uses == 0 || uses < min_uses)
        min_uses = uses;
      if (uses > max_uses)
        max_uses = uses;
    }
  }
  std::ostringstream out;
  out << "\"enabled\": " << (enabled_ ? "true" : "false")
      << ", \"rotate\": " << (rotate_ ? "true" : "false")
      << ", \"targets_registered\": " << seen_.size()
      << ", \"targets_used\": " << used_
      << ", \"targets_zero_used\": " << zero_used
      << ", \"total_picks\": " << total_picks_
      << ", \"min_uses\": " << min_uses
      << ", \"max_uses\": " << max_uses;
  return out.str();
}

rotator &rotator::global()
{
  static rotator instance;
  return instance;
}

} // namespace target_rotation