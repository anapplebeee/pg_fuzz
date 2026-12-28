/// @file
/// @brief Base class for device under test

#ifndef DUT_HH
#define DUT_HH
#include <chrono>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

#include "prod.hh"

namespace dut {
  
struct failure : public std::exception {
  std::string errstr;
  std::string sqlstate;
  const char* what() const throw()
  {
    return errstr.c_str();
  }
  failure(const char *s, const char *sqlstate_ = "") throw()
       : errstr(), sqlstate() {
    errstr = s;
    sqlstate = sqlstate_;
  }
  failure(const std::string &s, const std::string &sqlstate_ = "")
       : errstr(s), sqlstate(sqlstate_) { }
};

struct broken : failure {
  broken(const char *s, const char *sqlstate_ = "") throw()
    : failure(s, sqlstate_) { }
  broken(const std::string &s, const std::string &sqlstate_ = "")
    : failure(s, sqlstate_) { }
};

struct timeout : failure {
  timeout(const char *s, const char *sqlstate_ = "") throw()
    : failure(s, sqlstate_) { }
  timeout(const std::string &s, const std::string &sqlstate_ = "")
    : failure(s, sqlstate_) { }
};

struct syntax : failure {
  syntax(const char *s, const char *sqlstate_ = "") throw()
    : failure(s, sqlstate_) { }
  syntax(const std::string &s, const std::string &sqlstate_ = "")
    : failure(s, sqlstate_) { }
};

}

/// Outcome of executing one generated statement.  Implementations that can
/// capture native diagnostics (libpq) override execute(); the default wraps
/// test() so SQLite/MonetDB drivers keep their existing behavior.
struct dut_result_cell {
  bool is_null = true;
  std::string value;
};

struct dut_exec_result {
  bool ok = true;
  bool broken = false;
  bool timeout = false;
  std::string sqlstate;
  std::string message;
  long rows = -1;
  double elapsed_ms = 0;
  /// Result-value capture for value verification (libpq driver).  digest is
  /// an order- and boundary-sensitive 64-bit diagnostic hash of returned
  /// cells, not a semantic equality oracle. The bounded exact row bag below
  /// is used for same-server result repeatability; incomplete capture is
  /// explicitly inconclusive.
  bool has_result_set = false;
  long columns = -1;
  bool scalar_is_null = true;
  std::string scalar_value;
  std::string first_row;
  // First two typed-null-aware cells of the first result row. Sufficient for
  // the small host-side count contracts; never infer equality from delimiters.
  std::vector<dut_result_cell> first_cells;
  bool scalar_complete = true;
  bool first_cells_complete = true;
  std::string digest;
  // A sorted vector of unambiguously encoded rows, preserving duplicates
  // and NULL versus empty text. OIDs are comparable within the same server.
  std::vector<std::uint32_t> column_type_oids;
  std::vector<std::string> exact_row_bag;
  bool exact_row_bag_complete = false;
};

struct dut_base {
  std::string version;
  virtual void test(const std::string &stmt) = 0;
  virtual dut_exec_result execute(const std::string &stmt,
                                  bool /*autocommit_hint*/ = false)
  {
    dut_exec_result r;
    auto start = std::chrono::steady_clock::now();
    try {
      test(stmt);
    } catch (const dut::failure &e) {
      r.ok = false;
      r.sqlstate = e.sqlstate;
      r.message = e.what();
      r.broken = dynamic_cast<const dut::broken *>(&e) != 0;
      r.timeout = dynamic_cast<const dut::timeout *>(&e) != 0 ||
                  r.sqlstate == "57014";
    } catch (const std::exception &e) {
      r.ok = false;
      r.message = e.what();
    }
    r.elapsed_ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - start).count();
    return r;
  }
};


#endif