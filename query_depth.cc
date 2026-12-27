/// @file
/// @brief Configurable maximum nesting depth for generated subqueries/sublinks.
///
/// Storage choice: both the configured maximum and the current level are
/// plain namespace-scope globals, matching the rest of the codebase (e.g.
/// smith::rng).  Statement generation currently runs on a single thread in
/// both the CLI main loop and nested query generation; there is no worker pool
/// that could observe a partially incremented level.  If parallel statement
/// generation is introduced later, the current level (and the guard) should
/// move to thread_local so independent generation contexts keep their own
/// nesting counter; the maximum can stay a shared read-only global.

#include "query_depth.hh"

#include <cctype>

namespace query_depth {
namespace {

int max_depth = default_max;
int depth = 0;

} // namespace

bool parse_subquery_depth(const std::string &text, int &out, std::string &err)
{
  if (text.empty()) {
    err = "subquery depth option requires an integer value";
    return false;
  }
  for (char c : text) {
    if (!std::isdigit(static_cast<unsigned char>(c))) {
      err = "subquery depth is not a valid positive integer: \"" + text + "\"";
      return false;
    }
  }
  long value = 0;
  for (char c : text) {
    int digit = c - '0';
    if (value > (hard_max - digit) / 10) {
      err = "subquery depth must be <= " + std::to_string(hard_max)
            + ", got " + text;
      return false;
    }
    value = value * 10 + digit;
  }
  if (value < 1) {
    err = "subquery depth must be >= 1, got " + text;
    return false;
  }
  out = static_cast<int>(value);
  return true;
}

void set_max(int n)
{
  max_depth = n < 0 ? 0 : n;
}

int max()
{
  return max_depth;
}

int current()
{
  return depth;
}

bool can_recurse()
{
  return depth < max_depth;
}

guard::guard() : saved(depth)
{
  ++depth;
}

guard::~guard()
{
  depth = saved;
}

} // namespace query_depth
