/// @file
/// @brief Configurable maximum nesting depth for generated subqueries/sublinks.

#ifndef QUERY_DEPTH_HH
#define QUERY_DEPTH_HH

#include <string>

namespace query_depth {

/// Default maximum nesting level when the command line does not override it.
constexpr int default_max = 3;

/// Hard upper bound accepted from the command line.  A larger value cannot be
/// reached reliably in one generated statement and would only waste the
/// retry budget while producing oversized ASTs.
constexpr int hard_max = 64;

/// Parse a --subquery-depth command line argument.
///
/// Accepted values are decimal integers in [1, hard_max]: the maximum
/// allowed nesting depth.
/// Rejected (returns false, fills @p err with a diagnostic):
///   * an empty string;
///   * zero, a negative number;
///   * any non-digit character (spaces, signs, decimal point, letters...);
///   * a value above hard_max.
bool parse_subquery_depth(const std::string &text, int &out, std::string &err);

/// Set the maximum allowed nesting depth.  Normal callers use the parser
/// above; this clamps non-negative values defensively.
void set_max(int n);

/// Maximum allowed nesting depth.
int max();

/// Current nesting depth; 0 for the top-level statement.
int current();

/// True while another nested subquery may be generated (current < max).
bool can_recurse();

/// RAII helper that enters one subquery level on construction and restores
/// the previous level on destruction.  The restore also runs when a
/// speculative construction throws and unwinds, so retries never leak a
/// level.
class guard {
public:
  guard();
  ~guard();
  guard(const guard &) = delete;
  guard &operator=(const guard &) = delete;

private:
  int saved;
};

} // namespace query_depth

#endif
