/// @file
/// @brief Per-statement generation complexity budget.
///
/// The fuzzer supports recursive SQL/PLSQL grammars; without a bounded budget
/// a single random statement can expand into an unbounded join/subquery tree
/// or a huge SQL string and then monopolise the whole run on a timeout.  This
/// module keeps the limits small, central and deterministic while leaving the
/// grammar itself fully random inside the budget.

#ifndef QUERY_BUDGET_HH
#define QUERY_BUDGET_HH

#include <cstddef>
#include <cstdint>
#include <string>

namespace query_budget {

struct config {
  bool enabled = true;
  int max_sql_bytes = 32768;
  int max_relations = 8;
  int max_from_items = 4;
  int max_select_items = 8;
  int max_srf_rows = 200;
};

void set_config(const config &cfg);
const config &get_config();

/// Reset per-statement counters before constructing a top-level production.
void begin_statement();
/// Reset run-wide counters (call once after parsing options).
void reset_run_stats();

bool enabled();
int max_relations();
int max_from_items();
int max_select_items();
int max_srf_rows();
int max_sql_bytes();

int relations_used();
int from_items_used();
bool can_add_relation(int reserve = 0);
void note_relation();
bool consume_from_item();
bool consume_select_item();

/// Record the rendered size of an accepted statement and whether any
/// candidate had to be rejected because it exceeded max_sql_bytes.
void note_accepted_size(std::size_t bytes);
void note_over_limit();
void note_retry();

std::uint64_t accepted_statements();
std::uint64_t over_limit_rejections();
std::uint64_t budget_retries();
std::uint64_t max_observed_bytes();
double average_bytes();

/// Parse positive bounded integer CLI options such as --max-sql-bytes.
bool parse_limit(const std::string &text, int minimum, int maximum,
                 int &out, std::string &error);

/// Compact JSON fragment for the run report (no enclosing braces).
std::string stats_json();

} // namespace query_budget

#endif