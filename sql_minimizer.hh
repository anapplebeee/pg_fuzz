/// @file
/// @brief Small delta-debugging minimizer for failing generated SQL.
///
/// Minimization is intentionally independent from the database: the caller
/// supplies a predicate that re-executes a candidate and reports whether the
/// same failure signature is still present.

#ifndef SQL_MINIMIZER_HH
#define SQL_MINIMIZER_HH

#include <functional>
#include <string>
#include <vector>

namespace sql_minimizer {

/// Split SQL into lexical atoms (words, numbers, quoted literals, quoted
/// identifiers, dollar-quoted bodies, comments and operators).  Joining the
/// result with single spaces produces a syntactically equivalent statement
/// for the lexemes sqlsmith generates.
std::vector<std::string> tokenize(const std::string &sql);

std::string join(const std::vector<std::string> &tokens);

struct outcome {
  std::string sql;
  size_t original_tokens = 0;
  size_t minimized_tokens = 0;
  size_t evaluations = 0;
  bool minimized = false;  ///< true when the predicate held on the input
};

/// Delta-debugging minimization.  @p still_fails is called with candidate SQL;
/// it must return true when the candidate still triggers the target failure.
/// The input is tested first; if it does not trigger the failure, it is
/// returned unchanged with minimized == false.
outcome minimize(const std::string &sql,
                 const std::function<bool(const std::string &)> &still_fails,
                 size_t max_evaluations = 300);

} // namespace sql_minimizer

#endif