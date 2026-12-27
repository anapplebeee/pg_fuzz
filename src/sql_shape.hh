/// @file
/// @brief SQL shape normalization and per-family shape frequency limiting.
///
/// Random fuzzers still converge on a small number of templates (for example
/// an unchanging `checkpoint` statement or repeated `do $$ ... $$` blocks).
/// The normalizer masks literals, object identifiers and comments while
/// retaining SQL keywords, operators and function/member names so the shape
/// remains meaningful for frequency limiting.

#ifndef SQL_SHAPE_HH
#define SQL_SHAPE_HH

#include <cstdint>
#include <map>
#include <string>
#include <unordered_map>

namespace sql_shape {

std::string normalize(const std::string &sql);
std::uint64_t hash_sql(const std::string &sql);

class shape_limiter {
public:
  void configure(int max_per_family_shape);
  int max_per_family_shape() const { return max_per_family_shape_; }
  bool enabled() const { return max_per_family_shape_ > 0; }
  void reset();

  /// Return true when this shape is still below the per-family limit.  Every
  /// accepted statement is counted; rejected attempts are counted separately.
  bool try_accept(const std::string &family, const std::string &sql);

  std::uint64_t accepted() const { return accepted_; }
  std::uint64_t rejected() const { return rejected_; }
  std::size_t unique_shapes() const { return unique_shapes_; }
  std::string stats_json() const;

private:
  int max_per_family_shape_ = 8;
  std::map<std::string, std::unordered_map<std::uint64_t, int> > counts_;
  std::uint64_t accepted_ = 0;
  std::uint64_t rejected_ = 0;
  std::size_t unique_shapes_ = 0;
};

} // namespace sql_shape

#endif