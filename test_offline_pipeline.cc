#include "offline_pipeline.hh"

#include <iostream>
#include <stdexcept>

using namespace offline_pipeline;

namespace {
void require(bool ok, const char *message) {
  if (!ok) throw std::runtime_error(message);
}

trial fake(const char *fixture, bool matched = true, const char *sql = "SELECT synthetic") {
  return {fixture, "f", "tree", 0, matched, sql, "[]", matched ? "[]" : "[[1]]"};
}
const std::vector<std::string> all_phases{"pre_test","doing_test","post_test"};
const planned one{1,1,1,1};
void ready() {}
}

int main()
try {
  int step = 0;
  const auto ok = run({2,1,1,1}, [&] {
    require(++step == 1, "pre phase ran after doing");
  }, [&](const add_trial &add) {
    require(++step == 2, "doing ran before pre");
    add(fake("a")); add(fake("b"));
  });
  require(step == 2 && ok.phase_order == all_phases && ok.exit_code == 0, "wrong phase order");
  require(ok.pre == phase_status::pass && ok.doing == phase_status::pass && ok.post == phase_status::pass,
          "wrong success states");
  require(ok.results.size() == 2 && ok.variants == 1 && ok.families == 1 && ok.shapes == 1 && ok.passed == 2,
          "repeated fixture observations inflated generation coverage");

  bool called = false;
  auto not_ready = run(one, [] { throw std::runtime_error("broken fixture"); },
                       [&](const add_trial &) { called = true; });
  require(!called && not_ready.phase_order == std::vector<std::string>{"pre_test","post_test"} &&
          not_ready.pre == phase_status::fail && not_ready.doing == phase_status::not_run &&
          not_ready.post == phase_status::fail && not_ready.error_stage == "pre_test" &&
          not_ready.error_reason == "broken fixture" && not_ready.exit_code == 1 && not_ready.results.empty(),
          "pre failure ran doing_test or lost the cause");

  auto interrupted = run({2,1,1,1}, ready, [](const add_trial &add) {
    add(fake("a")); throw std::runtime_error("builder could not bind");
  });
  require(interrupted.exit_code == 1 && interrupted.phase_order == all_phases &&
          interrupted.pre == phase_status::pass && interrupted.doing == phase_status::fail &&
          interrupted.post == phase_status::fail && interrupted.results.size() == 1 && interrupted.passed == 1 &&
          interrupted.error_stage == "doing_test" && interrupted.error_reason == "builder could not bind",
          "doing throw swallowed or partial observation lost");

  auto wrong_model = run(one, ready, [](const add_trial &add) { add(fake("a", false)); });
  require(wrong_model.exit_code == 1 && wrong_model.doing == phase_status::pass &&
          wrong_model.post == phase_status::fail && wrong_model.passed == 0 &&
          wrong_model.results.size() == 1 && wrong_model.error_stage == "post_test",
          "wrong model reported pass or was dropped from denominator");

  auto empty = run(one, ready, [](const add_trial &) {});
  require(empty.exit_code == 1 && empty.variants == 0 && empty.error_stage == "post_test",
          "zero observed trials were accepted");

  auto wrong_cardinality = run({2,2,1,1}, ready, [](const add_trial &add) {
    add(fake("a")); add(fake("b"));
  });
  require(wrong_cardinality.exit_code == 1 && wrong_cardinality.passed == 2 &&
          wrong_cardinality.variants == 1 && wrong_cardinality.error_stage == "post_test",
          "100% successful trials were mistaken for reaching planned variant count");

  auto duplicate = run({2,1,1,1}, ready, [](const add_trial &add) {
    add(fake("a")); add(fake("a"));
  });
  require(duplicate.exit_code == 1 && duplicate.results.size() == 1 && duplicate.error_reason == "duplicate trial",
          "same fixture+variant counted twice");

  auto changed_query = run({2,1,1,1}, ready, [](const add_trial &add) {
    add(fake("a")); add(fake("b", true, "SELECT wrong"));
  });
  require(changed_query.exit_code == 1 && changed_query.results.size() == 1 &&
          changed_query.error_reason == "variant changed between fixtures", "different SQL counted as same variant");

  auto too_much = run(one, ready, [](const add_trial &add) {
    add(fake("a")); add(fake("b"));
  });
  require(too_much.exit_code == 1 && too_much.error_stage == "doing_test" && too_much.results.size() == 1,
          "trial bound not enforced");

  bool initialized = false;
  auto bad_plan = run({1,2,1,1}, [&] { initialized = true; }, [](const add_trial &) {});
  require(!initialized && bad_plan.exit_code == 1 && bad_plan.error_reason == "invalid planned counts",
          "invalid plan began work");

  std::cout << "PASS phase order, unique variants, partial receipt, wrong-model exit, pre skip and count bounds (10 scenarios)\n";
  return 0;
} catch (const std::exception &e) {
  std::cerr << e.what() << '\n';
  return 1;
}
