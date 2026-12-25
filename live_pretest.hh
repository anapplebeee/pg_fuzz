/// @file
/// @brief Live pre-test phase: create disposable functions/procedures/packages
/// against the target database before the main fuzzing loop starts.
///
/// The plan (object names, arities, DDL text) is generated deterministically
/// from the supplied seed using an independent std::mt19937_64 RNG, so it
/// does not consume or perturb smith::rng.  Execution failures are recorded
/// with the offending SQL and the database error; the phase does not crash the
/// harness by default.

#ifndef LIVE_PRETEST_HH
#define LIVE_PRETEST_HH

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace live_pretest {

struct created_object {
  std::string kind;     /// schema | function | procedure | package
  std::string ident;    /// qualified identifier
  std::string ddl;      /// creation statement(s)
  std::string drop_sql; /// cleanup statement
};

struct plan {
  std::string test_schema;
  bool oracle_mode = false;
  std::vector<created_object> objects;
};

struct result {
  bool active = false;
  std::uint64_t seed = 0;
  std::string test_schema;
  std::vector<created_object> created;
  std::vector<std::string> failures;  /// "DDL: <sql> :: <error>"
  bool ok() const { return failures.empty(); }
};

/// Build the deterministic pre-test plan for a seed.  When test_schema is
/// non-empty it overrides the default seed-derived schema name (used to add a
/// PID suffix for concurrent runs) and object identifiers are rebuilt with it.
plan build_plan(std::uint64_t seed, bool oracle_mode,
                const std::string &test_schema = "");

/// Cleanup statements for a plan (drop schema cascade covers every object).
std::vector<std::string> cleanup_sql(const plan &p);

/// True when argv carries a --pre-test flag.
bool requested(int argc, char *argv[]);

/// Optional value attached to --pre-test (e.g. count), empty when absent.
std::string option_value(int argc, char *argv[]);

/// Execute the plan: create the isolated schema, then each planned object.
/// `execute` runs one DDL statement and throws on failure; `refresh` reloads
/// catalog metadata for the test schema after creation (may be empty).
/// Per-statement failures are recorded and the loop continues.
result run(std::uint64_t seed, bool oracle_mode,
           const std::string &test_schema,
           const std::function<void(const std::string &stmt)> &execute,
           const std::function<void(const std::string &nsp)> &refresh);

/// Drop every object recorded in a previous run.
void cleanup(const result &r,
             const std::function<void(const std::string &stmt)> &execute);

} // namespace live_pretest

#endif
