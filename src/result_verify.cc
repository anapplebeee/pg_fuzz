/// @file
/// @brief Generic result verification helpers for PG/IvorySQL random SQL.

#include "result_verify.hh"

#include <cctype>
#include <cstring>
#include <sstream>
#include <unordered_set>
#include <vector>

namespace result_verify {

namespace {

std::string lower_ascii(const std::string &text)
{
  std::string out = text;
  for (char &c : out)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

struct token {
  std::string text; // lower-case for words, exact for punctuation
  bool word = false;
};

/// Lex enough SQL to identify leading keywords, statement separators and
/// volatile constructs; string/comment/dollar-quoted bodies are skipped.
std::vector<token> lex_sql(const std::string &sql)
{
  std::vector<token> tokens;
  std::size_t i = 0;
  while (i < sql.size()) {
    unsigned char c = static_cast<unsigned char>(sql[i]);
    if (std::isspace(c)) {
      ++i;
      continue;
    }
    if (c == '-' && i + 1 < sql.size() && sql[i + 1] == '-') {
      i += 2;
      while (i < sql.size() && sql[i] != '\n')
        ++i;
      continue;
    }
    if (c == '/' && i + 1 < sql.size() && sql[i + 1] == '*') {
      int depth = 1;
      i += 2;
      while (i < sql.size() && depth > 0) {
        if (sql[i] == '/' && i + 1 < sql.size() && sql[i + 1] == '*') {
          ++depth;
          i += 2;
        } else if (sql[i] == '*' && i + 1 < sql.size() &&
                   sql[i + 1] == '/') {
          --depth;
          i += 2;
        } else {
          ++i;
        }
      }
      continue;
    }
    if (c == '\'') {
      ++i;
      while (i < sql.size()) {
        if (sql[i] == '\'') {
          if (i + 1 < sql.size() && sql[i + 1] == '\'') {
            i += 2;
            continue;
          }
          ++i;
          break;
        }
        if (sql[i] == '\\' && i + 1 < sql.size())
          i += 2;
        else
          ++i;
      }
      tokens.push_back({"<string>", false});
      continue;
    }
    if (c == '"') {
      ++i;
      while (i < sql.size()) {
        if (sql[i] == '"') {
          if (i + 1 < sql.size() && sql[i + 1] == '"') {
            i += 2;
            continue;
          }
          ++i;
          break;
        }
        ++i;
      }
      tokens.push_back({"<ident>", false});
      continue;
    }
    if (c == '$') {
      // Dollar-quoted string ($$...$$ or $tag$...$tag$).
      std::size_t j = i + 1;
      while (j < sql.size() &&
             (std::isalnum(static_cast<unsigned char>(sql[j])) ||
              sql[j] == '_'))
        ++j;
      if (j < sql.size() && sql[j] == '$') {
        std::string tag = sql.substr(i, j - i + 1);
        std::size_t close = sql.find(tag, j + 1);
        if (close != std::string::npos) {
          tokens.push_back({"<dollar>", false});
          i = close + tag.size();
          continue;
        }
      }
      tokens.push_back({std::string(1, static_cast<char>(c)), false});
      ++i;
      continue;
    }
    if (std::isalpha(c) || c == '_') {
      std::size_t start = i++;
      while (i < sql.size() &&
             (std::isalnum(static_cast<unsigned char>(sql[i])) ||
              sql[i] == '_' || sql[i] == '$'))
        ++i;
      tokens.push_back(
          {lower_ascii(sql.substr(start, i - start)), true});
      continue;
    }
    if (std::isdigit(c)) {
      ++i;
      while (i < sql.size() &&
             (std::isalnum(static_cast<unsigned char>(sql[i])) ||
              sql[i] == '.' || sql[i] == '_'))
        ++i;
      continue; // numbers are not tokens for keyword checks
    }
    tokens.push_back({std::string(1, static_cast<char>(c)), false});
    ++i;
  }
  return tokens;
}

bool token_in(const std::string &word,
              const std::unordered_set<std::string> &set)
{
  return set.count(word) != 0;
}

void add_volatile_name(std::unordered_set<std::string> &volatile_words,
                       const char *name)
{
  volatile_words.insert(name);
}

const std::unordered_set<std::string> &volatile_words()
{
  static const std::unordered_set<std::string> words = [] {
    std::unordered_set<std::string> s;
    const char *names[] = {
      // PostgreSQL volatile / state-changing builtins.
      "random", "random_normal", "rand", "setseed",
      "now", "statement_timestamp", "clock_timestamp", "timeofday",
      "transaction_timestamp", "current_timestamp", "current_date",
      "current_time", "localtime", "localtimestamp",
      "nextval", "currval", "setval", "lastval",
      "gen_random_uuid", "gen_random_bytes", "uuid_generate_v1",
      "uuid_generate_v1mc", "uuid_generate_v4", "uuidv4", "uuidv7",
      "txid_current", "txid_current_snapshot",
      "txid_current_if_assigned",
      "pg_current_xact_id", "pg_current_xact_id_if_assigned",
      "pg_current_snapshot", "pg_snapshot_xmin", "pg_snapshot_xmax",
      "pg_backend_pid", "pg_postmaster_start_time", "pg_conf_load_time",
      "pg_my_temp_schema", "pg_is_other_temp_schema",
      "set_config", "current_setting", "pg_notify",
      "pg_sleep", "pg_sleep_for", "pg_sleep_until",
      "pg_export_snapshot", "gs_password_deadline",
      "pg_terminate_backend", "pg_cancel_backend", "pg_reload_conf",
      "pg_rotate_logfile", "pg_switch_wal", "pg_create_restore_point",
      "pg_stat_reset", "pg_stat_reset_shared", "pg_stat_reset_single_table_counters",
      "pg_advisory_lock", "pg_advisory_unlock", "pg_try_advisory_lock",
      "pg_advisory_xact_lock", "pg_try_advisory_xact_lock",
      "pg_advisory_unlock_all", "pg_advisory_unlock_shared",
      "lo_import", "lo_export", "lo_create", "lo_unlink", "lo_open",
      "lo_write", "lo_read", "lo_close", "lo_lseek", "lo_tell", "lo_truncate",
      // Oracle / IvorySQL Oracle volatile or session-mutating builtins.
      "sysdate", "systimestamp", "systime", "dbtimezone", "sessiontimezone",
      "userenv", "sys_context", "sys_guid", "uid",
      "dbms_random", "dbms_lock", "dbms_session", "dbms_application_info",
      "dbms_output", "dbms_pipe", "dbms_alert", "dbms_aq",
      "dbms_scheduler", "dbms_job", "dbms_stats",
      "utl_http", "utl_smtp", "utl_tcp", "utl_file", "utl_inaddr",
      "dbms_lob"
    };
    for (const char *name : names)
      add_volatile_name(s, name);
    return s;
  }();
  return words;
}

bool volatile_token_prefix(const std::string &word)
{
  static const char *prefixes[] = {
    "pg_stat_", "pg_ls_", "pg_read_", "pg_current_", "pg_advisory",
    "pg_try_advisory", "pg_relation_size", "pg_table_size",
    "pg_total_relation_size", "pg_database_size", "pg_indexes_size",
    "pg_signal_", "pg_promote", "pg_log_",
    "ora_dbms_random_", "ora_dbms_output_", "ora_dbms_scheduler_",
    "ora_dbms_lock_", "ora_dbms_transaction_", "ora_dbms_session_",
    "ora_dbms_application_info_", "ora_dbms_pipe_", "ora_dbms_alert",
    "ora_dbms_aq", "ora_dbms_job", "ora_dbms_stats",
  };
  for (const char *prefix : prefixes) {
    if (word.rfind(prefix, 0) == 0)
      return true;
  }
  return false;
}

bool is_explain_without_runtime_counters(const std::vector<token> &tokens)
{
  if (tokens.empty() || tokens[0].text != "explain")
    return false;
  for (const auto &t : tokens) {
    if (!t.word)
      continue;
    if (t.text == "analyze" || t.text == "buffers" || t.text == "timing")
      return false;
  }
  return true;
}

} // namespace

std::string trim(const std::string &text)
{
  std::size_t begin = 0;
  while (begin < text.size() &&
         std::isspace(static_cast<unsigned char>(text[begin])))
    ++begin;
  std::size_t end = text.size();
  while (end > begin &&
         std::isspace(static_cast<unsigned char>(text[end - 1])))
    --end;
  return text.substr(begin, end - begin);
}

bool parse_check_mode(const std::string &text, check_mode &out,
                      std::string &error)
{
  if (text == "off" || text == "none") {
    out = check_mode::off;
    return true;
  }
  if (text == "repeatability" || text == "repeat" || text == "on") {
    out = check_mode::repeatability;
    return true;
  }
  error = "expected off or repeatability, got '" + text + "'";
  return false;
}

const char *check_mode_token(check_mode mode)
{
  return mode == check_mode::repeatability ? "repeatability" : "off";
}

const char *check_kind_for(statement_kind kind)
{
  switch (kind) {
  case statement_kind::query:
    return "repeatability_query";
  case statement_kind::dml:
    return "repeatability_dml";
  default:
    return "repeatability_other";
  }
}

namespace {

statement_kind classify_tokens(const std::vector<token> &tokens)
{
  // Skip leading parenthesis-free keywords; comments/whitespace already gone.
  if (tokens.empty())
    return statement_kind::other;
  const std::string &head = tokens[0].text;
  if (head == "select" || head == "values" || head == "table")
    return statement_kind::query;
  if (head == "with") {
    // WITH can prefix SELECT, INSERT, UPDATE or DELETE.  Find the first
    // top-level SELECT/INSERT/UPDATE/DELETE token after balanced parentheses
    // is overkill; the first such keyword after the CTE list is enough for
    // our eligibility decision, and volatile checks still apply.
    int depth = 0;
    for (std::size_t i = 1; i < tokens.size(); ++i) {
      const token &t = tokens[i];
      if (!t.word) {
        if (t.text == "(")
          ++depth;
        else if (t.text == ")" && depth > 0)
          --depth;
        continue;
      }
      if (depth != 0)
        continue;
      if (t.text == "select" || t.text == "values" || t.text == "table")
        return statement_kind::query;
      if (t.text == "insert" || t.text == "update" || t.text == "delete" ||
          t.text == "merge")
        return statement_kind::dml;
    }
    // Fall back to query: WITH is usually used with SELECT and a wrong query
    // classification only affects the label, not repeatability safety.
    return statement_kind::query;
  }
  if (head == "explain")
    return statement_kind::query;
  if (head == "insert" || head == "update" || head == "delete" ||
      head == "merge")
    return statement_kind::dml;
  return statement_kind::other;
}

bool is_single_statement_tokens(const std::vector<token> &tokens)
{
  int semicolons = 0;
  for (const auto &t : tokens) {
    if (!t.word && t.text == ";")
      ++semicolons;
  }
  if (semicolons == 0)
    return true;
  // Allow one trailing semicolon only (ignoring whitespace/tokens after it).
  if (semicolons > 1)
    return false;
  std::size_t last_non_semicolon = tokens.size();
  while (last_non_semicolon > 0 &&
         tokens[last_non_semicolon - 1].text == ";")
    --last_non_semicolon;
  return last_non_semicolon + 1 == tokens.size();
}

bool contains_volatile_tokens(const std::string &sql,
                              const std::vector<token> &tokens)
{
  // Oracle dynamic performance views (V$SESSION, ...) change continuously;
  // the lexer splits V$SESSION into several tokens, so check the raw text.
  std::string lowered = lower_ascii(sql);
  if (lowered.find("v$") != std::string::npos)
    return true;
  const auto &volatile_set = volatile_words();
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    const token &t = tokens[i];
    if (!t.word)
      continue;
    // TABLESAMPLE rows depend on the query's random seed; even though the
    // literal percentage is fixed, row sets change between executions.
    if (t.text == "tablesample" || t.text == "repeatable")
      return true;
    // Stateful catalog views and Oracle package prefixes are excluded even
    // when used without parentheses (e.g. FROM pg_stat_wal).
    if (volatile_token_prefix(t.text))
      return true;
    bool call = false;
    std::size_t j = i + 1;
    while (j < tokens.size() && !tokens[j].word && tokens[j].text == ".")
      ++j;
    if (j < tokens.size() && !tokens[j].word && tokens[j].text == "(")
      call = true;
    if (!token_in(t.text, volatile_set))
      continue;
    // A bare column/identifier with the same name is only volatile when it is
    // a function call; however package prefixes such as dbms_random.value are
    // often followed by '.', and names like sysdate appear without parens.
    // Keywords/functions that are volatile even without parentheses.
    bool bare_volatile =
        t.text == "sysdate" || t.text == "systimestamp" ||
        t.text == "current_timestamp" || t.text == "current_date" ||
        t.text == "current_time" || t.text == "localtime" ||
        t.text == "localtimestamp" || t.text == "now" ||
        t.text == "statement_timestamp" || t.text == "clock_timestamp" ||
        t.text == "timeofday" || t.text == "transaction_timestamp" ||
        t.text == "dbms_random" || t.text == "utl_http" ||
        t.text == "utl_smtp" || t.text == "utl_tcp" ||
        t.text == "utl_file" || t.text == "utl_inaddr" ||
        t.text == "dbms_output" || t.text == "dbms_lock" ||
        t.text == "dbms_session" || t.text == "dbms_pipe" ||
        t.text == "dbms_alert" || t.text == "dbms_aq" ||
        t.text == "dbms_job" || t.text == "dbms_stats" ||
        t.text == "dbms_lob";
    if (call || bare_volatile)
      return true;
  }
  return false;
}

} // namespace

statement_kind classify_statement(const std::string &sql)
{
  return classify_tokens(lex_sql(sql));
}

bool is_single_statement(const std::string &sql)
{
  return is_single_statement_tokens(lex_sql(sql));
}

bool contains_volatile_construct(const std::string &sql)
{
  return contains_volatile_tokens(sql, lex_sql(sql));
}

bool repeatability_eligible(const std::string &family, const std::string &sql,
                            bool autocommit, bool already_result_checked,
                            check_mode mode, statement_kind *kind_out)
{
  if (kind_out)
    *kind_out = statement_kind::other;
  if (mode != check_mode::repeatability)
    return false;
  if (autocommit || already_result_checked)
    return false;
  if (family == "transaction_dml_lifecycle")
    return false;
  std::string trimmed = trim(sql);
  if (trimmed.empty())
    return false;
  std::vector<token> tokens = lex_sql(trimmed);
  if (tokens.empty())
    return false;
  if (!is_single_statement_tokens(tokens))
    return false;
  if (tokens[0].text == "explain" &&
      !is_explain_without_runtime_counters(tokens))
    return false;
  statement_kind kind = classify_tokens(tokens);
  if (kind != statement_kind::query && kind != statement_kind::dml)
    return false;
  // DDL can hide in writable CTEs; classification already rejects non-DML
  // heads, and any top-level statement with multiple statements was rejected.
  if (contains_volatile_tokens(trimmed, tokens))
    return false;
  if (kind_out)
    *kind_out = kind;
  return true;
}

std::string count_oracle_sql(const std::string &relation,
                             const std::string &predicate, bool oracle_mode,
                             count_oracle kind)
{
  const std::string p = "(" + predicate + ")";
  const std::string all = "(select count(*) from " + relation + ")";
  const std::string yes = "(select count(*) from " + relation + " where " + p + ")";
  std::string a, b;
  if (kind == count_oracle::norec) {
    a = yes;
    b = "(select coalesce(sum(case when " + p +
        " then 1 else 0 end),0) from " + relation + ")";
  } else {
    // Three-valued partition: true, false, unknown. The CASE spelling avoids
    // dialect-specific SQL boolean IS UNKNOWN syntax. This checks cardinality,
    // not full TLP row multiset equality.
    a = all;
    const std::string no = "(select count(*) from " + relation +
                           " where not " + p + ")";
    const std::string unknown = "(select count(*) from " + relation +
        " where case when " + p + " then 0 when not " + p +
        " then 0 else 1 end = 1)";
    b = "(" + yes + " + " + no + " + " + unknown + ")";
  }
  return "select " + a + " as count_a, " + b + " as count_b" +
         (oracle_mode ? " from dual" : "");
}

namespace {
// Count/SUM may return different integral SQL types, or a decimal typmod
// whose text ends in .0. Do not round, parse floating point, or coerce NULL.
bool canonical_count(const dut_result_cell &cell, std::string &out)
{
  if (cell.is_null || cell.value.empty())
    return false;
  const auto &v = cell.value;
  size_t dot = v.find('.');
  size_t end = dot == std::string::npos ? v.size() : dot;
  if (end == 0)
    return false;
  for (size_t i = 0; i < end; ++i)
    if (v[i] < '0' || v[i] > '9')
      return false;
  if (dot != std::string::npos) {
    if (dot + 1 == v.size())
      return false;
    for (size_t i = dot + 1; i < v.size(); ++i)
      if (v[i] != '0')
        return false;
  }
  size_t start = 0;
  while (start + 1 < end && v[start] == '0')
    ++start;
  out = v.substr(start, end - start);
  return true;
}
}

bool check_result_contract(const dut_exec_result &result,
                           result_contract_kind contract, std::string &detail)
{
  detail.clear();
  if (!result.ok || !result.has_result_set || result.rows != 1) {
    detail = "assertion requires exactly one result row";
    return false;
  }
  if (contract == result_contract_kind::scalar_one) {
    if (result.columns == 1 && !result.scalar_is_null &&
        result.scalar_value == "1")
      return true;
    detail = "assertion requires exactly one non-null cell equal to 1";
    return false;
  }
  if (result.columns != 2 || result.first_cells.size() != 2) {
    detail = "count oracle requires exactly two cells";
    return false;
  }
  std::string left, right;
  if (!canonical_count(result.first_cells[0], left) ||
      !canonical_count(result.first_cells[1], right)) {
    detail = "count oracle returned NULL or a non-integral/negative count";
    return false;
  }
  if (left != right) {
    detail = "host count oracle mismatch: " + left + " vs " + right;
    return false;
  }
  return true;
}

bool results_match(const dut_exec_result &first,
                   const dut_exec_result &second,
                   std::string &detail)
{
  detail.clear();
  if (!second.ok) {
    std::ostringstream msg;
    msg << "repeatability re-execution failed";
    if (!second.sqlstate.empty())
      msg << " [" << second.sqlstate << "]";
    if (!second.message.empty())
      msg << ": " << second.message;
    detail = msg.str();
    return false;
  }
  if (first.rows != second.rows) {
    std::ostringstream msg;
    msg << "repeatability row count changed: first=" << first.rows
        << " second=" << second.rows;
    detail = msg.str();
    return false;
  }
  if (first.has_result_set != second.has_result_set ||
      first.columns != second.columns) {
    std::ostringstream msg;
    msg << "repeatability result shape changed: first=" << first.columns
        << " second=" << second.columns;
    detail = msg.str();
    return false;
  }
  if (first.digest != second.digest) {
    std::ostringstream msg;
    msg << "repeatability result digest changed";
    if (!first.first_row.empty() || !second.first_row.empty())
      msg << " (first row '" << first.first_row << "' vs '" << second.first_row
          << "')";
    detail = msg.str();
    return false;
  }
  return true;
}

} // namespace result_verify