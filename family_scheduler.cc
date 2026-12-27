/// @file
/// @brief Fair weighted scheduling for statement families.

#include "family_scheduler.hh"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <limits>
#include <sstream>

namespace family_scheduler {

namespace {

int effective_weight(int weight, int cap)
{
  if (weight < 1)
    weight = 1;
  if (cap > 0 && weight > cap)
    weight = cap;
  return weight;
}

long double score_for(const scheduler::state &st, int weight, int cap)
{
  long double eff = static_cast<long double>(effective_weight(weight, cap));
  long double picks = static_cast<long double>(st.picks) + st.virtual_picks;
  // +1 keeps unpicked families strictly ahead of families with one pick, and
  // preserves a well-defined score when a family was just penalized.
  return (picks + 1.0L) / eff;
}

} // namespace

void scheduler::configure(int max_per_family_shape, int max_weight_cap)
{
  shapes_.configure(max_per_family_shape);
  max_weight_cap_ = max_weight_cap > 0 ? max_weight_cap : 4;
}

void scheduler::reset()
{
  step_ = 0;
  states_.clear();
  seen_candidates_.clear();
  shapes_.reset();
}

std::string scheduler::pick(const std::vector<candidate> &candidates,
                            std::mt19937_64 &rng)
{
  if (candidates.empty())
    return "";
  bool any_available = false;
  for (const auto &c : candidates) {
    seen_candidates_.insert(c.name);
    auto it = states_.find(c.name);
    if (it == states_.end() || it->second.skip_until <= step_)
      any_available = true;
  }

  std::string chosen;
  long double best = std::numeric_limits<long double>::infinity();
  std::uint64_t ties = 0;
  for (const auto &c : candidates) {
    auto &st = states_[c.name];
    if (any_available && st.skip_until > step_)
      continue;
    long double score = score_for(st, c.weight, max_weight_cap_);
    if (chosen.empty() || score < best - 1e-18L) {
      chosen = c.name;
      best = score;
      ties = 1;
    } else if (std::fabs(score - best) <= 1e-18L) {
      ++ties;
      std::uniform_int_distribution<std::uint64_t> dist(1, ties);
      if (dist(rng) == 1)
        chosen = c.name;
    }
  }
  if (chosen.empty()) {
    // All candidates are cooling down: still pick the least-penalized one.
    for (const auto &c : candidates) {
      auto &st = states_[c.name];
      long double score = score_for(st, c.weight, max_weight_cap_);
      if (chosen.empty() || score < best - 1e-18L) {
        chosen = c.name;
        best = score;
      }
    }
  }
  ++step_;
  auto &st = states_[chosen];
  ++st.picks;
  st.last_step = step_;
  return chosen;
}

void scheduler::record_result(const std::string &family,
                              const std::string &status)
{
  auto &st = states_[family];
  if (status == "timeout") {
    ++st.timeouts;
    ++st.cooldown_streak;
    int cooldown = std::min(200, 20 * st.cooldown_streak);
    int cap = max_weight_cap_;
    // We do not know the original family weight here; use the common weight 1
    // as a conservative penalty unit and add at least one virtual pick.
    st.virtual_picks += static_cast<long double>(std::max(1, cap));
    st.skip_until = step_ + static_cast<std::uint64_t>(cooldown);
    return;
  }
  st.cooldown_streak = 0;
  if (status == "unexpected_error")
    ++st.unexpected;
  else if (status == "result_mismatch")
    ++st.mismatches;
}

void scheduler::record_generation_failure(const std::string &family)
{
  auto &st = states_[family];
  ++st.generation_failures;
  st.virtual_picks += 2.0L;
  st.skip_until = std::max(st.skip_until, step_ + 2);
}

bool scheduler::try_accept_shape(const std::string &family,
                                 const std::string &sql)
{
  return shapes_.try_accept(family, sql);
}

std::uint64_t scheduler::picks_for(const std::string &family) const
{
  auto it = states_.find(family);
  return it == states_.end() ? 0 : it->second.picks;
}

std::uint64_t scheduler::timeouts_for(const std::string &family) const
{
  auto it = states_.find(family);
  return it == states_.end() ? 0 : it->second.timeouts;
}

std::string scheduler::stats_json() const
{
  std::uint64_t distinct_picked = 0;
  std::uint64_t zero_pick = 0;
  std::uint64_t min_picks = 0;
  std::uint64_t max_picks = 0;
  std::uint64_t timeout_families = 0;
  std::uint64_t timeouts = 0;
  std::uint64_t generation_failures = 0;
  std::vector<std::pair<std::uint64_t, std::string> > top_timeouts;

  for (const auto &entry : states_) {
    const state &st = entry.second;
    timeouts += st.timeouts;
    generation_failures += st.generation_failures;
    if (st.timeouts > 0) {
      ++timeout_families;
      top_timeouts.push_back(std::make_pair(st.timeouts, entry.first));
    }
    if (st.picks > 0) {
      ++distinct_picked;
      if (min_picks == 0 || st.picks < min_picks)
        min_picks = st.picks;
      if (st.picks > max_picks)
        max_picks = st.picks;
    }
  }
  for (const auto &name : seen_candidates_) {
    auto it = states_.find(name);
    if (it == states_.end() || it->second.picks == 0)
      ++zero_pick;
  }
  std::sort(top_timeouts.begin(), top_timeouts.end(),
            [](const std::pair<std::uint64_t, std::string> &a,
               const std::pair<std::uint64_t, std::string> &b) {
              if (a.first != b.first)
                return a.first > b.first;
              return a.second < b.second;
            });

  std::ostringstream out;
  out << "\"max_weight_cap\": " << max_weight_cap_
      << ", \"families_seen\": " << seen_candidates_.size()
      << ", \"families_picked\": " << distinct_picked
      << ", \"families_zero_pick\": " << zero_pick
      << ", \"min_picks_per_family\": " << min_picks
      << ", \"max_picks_per_family\": " << max_picks
      << ", \"timeout_families\": " << timeout_families
      << ", \"timeouts\": " << timeouts
      << ", \"generation_failures\": " << generation_failures
      << ", \"shape_dedup\": {" << shapes_.stats_json() << "}"
      << ", \"top_timeout_families\": [";
  for (std::size_t i = 0; i < top_timeouts.size() && i < 8; ++i) {
    if (i)
      out << ", ";
    out << "{\"family\": \"" << top_timeouts[i].second
        << "\", \"timeouts\": " << top_timeouts[i].first << "}";
  }
  out << "]";
  return out.str();
}

scheduler &scheduler::global()
{
  static scheduler instance;
  return instance;
}

} // namespace family_scheduler