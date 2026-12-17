#ifndef SQLSMITH_OFFLINE_PIPELINE_HH
#define SQLSMITH_OFFLINE_PIPELINE_HH

#include <functional>
#include <string>
#include <vector>

namespace offline_pipeline {

enum class phase_status { not_run, pass, fail };

struct trial {
  std::string fixture, family, shape;
  unsigned variant;
  bool matched;
  std::string text, model_json, expected_json;
};

struct planned {
  unsigned trials, variants, families, shapes;
};

struct receipt {
  phase_status pre = phase_status::not_run;
  phase_status doing = phase_status::not_run;
  phase_status post = phase_status::not_run;
  std::vector<std::string> phase_order;
  std::vector<trial> results;
  unsigned variants = 0, families = 0, shapes = 0, passed = 0;
  std::string error_stage, error_reason;
  int exit_code = 1;
};

using add_trial = std::function<void(trial)>;
using prepare = std::function<void()>;
using generate = std::function<void(const add_trial &)>;
receipt run(planned expectation, const prepare &pre_test, const generate &doing_test);
const char *name(phase_status status);

}
#endif
