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

#include "type_value.hh"

namespace live_pretest {

struct catalog_type {
  std::string ddl_name;     /// name observed in the catalog (diagnostic)
  std::string base;         /// canonical base type (int4, numeric, varchar...)
  type_value::spec spec;    /// value-domain metadata from pg_type/pg_enum
};

struct catalog_snapshot {
  std::vector<catalog_type> types;
};

struct created_object {
  std::string kind;     /// schema | table | view | sequence | index | fixture_dml | function | procedure | package | type | trigger ...
  std::string ident;    /// qualified identifier
  std::string ddl;      /// creation statement(s)
  std::string drop_sql; /// cleanup statement
};

struct plan {
  std::string test_schema;
  bool oracle_mode = false;
  bool open_gauss_mode = false;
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

/// Validate a run-owned schema identifier without server-side truncation.
bool valid_test_schema(const std::string &name);

/// Build the deterministic pre-test plan for a seed.  When test_schema is
/// non-empty it overrides the default seed-derived schema name (used to add a
/// PID suffix for concurrent runs) and object identifiers are rebuilt with it.
/// The optional catalog snapshot supplies catalog-discovered scalar types for
/// the generated TPC-C style and random CREATE/INSERT fixtures; without a
/// snapshot a built-in portable scalar type set is used.
plan build_plan(std::uint64_t seed, bool oracle_mode,
                const std::string &test_schema = "",
                const catalog_snapshot *catalog = nullptr,
                bool open_gauss_mode = false);

/// Cleanup statements for a plan (drop schema cascade covers every object).
std::vector<std::string> cleanup_sql(const plan &p);

/// True when argv carries a --pre-test flag.
bool requested(int argc, char *argv[]);

/// Optional value attached to --pre-test (e.g. count), empty when absent.
std::string option_value(int argc, char *argv[]);

/// Execute the plan: create the isolated schema, then each planned object.
/// `execute` runs one DDL statement and throws on failure; `refresh` reloads
/// catalog metadata for the test schema after creation (may be empty).
/// A fresh schema must be created successfully before any other statement.
/// A collision never adopts or deletes an existing schema.
result run(std::uint64_t seed, bool oracle_mode,
           const std::string &test_schema,
           const std::function<void(const std::string &stmt)> &execute,
           const std::function<void(const std::string &nsp)> &refresh,
           const catalog_snapshot *catalog = nullptr,
           bool open_gauss_mode = false);

/// Drop every object recorded in a previous run.  Errors are swallowed.
void cleanup(const result &r,
             const std::function<void(const std::string &stmt)> &execute);

/// Same cleanup, reporting whether the DROP SCHEMA statement was accepted.
/// Residual verification is intentionally left to the caller because it needs
/// a scalar query interface.
struct cleanup_report {
  bool attempted = false;
  bool drop_ok = true;
  std::string error;
};
cleanup_report cleanup_checked(
    const result &r,
    const std::function<void(const std::string &stmt)> &execute);

/// Build SQL statements that empty fixture tables (child-first) and replay
/// their original fixture_dml inserts.  Intended for --fixture-reset-every
/// experiments; callers execute each statement in autocommit mode.
std::vector<std::string> reset_fixture_sql(const result &r);

struct reset_report {
  bool attempted = false;
  bool ok = true;
  int statements = 0;
  std::string error;
};
reset_report reset_fixtures(
    const result &r,
    const std::function<void(const std::string &stmt)> &execute);

} // namespace live_pretest

#endif
