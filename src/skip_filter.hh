/// @file
/// @brief Configurable skip list for known-bad functions, packages and families.
///
/// A skip list is a plain-text file with one rule per line.  It is used to
/// exclude targets that are known to crash or destabilize the database under
/// test (for example IvorySQL's exception-stack formatting path) without
/// removing them from the built-in catalog inventory.

#ifndef SKIP_FILTER_HH
#define SKIP_FILTER_HH

#include <cstddef>
#include <iosfwd>
#include <stdexcept>
#include <string>
#include <vector>

#include "builtin_catalog.hh"

namespace skip_filter {

enum class rule_kind {
  any,                ///< no explicit category: matches callable or family name
  function,           ///< scalar function
  aggregate,
  window_function,
  set_returning,
  package_function,
  package_procedure,
  procedure,          ///< standalone procedure
  package,            ///< all members of a package
  family,             ///< statement family or feature group
  command             ///< Redis command name (used by the Redis backend)
};

struct rule {
  rule_kind kind = rule_kind::any;
  /// Normalized identifier pattern without the argument list, e.g.
  /// `sys.ora_format_error_stack`, `dbms_utility.format_error_stack`.
  std::string pattern;
  bool has_signature = false;
  std::vector<std::string> arg_types;
  /// Non-empty for canonical target-id rules such as `fn:pg_catalog.abs(int4)`.
  std::string target_id;
};

class parse_error : public std::runtime_error {
 public:
  parse_error(std::size_t line_no, const std::string &message);
  std::size_t line;
};

class list {
 public:
  void parse(std::istream &in, const std::string &source_name = "");
  void load_file(const std::string &path);

  std::size_t size() const { return rules_.size(); }
  bool empty() const { return rules_.empty(); }
  const std::vector<rule> &rules() const { return rules_; }
  const std::string &source() const { return source_; }

  bool matches_target(const builtin_catalog::target &t) const;
  bool matches_callable(builtin_catalog::kind kind,
                        const std::string &schema,
                        const std::string &package,
                        const std::string &name,
                        const std::vector<std::string> &arg_types) const;
  bool matches_family(const std::string &name) const;
  /// True when a `command <name>` rule matches a Redis command.
  bool skips_command(const std::string &name) const;

  /// Convenience helpers for hand-written Oracle package templates.
  bool skips_function(const std::string &schema,
                      const std::string &name,
                      const std::vector<std::string> &arg_types = {}) const;
  bool skips_package(const std::string &package,
                     const std::string &schema = "sys") const;
  bool skips_package_function(const std::string &package,
                              const std::string &member,
                              const std::string &schema = "sys") const;

  /// True when generated SQL contains a call to a skipped callable or a
  /// member access on a skipped package.  Used as a final guard so hard-coded
  /// statement templates cannot leak a skipped target.
  bool sql_references_skipped(const std::string &sql) const;

 private:
  std::vector<rule> rules_;
  std::string source_;
};

/// Process-wide active skip list (set by the CLI before loading the schema).
void set_active(const list *lst);
const list *active();

} // namespace skip_filter

#endif