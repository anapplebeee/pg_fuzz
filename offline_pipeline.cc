// Closed three-phase accounting, shared by the native CLI and mock-based tests.
#include "offline_pipeline.hh"

#include <map>
#include <set>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace offline_pipeline {

const char *name(phase_status status)
{
  switch (status) {
  case phase_status::not_run: return "NOT_RUN";
  case phase_status::pass: return "PASS";
  case phase_status::fail: return "FAIL";
  }
  throw std::logic_error("invalid phase status");
}

receipt run(planned expectation, const prepare &pre_test, const generate &doing_test)
{
  receipt r;
  auto failure = [&](const char *phase, const std::exception &e) {
    r.error_stage = phase;
    r.error_reason = e.what();
  };

  r.phase_order.push_back("pre_test");
  try {
    if (!expectation.trials || !expectation.variants || !expectation.families || !expectation.shapes ||
        expectation.trials < expectation.variants || expectation.variants < expectation.families ||
        expectation.variants < expectation.shapes)
      throw std::logic_error("invalid planned counts");
    pre_test();
    r.pre = phase_status::pass;
  } catch (const std::exception &e) {
    r.pre = phase_status::fail;
    failure("pre_test", e);
  }

  if (r.pre == phase_status::pass) {
    r.phase_order.push_back("doing_test");
    std::set<std::tuple<std::string, std::string, unsigned>> trial_keys;
    std::map<std::pair<std::string, unsigned>, std::pair<std::string, std::string>> unique_asts;
    try {
      doing_test([&](trial t) {
        if (t.fixture.empty() || t.family.empty() || t.shape.empty() || t.text.empty() ||
            t.model_json.empty() || t.expected_json.empty() || r.results.size() >= expectation.trials)
          throw std::logic_error("incomplete trial or planned bound exceeded");
        if (!trial_keys.emplace(t.fixture, t.family, t.variant).second)
          throw std::logic_error("duplicate trial");
        auto key = std::make_pair(t.family, t.variant);
        auto signature = std::make_pair(t.shape, t.text);
        auto remembered = unique_asts.emplace(key, signature);
        if (!remembered.second && remembered.first->second != signature)
          throw std::logic_error("variant changed between fixtures");
        r.results.push_back(std::move(t));
      });
      r.doing = phase_status::pass; // Generation/evaluation ran; post checks the observed outcomes.
    } catch (const std::exception &e) {
      r.doing = phase_status::fail;
      failure("doing_test", e);
    }
  }

  r.phase_order.push_back("post_test");
  std::set<std::pair<std::string, unsigned>> variants;
  std::set<std::string> families, shapes;
  for (const auto &t : r.results) {
    variants.emplace(t.family, t.variant);
    families.insert(t.family);
    shapes.insert(t.shape);
    if (t.matched) ++r.passed;
  }
  r.variants = variants.size();
  r.families = families.size();
  r.shapes = shapes.size();
  bool counts_match = r.results.size() == expectation.trials && r.variants == expectation.variants &&
                      r.families == expectation.families && r.shapes == expectation.shapes;
  bool model_match = r.results.size() == r.passed;
  bool ok = r.pre == phase_status::pass && r.doing == phase_status::pass && counts_match && model_match;
  r.post = ok ? phase_status::pass : phase_status::fail;
  r.exit_code = ok ? 0 : 1;
  if (!ok && r.error_stage.empty()) {
    r.error_stage = "post_test";
    r.error_reason = !model_match ? "model result differs from golden" : "declared scope was not generated";
  }
  return r;
}

}
