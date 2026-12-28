/// @file
/// @brief Generic result verification helpers for PG/IvorySQL random SQL.
///
/// Besides the Oracle value-oracle families, the fuzzer needs a lightweight
/// result check for ordinary random SELECT/DML statements.  We use an
/// execution-repeatability oracle: rollback-wrapped executions must produce
/// the same row count and result digest when re-executed on an unchanged
/// fixture state.  Volatile or state-changing statements are excluded.

#ifndef RESULT_VERIFY_HH
#define RESULT_VERIFY_HH

#include <string>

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
                            check_mode mode, statement_kind *kind_out = nullptr);

/// Compare two execution results.  When they differ, detail describes the
/// first difference; otherwise detail is cleared.
bool results_match(const dut_exec_result &first,
                   const dut_exec_result &second,
                   std::string &detail);

} // namespace result_verify

#endif