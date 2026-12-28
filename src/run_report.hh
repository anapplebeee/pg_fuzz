/// @file
/// @brief Machine-readable live-run report, error classification and evidence.
///
/// The reporter is deliberately independent of libpq / the generator so its
/// classification, deduplication and JSON formatting can be unit tested.

#ifndef RUN_REPORT_HH
#define RUN_REPORT_HH

#include <cstdint>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace run_report {

std::string json_escape(const std::string &text);

enum class error_class {
  expected,       ///< data/constraint/resource error a random statement may hit
  timeout,        ///< statement timeout (SQLSTATE 57014)
  environmental,  ///< privilege, connection or server resource limitation
  unexpected      ///< syntax/undefined-object/unsupported construct: finding
};

const char *class_name(error_class kind);
error_class classify_error(const std::string &sqlstate,
                           const std::string &message,
                           bool strict_data_exceptions = false);

/// Stable fingerprint for deduplicating equivalent database errors.
std::string error_fingerprint(const std::string &sqlstate,
                              const std::string &message);

struct query_record {
  long index = 0;
  std::string family;
  std::string sql;
  std::string status;      ///< ok | expected_error | environmental_error |
                           ///< unexpected_error | timeout | skipped |
                           ///< parser_error (rejected locally, not executed) |
                           ///< parser_ok (parser-only mode, not executed)
  std::string sqlstate;
  std::string message;
  long rows = -1;
  double elapsed_ms = 0;
  bool executed = true;
  bool result_checked = false;
  std::string result_digest;
  std::string result_preview;
  // Generic repeatability is not an independent result oracle. Keep its
  // optional second execution and tri-state outcome separate.
  std::string repeatability_outcome = "not_checked";
  std::string repeatability_detail;
  std::string repeatability_second_digest;
  std::string repeatability_second_sqlstate;
  /// Built-in catalog target ids covered by this execution (if any).
  std::vector<std::string> target_ids;
  std::vector<std::string> syntax_selected;
  std::vector<std::string> syntax_candidates;
  // Render-proven forms, separate from general instrumented decisions.
  std::vector<std::string> native_rhs_forms;
  /// Result check category (determinism/domain/binary_exact/state/...).
  std::string check_kind;
  /// True when this query came from the target-directed built-in sweep.
  bool sweep = false;
  /// Serialized smith::rng state immediately before generating this statement.
  /// Populated only for unexpected errors/timeouts/result mismatches so
  /// queries.jsonl does not grow by an RNG dump for every successful query.
  std::string rng_state_before;
};

struct error_group {
  std::string fingerprint;
  std::string sqlstate;
  std::string normalized_message;
  std::string classification; // first occurrence (legacy field)
  std::map<std::string, long> classifications;
  long count = 0;
  std::string example_family;
  std::string example_sql;
  long example_index = 0;
  double example_elapsed_ms = 0;
  std::string example_sql_file;
  std::string example_rng_state_file;
};

struct family_count {
  long generated = 0;
  long ok = 0;
  long expected_errors = 0;
  long environmental_errors = 0;
  long unexpected_errors = 0;
  long timeouts = 0;
  long skipped = 0;
  long result_checked = 0;
  long result_mismatches = 0;
};

struct run_config {
  std::string tool = "SQLsmith";
  std::string version;
  std::string run_id;
  long seed = 0;
  std::string dialect;          ///< postgres | ivory-pg | ivory-oracle | other
  std::string target_sanitized; ///< redacted connection identifier
  std::string database_name;
  std::string server_version;
  std::string server_banner;    ///< original SELECT version() vendor identity
  std::string compatible_mode;
  std::string generator_version; ///< selected versioned generator label
  long max_queries = -1;
  long max_seconds = -1;
  int subquery_depth = 3;
  bool pre_test = false;
  bool safe_only = false;
  bool branch_balance = false;
  bool verify = false;
  bool fail_on_unexpected = false;
  std::string evidence_root;
  std::string report_path;
  /// Serialized initial smith::rng state for source-level replay.
  std::string initial_rng_state;
};

/// Omit raw connection strings from evidence, regardless of syntax.
std::string sanitize_conninfo(const std::string &conninfo);

class reporter {
public:
  reporter();
  ~reporter();

  /// Create the unique evidence run directory and start streaming records.
  void begin(const run_config &config);
  /// Record one generated statement (also records skipped/not executed ones).
  void query(const query_record &record);
  /// Record the outcome of an independent result-verification case.
  void verify_case(const std::string &name, bool passed,
                   const std::string &detail);
  /// Serialize all evidence and return the summary JSON text.
  std::string finish(const std::string &extra_members = "");

  const run_config &config() const { return cfg_; }
  const std::string &run_dir() const { return run_dir_; }
  long count(const std::string &status) const;
  long generated() const { return records_; }
  long unexpected() const { return unexpected_errors_; }
  long result_checked() const { return result_checked_; }
  long result_mismatches() const { return result_mismatches_; }
  void note_broken_connection() { ++broken_connections_; }
  void note_generation_failure() { ++generation_failures_; }
  // Historical unique_sql is the count of distinct executed strings.
  long unique_sql() const { return unique_executed_sql_; }
  long unique_generated_sql() const {
    // An empty record can describe an aborted construction, not SQL.
    return sql_seen_.size() - sql_seen_.count("");
  }
  long unique_errors() const { return errors_.size(); }
  const std::map<std::string, family_count> &families() const {
    return families_;
  }
  int exit_code() const;

private:
  void ensure_started();
  std::string summary_json(const std::string &extra_members) const;
  void write_text_file(const std::string &path, const std::string &text) const;

  run_config cfg_;
  std::string run_dir_;
  std::string started_at_;
  std::string started_iso_;
  std::string finished_at_;
  long started_ms_ = 0;
  long duration_ms_ = 0;
  bool begun_ = false;

  std::ofstream queries_out_;
  std::map<std::string, family_count> families_;
  std::map<std::string, error_group> errors_;
  std::set<std::string> syntax_candidates_;
  std::set<std::string> syntax_generated_;
  std::set<std::string> syntax_executed_;
  std::set<std::string> syntax_executed_ok_;
  std::set<std::string> syntax_checked_;
  long syntax_traced_queries_ = 0;
  std::vector<std::string> verification_lines_;
  std::vector<std::string> verification_records_;
  long verification_total_ = 0;
  long verification_passed_ = 0;

  long records_ = 0;
  long executed_ = 0;
  long ok_ = 0;
  long expected_errors_ = 0;
  long environmental_errors_ = 0;
  long unexpected_errors_ = 0;
  long timeouts_ = 0;
  long skipped_ = 0;
  long broken_connections_ = 0;
  long generation_failures_ = 0;
  long result_checked_ = 0;
  long result_mismatches_ = 0;
  long total_rows_ = 0;
  long rows_known_ = 0;
  double total_elapsed_ms_ = 0;
  std::map<std::string, long> statuses_;
  long unique_executed_sql_ = 0;
  // A single exact-text map tracks both generation and first execution.
  std::map<std::string, bool> sql_seen_;
};

} // namespace run_report

#endif