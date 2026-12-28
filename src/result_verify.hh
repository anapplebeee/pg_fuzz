/// @file
/// @brief Generic result verification helpers for PG/IvorySQL random SQL.
///
/// Besides the Oracle value-oracle families, the fuzzer needs a lightweight
/// result check for ordinary random SELECT/DML statements.  We use an
/// execution-repeatability check: rollback-wrapped deterministic queries
/// compare exact bounded row multisets (or known affected-row counts).
/// Unspecified ordering is not a mismatch; ordering-sensitive and volatile
/// constructs without an independent contract are excluded.

#ifndef RESULT_VERIFY_HH
#define RESULT_VERIFY_HH

#include <string>
#include <string_view>
#include <cstddef>
#include <cstdint>

#include "dut.hh"

namespace result_verify {

enum class statement_kind {
  other,
  query,
  dml
};

enum class check_mode {
  off,
  repeatability
};

bool parse_check_mode(const std::string &text, check_mode &out,
                      std::string &error);
const char *check_mode_token(check_mode mode);
const char *check_kind_for(statement_kind kind);

/// Generate a portable single-snapshot pair of count expressions. Inputs
/// must already be a qualified run-owned relation and total deterministic
/// predicate constructed by the type-aware generator.
enum class count_oracle { norec, tlp };
std::string count_oracle_sql(const std::string &relation,
                             const std::string &predicate, bool oracle_mode,
                             count_oracle kind);

/// Validate the actual result shape and scalar/count values in C++, keeping
/// distinct NULL cells and avoiding a database-side equality assertion.
bool check_result_contract(const dut_exec_result &result,
                           result_contract_kind contract, std::string &detail);

std::string trim(const std::string &text);
statement_kind classify_statement(const std::string &sql);
bool is_single_statement(const std::string &sql);
bool contains_volatile_construct(const std::string &sql);

/// Whether a successfully executed statement should be re-executed and
/// compared for result repeatability.
bool repeatability_eligible(const std::string &family, const std::string &sql,
                            bool autocommit, bool already_result_checked,
                            check_mode mode, statement_kind *kind_out = nullptr,
                            std::string *reason_out = nullptr);

/// Stream cells from the libpq result into the same boundary-sensitive
/// diagnostic hash, with a bounded exact row bag for semantic comparison.
/// This class is also directly exercised by CPU-only unit tests.
class result_set_capture {
public:
  static constexpr std::size_t default_max_rows = 10000;
  static constexpr std::size_t default_max_bytes = 8 * 1024 * 1024;
  result_set_capture(dut_exec_result &out, long rows,
                     const std::vector<std::uint32_t> &types,
                     std::size_t max_rows = default_max_rows,
                     std::size_t max_bytes = default_max_bytes);
  void cell(bool is_null, std::string_view bytes);
  void end_row();
  void finish();
private:
  dut_exec_result &out_;
  const std::size_t max_bytes_;
  long row_ = 0, col_ = 0;
  std::size_t bag_bytes_ = 0;
  std::uint64_t digest_ = 1469598103934665603ULL; // legacy digest seed
  std::string row_data_;
  bool preview_truncated_ = false;
  void hash(std::string_view bytes);
  void add_bag(std::string_view bytes);
  void disable_bag();
};

enum class comparison { matched, mismatched, inconclusive };
/// Compare exact captured rows as a multiset, preserving all row/cell
/// boundaries, types and NULLs. A missing/oversized result or a failed second
/// execution is inconclusive, never a false MATCH or a semantic mismatch.
comparison compare_repeatability(const dut_exec_result &first,
                                 const dut_exec_result &second,
                                 std::string &detail);
const char *comparison_name(comparison value);

} // namespace result_verify

#endif