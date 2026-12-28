/// CPU-only producer for testing the actual report/CI evidence format.
#include "run_report.hh"

#include <iostream>
#include <stdexcept>

int main(int argc, char **argv) try {
  if (argc != 3)
    return 2;
  run_report::reporter rep;
  run_report::run_config config;
  config.version = "unit-fixture";
  config.dialect = "postgres";
  config.evidence_root = argv[1];
  rep.begin(config);
  run_report::query_record record;
  record.index = 1;
  record.family = "fixture";
  record.sql = "select 'quoted'\n";
  record.status = "ok";
  rep.query(record);
  const std::string variant = argv[2];
  if (variant == "unique_counts") {
    record.index = 2; // same text, later skipped
    record.status = "skipped";
    record.executed = false;
    rep.query(record);
    record.index = 3;
    record.sql = "select 7";
    rep.query(record);
    record.index = 4;
    record.sql.clear(); // failed constructor, no SQL text
    rep.note_generation_failure();
    rep.query(record);
    record.index = 5;
    record.sql = "select 7";
    record.executed = true;
    record.status = "ok";
    rep.query(record);
    record.index = 6;
    record.sql = "select 8";
    record.executed = false;
    record.status = "parser_ok";
    rep.query(record);
  } else if (variant == "outcomes") {
    // Exercise the actual producer with synthetic, non-network results.
    record.index = 2;
    record.status = "result_mismatch";
    record.result_checked = true;
    rep.query(record);
    record.index = 3;
    record.status = "timeout";
    record.result_checked = false;
    rep.query(record);
    record.index = 4;
    record.status = "parser_error";
    record.executed = false;
    rep.query(record);
    record.index = 5;
    record.status = "parser_ok";
    rep.query(record);
    rep.verify_case("unit case", true, "synthetic evidence only");
  } else if (variant != "clean") {
    record.index = 2;
    record.status = "expected_error";
    record.sqlstate = "22000";
    record.message = "mock error alpha";
    rep.query(record);
    record.index = 3;
    if (variant == "expected")
      record.message = "mock expected beta";
    else {
      record.status = "unexpected_error";
      record.message = variant == "regression" ? "mock error omega" : "mock error alpha";
    }
    rep.query(record);
  }
  rep.finish();
  std::cout << rep.run_dir() << "/summary.json\n";
  return 0;
} catch (const std::exception &e) {
  std::cerr << e.what() << '\n';
  return 1;
}
