// Bounded functional SELECT samples. No schema discovery or query execution.
#include "offline_select.hh"
#include "offline_select_model.hh"
#include "offline_body.hh"
#include "offline_pipeline.hh"

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <vector>

using namespace offline_select_model;

namespace {

std::string shape(const select_ast &);
std::string shape(const expr &e)
{
  if (e.kind == opcode::none) return "-";
  if (e.kind == opcode::field) return "col";
  if (e.kind == opcode::number) return "int";
  std::string result(label(e.kind));
  if (e.kind == opcode::row_number) return result + (e.number ? "(partition,order)" : "(order)");
  if (e.kind == opcode::moving_nonnull_count) return result + "(order,rows_frame)";
  if (e.subquery) {
    if (e.kind == opcode::in_query || e.kind == opcode::not_in_query)
      return result + "(" + shape(e.args.at(0)) + "," + shape(*e.subquery) + ")";
    return result + "(" + shape(*e.subquery) + ")";
  }
  if (e.args.empty()) return result;
  result += "(";
  for (std::size_t n = 0; n < e.args.size(); ++n)
    result += (n ? "," : "") + shape(e.args[n]);
  return result + ")";
}

std::string shape(const select_ast &q)
{
  std::string root("select[");
  for (std::size_t n = 0; n < q.project.size(); ++n)
    root += (n ? "," : "") + shape(q.project[n]);
  root += "](";
  root += q.derived ? "derived:" + shape(*q.derived) : "base";
  root += ";where:" + shape(q.where);
  root += q.group == slot::none ? ";group:-" : ";group:col";
  root += q.order == slot::none ? ";order:-" : ";order:col";
  if (q.join != join_style::none)
    root += (q.join == join_style::inner ? ";inner:" : q.join == join_style::left ? ";left:" : ";full:") + shape(q.join_on);
  if (q.secondary_order != slot::none) root += ";second_order:col";
  if (q.having.kind != opcode::none) root += ";having:" + shape(q.having);
  if (q.distinct) root += ";distinct";
  if (q.with_cte) root += ";with";
  if (q.pagination == limit_style::limit_offset) root += ";limit-offset";
  if (q.pagination == limit_style::offset_fetch) root += ";offset-fetch";
  return root + ")";
}

struct datum {
  bool missing;
  int n;
  datum() : missing(true), n(0) {}
  datum(int x) : missing(false), n(x) {}
};
bool operator==(datum a, datum b)
{ return a.missing == b.missing && (a.missing || a.n == b.n); }

bool nulls_last(datum a, datum b)
{
  if (a.missing != b.missing) return !a.missing;
  return !a.missing && a.n < b.n;
}

using row = std::vector<datum>;
using rows = std::vector<row>;
using scope_row = std::map<slot, datum>;
using batches = std::vector<scope_row>;

const datum null_value;
enum class fixture_kind { baseline, duplicate_null, empty_buckets, empty_items };
const std::array<fixture_kind, 4> fixture_kinds{{fixture_kind::baseline, fixture_kind::duplicate_null,
                                                 fixture_kind::empty_buckets, fixture_kind::empty_items}};
struct fixture {
  fixture_kind kind;
  rows items, buckets;
};

const char *fixture_name(fixture_kind kind)
{
  switch (kind) {
  case fixture_kind::baseline: return "baseline";
  case fixture_kind::duplicate_null: return "duplicate-null";
  case fixture_kind::empty_buckets: return "empty-buckets";
  case fixture_kind::empty_items: return "empty-items";
  }
  throw binding_error("unknown in-memory fixture");
}

fixture make_fixture(fixture_kind kind)
{
  fixture f{kind, {{1, 0, null_value}, {2, 3, 10}, {3, 7, 10},
                   {4, 3, 20}, {5, null_value, 30}},
                  {{10, 3}, {30, 7}, {40, 0}}};
  switch (kind) {
  case fixture_kind::baseline: break;
  case fixture_kind::duplicate_null:
    f.buckets = {{10,3},{10,3},{20,7},{null_value,7},{40,0}};
    break;
  case fixture_kind::empty_buckets: f.buckets.clear(); break;
  case fixture_kind::empty_items: f.items.clear(); break;
  }
  return f;
}

rows evaluate(const fixture &, const select_ast &, const scope_row & = {});
datum evaluate(const fixture &f, const expr &e, const scope_row &r, std::size_t batch_size)
{
  switch (e.kind) {
  case opcode::field: return r.at(e.field);
  case opcode::number: return e.number;
  case opcode::count: return static_cast<int>(batch_size);
  case opcode::exists: return !evaluate(f, *e.subquery, r).empty();
  case opcode::not_exists: return evaluate(f, *e.subquery, r).empty();
  default: break;
  }
  const auto a = evaluate(f, e.args.at(0), r, batch_size);
  if (e.kind == opcode::in_query || e.kind == opcode::not_in_query) {
    bool unknown = false;
    for (const auto &inner : evaluate(f, *e.subquery)) {
      const auto b = inner.at(0);
      if (a.missing || b.missing) unknown = true;
      else if (a == b) return e.kind == opcode::in_query;
    }
    return unknown ? null_value : datum(e.kind == opcode::not_in_query);
  }
  if (e.kind == opcode::is_null) return a.missing;
  if (e.kind == opcode::not_true || e.kind == opcode::lnnvl) return a.missing || !a.n;
  if (e.kind == opcode::choose_int)
    return evaluate(f, e.args.at(!a.missing && a.n ? 1 : 2), r, batch_size);
  if (e.kind == opcode::coalesce_int || e.kind == opcode::nvl_int)
    return a.missing ? evaluate(f, e.args.at(1), r, batch_size) : a;
  const auto b = evaluate(f, e.args.at(1), r, batch_size);
  if (e.kind == opcode::nullif_int) return !a.missing && !b.missing && a.n == b.n ? null_value : a;
  if (e.kind == opcode::disjunction && ((!a.missing && a.n) || (!b.missing && b.n))) return 1;
  if (e.kind == opcode::conjunction && ((!a.missing && !a.n) || (!b.missing && !b.n))) return 0;
  if (a.missing || b.missing) return null_value;
  switch (e.kind) {
  case opcode::gte: return a.n >= b.n;
  case opcode::eq: return a.n == b.n;
  case opcode::disjunction: return a.n || b.n;
  case opcode::conjunction: return a.n && b.n;
  default: throw std::logic_error("not in the fixed offline model");
  }
}

rows evaluate(const fixture &f, const select_ast &q, const scope_row &outer)
{
  rows origin;
  std::vector<slot> names;
  if (q.from == source::items) {
    origin = f.items; names = {slot::item_id, slot::score, slot::item_bucket};
  } else if (q.from == source::buckets) {
    origin = f.buckets; names = {slot::bucket, slot::weight};
  } else {
    origin = evaluate(f, *q.derived); names = {slot::derived_bucket};
  }

  batches from;
  std::vector<bool> matched_right(f.buckets.size());
  for (const auto &entry : origin) {
    auto s = outer;
    for (std::size_t n = 0; n < names.size(); ++n)
      s[names[n]] = entry.at(n);
    if (q.join == join_style::none) {
      from.push_back(std::move(s));
      continue;
    }
    const auto before = from.size();
    for (std::size_t index = 0; index < f.buckets.size(); ++index) {
      const auto &b = f.buckets[index];
      auto joined = s;
      joined[slot::bucket] = b[0];
      joined[slot::weight] = b[1];
      const auto condition = evaluate(f, q.join_on, joined, 0);
      if (!condition.missing && condition.n) {
        from.push_back(std::move(joined));
        matched_right[index] = true;
      }
    }
    if ((q.join == join_style::left || q.join == join_style::full) && from.size() == before) {
      s[slot::bucket] = null_value;
      s[slot::weight] = null_value;
      from.push_back(std::move(s));
    }
  }
  if (q.join == join_style::full) {
    for (std::size_t i = 0; i < f.buckets.size(); ++i)
      if (!matched_right[i])
        from.push_back({{slot::item_id, null_value}, {slot::score, null_value}, {slot::item_bucket, null_value},
                        {slot::bucket, f.buckets[i][0]}, {slot::weight, f.buckets[i][1]}});
  }
  batches selected;
  for (auto &s : from) {
    if (q.where.kind != opcode::none) {
      const auto r = evaluate(f, q.where, s, 0);
      if (r.missing || !r.n) continue;
    }
    selected.push_back(std::move(s));
  }
  if (q.order != slot::none) {
    std::stable_sort(selected.begin(), selected.end(), [&](const scope_row &a, const scope_row &b) {
      const auto lhs = a.at(q.order), rhs = b.at(q.order);
      if (lhs == rhs && q.secondary_order != slot::none)
        return nulls_last(a.at(q.secondary_order), b.at(q.secondary_order));
      return nulls_last(lhs, rhs);
    });
  }
  std::vector<batches> groups;
  if (q.group != slot::none) {
    for (const auto &s : selected) {
      const auto found = std::find_if(groups.begin(), groups.end(), [&](const batches &g) {
        return g.front().at(q.group) == s.at(q.group);
      });
      if (found == groups.end()) groups.push_back({s}); else found->push_back(s);
    }
  } else if (q.project.front().kind == opcode::count) {
    groups.push_back(selected);
  } else {
    for (const auto &s : selected) groups.push_back({s});
  }
  rows result;
  for (std::size_t n = 0; n < groups.size(); ++n) {
    const auto &g = groups[n];
    const auto s = g.empty() ? scope_row{} : g.front();
    if (q.having.kind != opcode::none) {
      const auto r = evaluate(f, q.having, s, g.size());
      if (r.missing || !r.n) continue;
    }
    row projected;
    for (const auto &p : q.project) {
      if (p.kind == opcode::row_number) {
        int rank = 0;
        for (std::size_t j = 0; j <= n; ++j)
          if (!p.number || selected[n].at(slot::item_bucket) == selected[j].at(slot::item_bucket)) ++rank;
        projected.push_back(rank);
      } else if (p.kind == opcode::moving_nonnull_count) {
        int count = 0;
        auto preceding = static_cast<std::size_t>(p.number);
        for (std::size_t j = n < preceding ? 0 : n - preceding; j <= n; ++j)
          if (!selected[j].at(slot::score).missing) ++count;
        projected.push_back(count);
      } else {
        projected.push_back(evaluate(f, p, s, g.size()));
      }
    }
    if (!q.distinct || std::find(result.begin(), result.end(), projected) == result.end())
      result.push_back(std::move(projected));
  }
  if (q.pagination != limit_style::none) {
    const auto start = std::min<std::size_t>(result.size(), q.offset);
    const auto count = std::min<std::size_t>(result.size() - start, q.limit);
    return rows(result.begin() + start, result.begin() + start + count);
  }
  return result;
}

// Independent exact values: not calculated from the tree or its evaluator.
rows golden(family f, int bound)
{
  if (f == family::project) return {{1,0},{2,3},{3,7},{4,3},{5,null_value}};
  if (f == family::filter || f == family::null_filter) {
    rows ans = bound == 0 ? rows{{1,0},{2,3},{3,7},{4,3}} :
               bound == 3 ? rows{{2,3},{3,7},{4,3}} : rows{{3,7}};
    if (f == family::null_filter) ans.push_back({5,null_value});
    return ans;
  }
  if (f == family::derived_count) return {{bound == 0 ? 4 : bound == 3 ? 3 : 1}};
  if (f == family::grouped_count)
    return bound == 0 ? rows{{10,2},{20,1},{null_value,1}} :
           bound == 3 ? rows{{10,2},{20,1}} : rows{{10,1}};
  if (f == family::correlated_not_exists) return {{1},{4}};
  if (f == family::filtered_exists && bound == 7) return {{5}};
  return {{2},{3},{5}};
}

bool parse_seed(const std::string &token, std::uint32_t &value)
{
  if (token.empty() || token.size() > 10) return false;
  std::uint64_t n = 0;
  for (auto c : token) {
    if (c < '0' || c > '9') return false;
    n = n * 10 + static_cast<unsigned>(c - '0');
  }
  if (n > std::numeric_limits<std::uint32_t>::max()) return false;
  value = static_cast<std::uint32_t>(n);
  return true;
}

void json(std::ostream &out, const std::string &str)
{
  out << '"';
  for (char c : str) {
    if (c == '\n') { out << "\\n"; continue; }
    if (c == '"' || c == '\\') out << '\\';
    out << c;
  }
  out << '"';
}

void json(std::ostream &out, const rows &result)
{
  out << '[';
  for (std::size_t i = 0; i < result.size(); ++i) {
    if (i) out << ',';
    out << '[';
    for (std::size_t j = 0; j < result[i].size(); ++j) {
      if (j) out << ',';
      auto d = result[i][j];
      if (d.missing) out << "null"; else out << d.n;
    }
    out << ']';
  }
  out << ']';
}

enum class expanded_family {
  inner_join, left_join, null_default, searched_case, distinct_bucket, grouped_having, ordered_page, cte_group,
  membership, nullif_projection, nullif_filter, truth_projection, truth_filter, full_join, set_combinations, row_number_window, moving_count_window
};
struct family_entry {
  expanded_family family;
  const char *name;
  unsigned variants;
};
const std::array<family_entry, 9> expanded{{
  {expanded_family::inner_join, "inner_join", 3}, {expanded_family::left_join, "left_join", 3},
  {expanded_family::null_default, "null_default", 3}, {expanded_family::searched_case, "searched_case", 6},
  {expanded_family::distinct_bucket, "distinct_bucket", 4}, {expanded_family::grouped_having, "grouped_having", 3},
  {expanded_family::ordered_page, "ordered_page", 6}, {expanded_family::cte_group, "cte_group", 3},
  {expanded_family::membership, "membership", 6}
}};

const std::array<family_entry, 4> breadth_extras{{
  {expanded_family::full_join, "full_outer_join", 2}, {expanded_family::set_combinations, "set_operations", 6},
  {expanded_family::row_number_window, "row_number_window", 2},
  {expanded_family::moving_count_window, "moving_count_window", 2}
}};
const std::array<family_entry, 2> null_branches{{
  {expanded_family::nullif_projection, "nullif_projection", 6},
  {expanded_family::nullif_filter, "nullif_filter", 6}
}};
const std::array<family_entry, 2> truth_branches{{
  {expanded_family::truth_projection, "truth_projection", 6},
  {expanded_family::truth_filter, "truth_filter", 6}
}};
enum class select_suite { standard, breadth, null_branches, truth_branches };

const std::array<set_style, 6> sets{{
  set_style::union_distinct, set_style::union_all, set_style::intersect_distinct, set_style::intersect_all,
  set_style::except_distinct, set_style::except_all
}};

select_ast build_expanded(dialect profile, const family_entry &entry, unsigned index)
{
  if (index >= entry.variants) throw binding_error("unknown fixture variant");
  select_ast q;
  q.profile = profile;
  q.order = slot::item_id;
  auto id = field(slot::item_id), score = field(slot::score);
  auto by = operation(opcode::gte, {score, number(thresholds[index % 3])});
  switch (entry.family) {
  case expanded_family::truth_projection: case expanded_family::truth_filter: {
    const auto condition = index < 3 ? by :
      operation(opcode::eq, {score, number(thresholds[index % 3])});
    const auto not_true = operation(profile == dialect::ivory_oracle ? opcode::lnnvl : opcode::not_true,
      {condition});
    if (entry.family == expanded_family::truth_projection)
      q.project = {id, operation(opcode::choose_int, {not_true, number(1), number(0)})};
    else {
      q.project = {id, score};
      q.where = not_true;
    }
    break;
  }
  case expanded_family::nullif_projection: {
    const auto bound = number(thresholds[index % 3]);
    q.project = {id, index < 3 ? operation(opcode::nullif_int, {score, bound})
                              : operation(opcode::nullif_int, {bound, score})};
    break;
  }
  case expanded_family::nullif_filter: {
    const auto weight = field(slot::weight);
    const auto trimmed = operation(opcode::nullif_int, {weight, number(thresholds[index % 3])});
    q.from = source::buckets;
    q.project = {field(slot::bucket), weight};
    q.where = index < 3 ? operation(opcode::is_null, {trimmed}) : operation(opcode::eq, {trimmed, weight});
    q.order = slot::bucket;
    break;
  }
  case expanded_family::inner_join: case expanded_family::left_join: case expanded_family::full_join: {
    const auto key = operation(opcode::eq, {field(slot::bucket), field(slot::item_bucket)});
    q.project = {id, field(slot::weight)};
    q.join = entry.family == expanded_family::inner_join ? join_style::inner : join_style::left;
    if (entry.family == expanded_family::full_join) {
      q.join = join_style::full;
      q.project[1] = field(slot::bucket);
      q.secondary_order = slot::bucket;
    }
    q.join_on = q.join == join_style::full && index == 0 ? key : operation(opcode::conjunction, {
      key, operation(opcode::gte, {field(slot::weight), number(q.join == join_style::full ? 7 : thresholds[index])})});
    break;
  }
  case expanded_family::row_number_window: case expanded_family::moving_count_window: {
    const bool moving = entry.family == expanded_family::moving_count_window;
    expr e(moving ? opcode::moving_nonnull_count : opcode::row_number);
    e.number = index + (moving ? 1 : 0);
    q.project = {id, e};
    break;
  }
  case expanded_family::set_combinations:
    throw binding_error("set variants must bind both SELECT operands");
  case expanded_family::null_default:
    q.project = {id, operation(profile == dialect::postgres ? opcode::coalesce_int : opcode::nvl_int,
                               {score, number(thresholds[index])})};
    break;
  case expanded_family::searched_case:
    q.project = {id, operation(opcode::choose_int, {by, score, number(index < 3 ? 1 : 7)})};
    break;
  case expanded_family::distinct_bucket:
    q.project = {field(slot::item_bucket)};
    q.order = slot::item_bucket;
    q.distinct = true;
    if (index) q.where = operation(opcode::gte, {score, number(thresholds[index - 1])});
    break;
  case expanded_family::grouped_having:
    q.project = {field(slot::item_bucket), expr(opcode::count)};
    q.order = q.group = slot::item_bucket;
    q.having = operation(opcode::gte, {expr(opcode::count), number(index + 1)});
    break;
  case expanded_family::ordered_page:
    q.project = {id, score};
    q.pagination = profile == dialect::postgres ? limit_style::limit_offset : limit_style::offset_fetch;
    q.offset = index / 2;
    q.limit = index % 2 + 1;
    break;
  case expanded_family::cte_group:
    q = build(family::grouped_count, thresholds[index]);
    q.profile = profile;
    q.with_cte = true;
    break;
  case expanded_family::membership:
    q.project = {id};
    q.where = operation(index < 3 ? opcode::in_query : opcode::not_in_query, {field(slot::item_bucket)});
    q.where.subquery = std::make_shared<select_ast>();
    q.where.subquery->profile = profile;
    q.where.subquery->from = source::buckets;
    q.where.subquery->project = {field(slot::bucket)};
    q.where.subquery->where = operation(opcode::gte, {field(slot::weight), number(thresholds[index % 3])});
    break;
  }
  return q;
}

// Golden fixture rows independent of operator traversal, join construction,
// pagination and rendering. Index order is documented by --all.
rows golden_expanded(expanded_family f, unsigned n)
{
  switch (f) {
  case expanded_family::inner_join:
    return n < 2 ? rows{{2,3},{3,3},{5,7}} : rows{{5,7}};
  case expanded_family::left_join:
    return n < 2 ? rows{{1,null_value},{2,3},{3,3},{4,null_value},{5,7}} :
                   rows{{1,null_value},{2,null_value},{3,null_value},{4,null_value},{5,7}};
  case expanded_family::null_default: {
    const std::array<int, 3> fills{{0,3,7}};
    return {{1,0},{2,3},{3,7},{4,3},{5,fills.at(n)}};
  }
  case expanded_family::searched_case: {
    const rows cases[] = {
      {{1,0},{2,3},{3,7},{4,3},{5,1}}, {{1,1},{2,3},{3,7},{4,3},{5,1}},
      {{1,1},{2,1},{3,7},{4,1},{5,1}}, {{1,0},{2,3},{3,7},{4,3},{5,7}},
      {{1,7},{2,3},{3,7},{4,3},{5,7}}, {{1,7},{2,7},{3,7},{4,7},{5,7}}
    };
    return cases[n];
  }
  case expanded_family::distinct_bucket: {
    const rows cases[] = { {{10},{20},{30},{null_value}}, {{10},{20},{null_value}},
                           {{10},{20}}, {{10}} };
    return cases[n];
  }
  case expanded_family::grouped_having:
    if (n == 0) return {{10,2},{20,1},{30,1},{null_value,1}};
    if (n == 1) return {{10,2}};
    return {};
  case expanded_family::ordered_page: {
    const rows cases[] = { {{1,0}}, {{1,0},{2,3}}, {{2,3}}, {{2,3},{3,7}},
                           {{3,7}}, {{3,7},{4,3}} };
    return cases[n];
  }
  case expanded_family::cte_group:
    if (n == 0) return {{10,2},{20,1},{null_value,1}};
    if (n == 1) return {{10,2},{20,1}};
    return {{10,1}};
  case expanded_family::membership:
    if (n < 2) return {{2},{3},{5}};
    if (n == 2) return {{5}};
    if (n < 5) return {{4}};
    return {{2},{3},{4}};
  case expanded_family::nullif_filter: case expanded_family::nullif_projection:
  case expanded_family::truth_filter: case expanded_family::truth_projection:
  case expanded_family::full_join: case expanded_family::set_combinations:
    break; // Both depend on the two input tables; checked above baseline-only expectations.
  case expanded_family::row_number_window:
    return n == 0 ? rows{{1,1},{2,2},{3,3},{4,4},{5,5}} : rows{{1,1},{2,1},{3,2},{4,1},{5,1}};
  case expanded_family::moving_count_window:
    return n == 0 ? rows{{1,1},{2,2},{3,2},{4,2},{5,1}} : rows{{1,1},{2,2},{3,3},{4,3},{5,2}};
  }
  throw binding_error("unknown fixture family");
}

struct result_case {
  std::string family, shape, text;
  unsigned variant;
  rows model_rows, expected_rows;
};

using expanded_choice = std::pair<const family_entry *, unsigned>;

std::vector<const family_entry *> entries_for(select_suite suite)
{
  std::vector<const family_entry *> entries;
  if (suite == select_suite::null_branches) for (const auto &e : null_branches) entries.push_back(&e);
  else if (suite == select_suite::truth_branches) for (const auto &e : truth_branches) entries.push_back(&e);
  else for (const auto &e : expanded) entries.push_back(&e);
  if (suite == select_suite::breadth) for (const auto &e : breadth_extras) entries.push_back(&e);
  return entries;
}

std::vector<expanded_choice> choose_expanded(bool all, std::uint32_t seed, select_suite suite = select_suite::standard)
{
  const auto entries = entries_for(suite);
  std::vector<expanded_choice> result;
  if (all) {
    for (const auto *entry : entries)
      for (unsigned n = 0; n < entry->variants; ++n) result.emplace_back(entry, n);
  } else {
    std::uint64_t state = seed;
    const auto *entry = entries[next_sample(state) % entries.size()];
    result.emplace_back(entry, next_sample(state) % entry->variants);
  }
  return result;
}

rows grouped_full_expected(fixture_kind f, unsigned n)
{
  if (f == fixture_kind::empty_items) return {{null_value,10},{null_value,30},{null_value,40}};
  if (f == fixture_kind::empty_buckets)
    return {{1,null_value},{2,null_value},{3,null_value},{4,null_value},{5,null_value}};
  if (f == fixture_kind::duplicate_null) {
    if (n == 0) return {{1,null_value},{2,10},{2,10},{3,10},{3,10},{4,20},{5,null_value},
                        {null_value,40},{null_value,null_value}};
    return {{1,null_value},{2,null_value},{3,null_value},{4,20},{5,null_value},
            {null_value,10},{null_value,10},{null_value,40},{null_value,null_value}};
  }
  if (n == 0) return {{1,null_value},{2,10},{3,10},{4,null_value},{5,30},{null_value,40}};
  return {{1,null_value},{2,null_value},{3,null_value},{4,null_value},{5,30},
          {null_value,10},{null_value,40}};
}

rows set_expected(fixture_kind f, unsigned n)
{
  static const std::array<rows, 6> baseline{{
    {{10},{20},{30},{40},{null_value}}, {{10},{10},{10},{20},{30},{30},{40},{null_value}},
    {{10},{30}}, {{10},{30}}, {{20},{null_value}}, {{10},{20},{null_value}}
  }};
  static const std::array<rows, 6> duplicates{{
    {{10},{20},{30},{40},{null_value}}, {{10},{10},{10},{10},{20},{20},{30},{40},{null_value},{null_value}},
    {{10},{20},{null_value}}, {{10},{10},{20},{null_value}}, {{30}}, {{30}}
  }};
  static const std::array<rows, 6> no_right{{
    {{10},{20},{30},{null_value}}, {{10},{10},{20},{30},{null_value}},
    {}, {}, {{10},{20},{30},{null_value}}, {{10},{10},{20},{30},{null_value}}
  }};
  static const std::array<rows, 6> no_left{{
    {{10},{30},{40}}, {{10},{30},{40}}, {}, {}, {}, {}
  }};
  return (f == fixture_kind::baseline ? baseline : f == fixture_kind::duplicate_null ? duplicates :
          f == fixture_kind::empty_buckets ? no_right : no_left).at(n);
}

rows evaluate_set(set_style mode, rows left, rows right)
{
  rows result;
  bool unique = mode == set_style::union_distinct || mode == set_style::intersect_distinct ||
                mode == set_style::except_distinct;
  auto emit = [&](const row &r) {
    if (!unique || std::find(result.begin(), result.end(), r) == result.end()) result.push_back(r);
  };
  if (mode == set_style::union_distinct || mode == set_style::union_all) {
    for (const auto &r : left) emit(r);
    for (const auto &r : right) emit(r);
  } else {
    bool intersect = mode == set_style::intersect_distinct || mode == set_style::intersect_all;
    for (const auto &r : left) {
      auto pos = std::find(right.begin(), right.end(), r);
      auto present = pos != right.end();
      if (present == intersect) emit(r);
      if (!unique && present) right.erase(pos);
    }
  }
  std::sort(result.begin(), result.end(), [](const row &a, const row &b) {
    return nulls_last(a.at(0), b.at(0));
  });
  return result;
}

rows fixture_expected(fixture_kind f, expanded_family kind, unsigned n)
{
  if (kind == expanded_family::truth_projection || kind == expanded_family::truth_filter) {
    const auto data = make_fixture(f);
    const int bound = thresholds.at(n % 3);
    rows out;
    for (const auto &item : data.items) {
      const auto score = item[1];
      const bool neg = score.missing || (n < 3 ? score.n < bound : score.n != bound);
      if (kind == expanded_family::truth_projection) out.push_back({item[0], neg ? 1 : 0});
      else if (neg) out.push_back({item[0], score});
    }
    return out;
  }
  if (kind == expanded_family::nullif_projection || kind == expanded_family::nullif_filter) {
    const auto data = make_fixture(f);
    const int bound = thresholds.at(n % 3);
    rows out;
    if (kind == expanded_family::nullif_projection) {
      for (const auto &item : data.items) {
        auto score = item[1];
        out.push_back({item[0], (!score.missing && score.n == bound) ? null_value :
                                  (n < 3 ? score : datum(bound))});
      }
    } else {
      for (const auto &b : data.buckets) {
        const auto w = b[1];
        const bool keep = n < 3 ? (w.missing || w.n == bound) : (!w.missing && w.n != bound);
        if (keep) out.push_back(b);
      }
      std::stable_sort(out.begin(), out.end(), [](const row &x, const row &y) { return nulls_last(x[0], y[0]); });
    }
    return out;
  }
  if (kind == expanded_family::full_join) return grouped_full_expected(f, n);
  if (f == fixture_kind::empty_items) return {};
  if (f == fixture_kind::empty_buckets) {
    if (kind == expanded_family::inner_join) return {};
    if (kind == expanded_family::left_join)
      return {{1,null_value},{2,null_value},{3,null_value},{4,null_value},{5,null_value}};
    if (kind == expanded_family::membership)
      return n < 3 ? rows{} : rows{{1},{2},{3},{4},{5}};
  }
  if (f == fixture_kind::duplicate_null) {
    if (kind == expanded_family::inner_join)
      return n < 2 ? rows{{2,3},{2,3},{3,3},{3,3},{4,7}} : rows{{4,7}};
    if (kind == expanded_family::left_join)
      return n < 2 ? rows{{1,null_value},{2,3},{2,3},{3,3},{3,3},{4,7},{5,null_value}} :
                     rows{{1,null_value},{2,null_value},{3,null_value},{4,7},{5,null_value}};
    if (kind == expanded_family::membership) {
      if (n < 2) return {{2},{3},{4}};
      if (n == 2) return {{4}};
      return {};
    }
  }
  return golden_expanded(kind, n);
}

result_case render_expanded(dialect d, ::scope &root, const fixture &f, expanded_choice choice)
{
  auto entry = choice.first;
  auto variant = choice.second;
  if (entry->family == expanded_family::set_combinations) {
    select_ast lhs, rhs;
    lhs.profile = rhs.profile = d;
    lhs.project = {field(slot::item_bucket)};
    rhs.from = source::buckets;
    rhs.project = {field(slot::bucket)};
    set_style mode = sets.at(variant);
    root.new_stmt();
    bound_set bound(root, mode, lhs, rhs);
    std::ostringstream text;
    text << bound << ';';
    std::string signature = std::string(label(mode)) + "(" + shape(lhs) + "," + shape(rhs) + ")";
    return result_case{entry->name, signature, text.str(), variant,
                       evaluate_set(mode, evaluate(f,lhs), evaluate(f,rhs)), set_expected(f.kind,variant)};
  }
  auto q = build_expanded(d, *entry, variant);
  root.new_stmt();
  bound_select bound(nullptr, root, q);
  std::ostringstream text;
  text << bound << ';';
  return result_case{entry->name, shape(q), text.str(), variant,
                     evaluate(f, q), fixture_expected(f.kind, entry->family, variant)};
}

std::vector<result_case> expanded_select(dialect d, bool all, std::uint32_t seed)
{
  sample_catalog catalog;
  ::scope root;
  catalog.fill_scope(root);
  const auto data = make_fixture(fixture_kind::baseline);
  std::vector<result_case> result;
  for (auto choice : choose_expanded(all, seed))
    result.push_back(render_expanded(d, root, data, choice));
  return result;
}

int report_expanded(std::ostream &destination, dialect d, bool body, bool all, std::uint32_t seed)
{
  std::ostringstream text;
  text << "{\"format\":\"sqlsmith-offline-dialects-v2\",\"profile\":";
  json(text, d == dialect::postgres ? "postgres" : "ivory-oracle");
  text << ",\"kind\":";
  json(text, body ? "procedure" : "select");
  text << ",\"seed\":";
  if (all) text << "null"; else text << seed;
  text << ",\"cases\":[";
  std::set<std::string> families, shapes;
  unsigned generated = 0, matched = 0;
  auto start = [&](const std::string &name, const std::string &shape_key, unsigned variant, bool good) {
    if (generated++) text << ',';
    text << "{\"family\":"; json(text, name);
    text << ",\"shape\":"; json(text, shape_key);
    text << ",\"variant\":" << variant << ",\"model_match\":" << (good ? "true" : "false");
    families.insert(name);
    shapes.insert(shape_key);
    if (good) ++matched;
  };
  unsigned declared_families = body ? offline_body::family_count() : expanded.size();
  unsigned declared_variants = body ? offline_body::variant_count() : 0;
  if (body) {
    for (const auto &c : offline_body::build(all, seed)) {
      start(c.family, c.shape, c.variant, c.model_local == c.expected_local);
      text << ",\"body\":"; json(text, c.text);
      text << ",\"model_local\":" << c.model_local << ",\"expected_local\":" << c.expected_local << '}';
    }
  } else {
    for (const auto &entry : expanded) declared_variants += entry.variants;
    for (const auto &c : expanded_select(d, all, seed)) {
      start(c.family, c.shape, c.variant, c.model_rows == c.expected_rows);
      text << ",\"sql\":"; json(text, c.text);
      text << ",\"model_rows\":"; json(text, c.model_rows);
      text << ",\"expected_rows\":"; json(text, c.expected_rows);
      text << '}';
    }
  }
  bool ok = matched == generated && (all ? generated == declared_variants && families.size() == declared_families
                                        : generated == 1);
  text << "],\"post_test\":{\"families_generated\":" << families.size()
       << ",\"families_declared\":" << declared_families << ",\"distinct_shapes\":" << shapes.size()
       << ",\"variants_generated\":" << generated << ",\"variants_declared\":" << declared_variants
       << ",\"variants_matched\":" << matched
       << ",\"database_connected\":false,\"database_executed\":false,"
          "\"parser_validation\":\"NOT_RUN\",\"syntax_production_coverage\":null,"
          "\"status\":\"" << (ok ? "PASS" : "FAIL") << "\"}}\n";
  destination << text.str();
  return ok ? 0 : 1;
}

// Prepare only the catalog and bounded data that the selected interpreter
// actually consumes. The recipe is compiled in; no caller-supplied SQL/files.
void validate_fixture(const sample_catalog &catalog, const fixture &f)
{
  auto row_checks = [](const rows &data, std::size_t columns) {
    if (data.size() > 8) throw binding_error("synthetic row bound exceeded");
    for (const auto &r : data)
      if (r.size() != columns) throw binding_error("synthetic row width mismatch");
  };
  if (catalog.tables.size() != 2 || catalog.tables[0].name != "sample_items" ||
      catalog.tables[1].name != "sample_buckets")
    throw binding_error("unknown synthetic catalog");
  for (const auto &table : catalog.tables)
    for (const auto &c : table.cols)
      if (c.type != catalog.inttype) throw binding_error("unexpected fixture column type");
  row_checks(f.items, catalog.tables[0].cols.size());
  row_checks(f.buckets, catalog.tables[1].cols.size());
  std::set<int> ids;
  for (const auto &item : f.items) {
    if (item.empty() || item[0].missing || !ids.insert(item[0].n).second)
      throw binding_error("fixture needs a unique item sort key");
  }
}

unsigned nullable_values(const rows &r)
{
  unsigned result = 0;
  for (const auto &row : r)
    for (const auto &d : row)
      if (d.missing) ++result;
  return result;
}

unsigned duplicate_rows(const rows &r)
{
  unsigned result = 0;
  for (auto it = r.begin(); it != r.end(); ++it)
    if (std::find(r.begin(), it, *it) != it) ++result;
  return result;
}

void write_fixture(std::ostream &out, const fixture &f)
{
  out << "{\"id\":";
  json(out, fixture_name(f.kind));
  out << ",\"item_rows\":" << f.items.size() << ",\"bucket_rows\":" << f.buckets.size()
      << ",\"null_values\":" << nullable_values(f.items) + nullable_values(f.buckets)
      << ",\"duplicate_rows\":" << duplicate_rows(f.items) + duplicate_rows(f.buckets)
      << ",\"sample_items\":";
  json(out, f.items);
  out << ",\"sample_buckets\":";
  json(out, f.buckets);
  out << '}';
}

std::string row_json(const rows &result)
{
  std::ostringstream out;
  json(out, result);
  return out.str();
}

std::vector<fixture_kind> choose_fixtures(bool all, std::uint32_t seed, bool chosen, fixture_kind kind)
{
  if (chosen) return {kind};
  if (all) return {fixture_kinds.begin(), fixture_kinds.end()};
  // Separate deterministic choice so the fixture never changes the original AST seed stream.
  std::uint64_t state = UINT64_C(0x98dbaab2b3c311e7) ^ seed;
  return {fixture_kinds[next_sample(state) % fixture_kinds.size()]};
}

int report_pipeline(std::ostream &out, dialect d, bool body, bool all, std::uint32_t seed,
                    bool fixture_selected, fixture_kind chosen_fixture, select_suite suite)
{
  using offline_pipeline::phase_status;
  using offline_pipeline::name;
  const bool breadth = suite == select_suite::breadth;
  const auto entries = entries_for(suite);
  unsigned declared_variants = 0;
  for (auto entry : entries) declared_variants += entry->variants;
  auto kinds = body ? std::vector<fixture_kind>{} : choose_fixtures(all, seed, fixture_selected, chosen_fixture);
  const auto planned_variants = all ? (body ? offline_body::variant_count(breadth) : declared_variants) : 1;
  const auto planned_families = all ? (body ? offline_body::family_count(breadth)
    : entries.size()) : 1;
  const auto planned_shapes = all ? (body ? (breadth ? 10 : 6)
    : (suite == select_suite::standard ? 11 : breadth ? 22 : 4)) : 1;
  offline_pipeline::planned plan{
    static_cast<unsigned>(planned_variants * (body ? 1 : kinds.size())),
    planned_variants, static_cast<unsigned>(planned_families), static_cast<unsigned>(planned_shapes)
  };

  std::unique_ptr<sample_catalog> catalog;
  ::scope root;
  std::vector<fixture> ready;
  offline_body::local_inputs locals{};
  auto result = offline_pipeline::run(plan, [&] {
    if (body) {
      locals = offline_body::prepare_inputs();
      if (locals != offline_body::local_inputs{{0,1,2,3}})
        throw binding_error("procedure fixture requires four local integer inputs");
    } else {
      catalog.reset(new sample_catalog());
      catalog->fill_scope(root);
      for (auto kind : kinds) {
        auto data = make_fixture(kind);
        validate_fixture(*catalog, data);
        ready.push_back(std::move(data));
      }
    }
  }, [&](const offline_pipeline::add_trial &add) {
    if (body) {
      for (const auto &x : offline_body::build(all, seed, locals, breadth))
        add({"local-int", x.family, x.shape, x.variant, x.model_local == x.expected_local,
             x.text, std::to_string(x.model_local), std::to_string(x.expected_local)});
    } else {
      const auto choices = choose_expanded(all, seed, suite);
      for (const auto &f : ready)
        for (auto choice : choices) {
          auto x = render_expanded(d, root, f, choice);
          add({fixture_name(f.kind), x.family, x.shape, x.variant, x.model_rows == x.expected_rows,
               x.text, row_json(x.model_rows), row_json(x.expected_rows)});
        }
    }
  });

  // Emit once after accounting, including phases that did not run and partial
  // observations on failures. No user text or SQL can be fed into the pipeline.
  std::ostringstream text;
  text << "{\"format\":\"sqlsmith-offline-pipeline-v3\",\"profile\":";
  json(text, d == dialect::postgres ? "postgres" : "ivory-oracle");
  text << ",\"kind\":";
  json(text, body ? "procedure" : "select");
  if (suite == select_suite::truth_branches) text << ",\"suite\":\"truth-branches\"";
  if (suite == select_suite::null_branches) text << ",\"suite\":\"null-branches\"";
  if (breadth) text << ",\"suite\":\"breadth\"";
  text << ",\"seed\":";
  if (all) text << "null"; else text << seed;
  text << ",\"phase_order\":[";
  for (std::size_t i = 0; i < result.phase_order.size(); ++i) {
    if (i) text << ',';
    json(text, result.phase_order[i]);
  }
  text << "],\"pre_test\":{\"status\":";
  json(text, name(result.pre));
  text << ",\"fixture_source\":\"compiled_synthetic\",\"catalog\":";
  if (!catalog || result.pre != phase_status::pass) text << "null";
  else {
    text << '[';
    for (std::size_t t = 0; t < catalog->tables.size(); ++t) {
      if (t) text << ',';
      const auto &table = catalog->tables[t];
      text << "{\"table\":"; json(text, table.name);
      text << ",\"columns\":[";
      for (std::size_t c = 0; c < table.cols.size(); ++c) {
        if (c) text << ',';
        text << "{\"name\":"; json(text, table.cols[c].name);
        text << ",\"type\":"; json(text, table.cols[c].type->name);
        text << '}';
      }
      text << "]}";
    }
    text << ']';
  }
  text << ",\"fixtures\":[";
  if (result.pre == phase_status::pass) {
    if (body) {
      text << "{\"id\":\"local-int\",\"initial_locals\":[";
      for (std::size_t i = 0; i < locals.size(); ++i) {
        if (i) text << ',';
        text << locals[i];
      }
      text << "]}";
    } else {
      for (std::size_t i = 0; i < ready.size(); ++i) {
        if (i) text << ',';
        write_fixture(text, ready[i]);
      }
    }
  }
  text << "]},\"doing_test\":{\"status\":";
  json(text, name(result.doing));
  text << ",\"cases\":[";
  for (std::size_t i = 0; i < result.results.size(); ++i) {
    const auto &trial = result.results[i];
    if (i) text << ',';
    text << "{\"fixture\":"; json(text, trial.fixture);
    text << ",\"family\":"; json(text, trial.family);
    text << ",\"shape\":"; json(text, trial.shape);
    text << ",\"variant\":" << trial.variant
         << ",\"model_match\":" << (trial.matched ? "true" : "false");
    text << (body ? ",\"body\":" : ",\"sql\":"); json(text, trial.text);
    text << (body ? ",\"model_local\":" : ",\"model_rows\":") << trial.model_json;
    text << (body ? ",\"expected_local\":" : ",\"expected_rows\":") << trial.expected_json << '}';
  }
  text << "]},\"post_test\":{\"status\":";
  json(text, name(result.post));
  text << ",\"exit_code\":" << result.exit_code
       << ",\"trials_planned\":" << plan.trials << ",\"trials_observed\":" << result.results.size()
       << ",\"trials_matched\":" << result.passed << ",\"trials_mismatched\":" << result.results.size() - result.passed
       << ",\"families_generated\":" << result.families << ",\"variants_generated\":" << result.variants
       << ",\"distinct_shapes\":" << result.shapes
       << ",\"trial_pass_rate\":";
  if (result.results.empty()) text << "null";
  else text << "{\"matched\":" << result.passed << ",\"observed\":" << result.results.size() << '}';
  text << ",\"error\":";
  if (result.error_stage.empty()) text << "null";
  else {
    text << "{\"stage\":"; json(text, result.error_stage);
    text << ",\"reason\":"; json(text, result.error_reason);
    text << '}';
  }
  text << ",\"parser_validation\":\"NOT_RUN\",\"database_validation\":\"NOT_RUN\","
          "\"database_connected\":false,\"database_executed\":false,\"syntax_production_coverage\":null,"
          "\"fixed_regression_counted\":false}}\n";
  out << text.str();
  return result.exit_code;
}

struct chosen {
  family f;
  int bound;
};

void usage(std::ostream &out)
{
  out << "Usage: sqlsmith --offline-select (--seed=uint32 | --all)\n"
      << "Closed SELECT ASTs on fixed in-memory fixtures; never contacts any database.\n"
      << "  --profile=postgres|ivory-oracle [--kind=select|procedure]\n"
      << "  --pipeline [--breadth | --null-branches | --truth-branches] [--fixture=baseline|duplicate-null|empty-buckets|empty-items]\n"
      << "  Without --profile, keep the original 18-variant SELECT suite.\n"
      << "  Procedure bodies are fragments, never installed or executed.\n"
      << "No other arguments may be used with this mode.\n";
}

} // namespace

bool offline_select::requested(int argc, char *argv[])
{
  const std::string flag("--offline-select");
  for (int i = 1; i < argc; ++i) {
    std::string option(argv[i]);
    if (option == flag || option.compare(0, flag.size() + 1, flag + "=") == 0) return true;
  }
  return false;
}

int offline_select::run(int argc, char *argv[], std::ostream &destination, std::ostream &error)
{
  bool mode = false, all = false, seeded = false, help = false;
  bool profiled = false, kind_set = false, body = false, pipeline = false, fixture_selected = false;
  select_suite suite = select_suite::standard;
  fixture_kind chosen_fixture = fixture_kind::baseline;
  dialect profile = dialect::postgres;
  std::uint32_t seed = 0;
  for (int i = 1; i < argc; ++i) {
    const std::string arg(argv[i]);
    if (arg == "--offline-select" && !mode) mode = true;
    else if (arg == "--all" && !all) all = true;
    else if (arg == "--help" && !help) help = true;
    else if (arg == "--pipeline" && !pipeline) pipeline = true;
    else if (arg == "--null-branches" && suite == select_suite::standard) suite = select_suite::null_branches;
    else if (arg == "--truth-branches" && suite == select_suite::standard) suite = select_suite::truth_branches;
    else if (arg == "--breadth" && suite == select_suite::standard) suite = select_suite::breadth;
    else if (arg.compare(0, 10, "--fixture=") == 0 && !fixture_selected) {
      for (auto f : fixture_kinds) {
        if (arg.substr(10) != fixture_name(f)) continue;
        chosen_fixture = f;
        fixture_selected = true;
        break;
      }
      if (!fixture_selected) { usage(error); return 2; }
    } else if (!profiled && (arg == "--profile=postgres" || arg == "--profile=ivory-oracle")) {
      profiled = true;
      if (arg == "--profile=ivory-oracle") profile = dialect::ivory_oracle;
    } else if (!kind_set && (arg == "--kind=select" || arg == "--kind=procedure")) {
      kind_set = true;
      body = arg == "--kind=procedure";
    } else if (arg.compare(0, 7, "--seed=") == 0 && !seeded && parse_seed(arg.substr(7), seed)) seeded = true;
    else {
      error << "Invalid option for --offline-select. No database connection was opened.\n";
      usage(error);
      return 2;
    }
  }
  if (mode && help && argc == 3) { usage(destination); return 0; }
  if (!mode || help || all == seeded || ((kind_set || pipeline) && !profiled) ||
      (suite != select_suite::standard && !pipeline) ||
      (body && (suite == select_suite::null_branches || suite == select_suite::truth_branches)) ||
      (fixture_selected && (!pipeline || body))) { usage(error); return 2; }
  if (pipeline) return report_pipeline(destination, profile, body, all, seed, fixture_selected, chosen_fixture, suite);
  if (profiled) {
    try { return report_expanded(destination, profile, body, all, seed); }
    catch (const binding_error &e) {
      error << "Offline binding failed: " << e.what() << '\n';
      return 1;
    }
  }

  std::vector<chosen> match;
  if (all) {
    for (auto f : families) {
      if (has_threshold(f)) for (int v : thresholds) match.push_back({f, v});
      else match.push_back({f, -1});
    }
  } else {
    std::uint64_t state = seed;
    auto f = families[next_sample(state) % families.size()];
    int v = has_threshold(f) ? thresholds[next_sample(state) % thresholds.size()] : -1;
    match.push_back({f, v});
  }

  // A binding failure must not leak a partial JSON report (or unbound SQL).
  std::ostringstream output;
  try {
    sample_catalog catalog;
    ::scope root;
    catalog.fill_scope(root);
    const auto f = make_fixture(fixture_kind::baseline);
    output << "{\"format\":\"sqlsmith-offline-select-v1\",\"seed\":";
    if (all) output << "null"; else output << seed;
    output << ",\"pre_test\":{\"item_rows\":" << f.items.size()
           << ",\"bucket_rows\":" << f.buckets.size()
           << ",\"database_connected\":false},\"doing_test\":{\"cases\":[";
    std::set<std::string> signatures;
    std::size_t passed = 0;
    for (std::size_t n = 0; n < match.size(); ++n) {
      if (n) output << ',';
      auto c = match[n];
      const auto plan = build(c.f, c.bound);
      root.new_stmt();
      bound_select q(nullptr, root, plan);
      const auto signature = shape(plan);
      std::ostringstream rendered;
      q.out(rendered);
      rendered << ';';
      const auto result = evaluate(f, plan);
      const auto expected = golden(c.f, c.bound);
      const bool ok = result == expected;
      if (ok) { signatures.insert(signature); ++passed; }
      output << "{\"family\":"; json(output, name(c.f));
      output << ",\"threshold\":"; if (c.bound < 0) output << "null"; else output << c.bound;
      output << ",\"shape\":"; json(output, signature);
      output << ",\"sql\":"; json(output, rendered.str());
      output << ",\"model_rows\":"; json(output, result);
      output << ",\"expected_rows\":"; json(output, expected);
      output << ",\"model_match\":" << (ok ? "true" : "false") << '}';
    }
    const bool ok = passed == match.size() && (!all || signatures.size() == families.size());
    output << "]},\"post_test\":{\"variants_planned\":" << match.size()
           << ",\"variants_matched\":" << passed
           << ",\"shapes_matched\":" << signatures.size()
           << ",\"shapes_declared\":" << families.size()
           << ",\"database_executed\":false,\"syntax_production_coverage\":null,"
              "\"status\":\"" << (ok ? "PASS" : "FAIL") << "\"}}\n";
    destination << output.str();
    return ok ? 0 : 1;
  } catch (const binding_error &e) {
    error << "Offline SELECT binding failed: " << e.what() << '\n';
    return 1;
  }
}
