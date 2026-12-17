// Procedure body fragments only: no wrapper, CREATE, EXECUTE, SQL, or calls.
#include "offline_select_model.hh"
#include "offline_body.hh"

#include <sstream>
#include <utility>

namespace offline_body {
namespace {
using offline_select_model::binding_error;

enum class statement { increment, when_if, searched_case, block, noop, leave,
                       for_int, while_int, skip_second, stop_second };
enum class family { assignment, binary_if, three_way_if, case_when, nested_block, early_return,
                    for_range, while_bound, for_continue, for_exit };
struct command;
using commands = std::vector<command>;
struct command {
  statement kind;
  int amount; // Increment or branch threshold; otherwise 0.
  commands head, tail; // Two branch arms, or a single nested body.
  command(statement s, int n = 0, commands h = {}, commands t = {})
    : kind(s), amount(n), head(std::move(h)), tail(std::move(t)) {}
};

struct family_entry {
  family id;
  const char *name;
  std::array<int, 4> gold;
};
const std::array<family_entry, 6> families{{
  {family::assignment, "assign_return", {{3,4,5,6}}},
  {family::binary_if, "if_else", {{2,3,7,8}}},
  {family::three_way_if, "if_elsif_else", {{1,4,5,8}}},
  {family::case_when, "searched_case", {{2,3,4,7}}},
  {family::nested_block, "nested_block", {{3,4,5,6}}},
  {family::early_return, "early_return", {{5,6,3,4}}}
}};

const std::array<family_entry, 4> breadth_families{{
  {family::for_range, "for_range", {{6,7,8,9}}},
  {family::while_bound, "bounded_while", {{4,4,4,4}}},
  {family::for_continue, "for_continue_when", {{4,5,6,7}}},
  {family::for_exit, "for_exit_when", {{2,3,4,5}}}
}};

using s = statement;
commands plan(family f)
{
  switch (f) {
  case family::assignment: return {{s::increment, 1}, {s::increment, 2}, {s::leave}};
  case family::binary_if: return {{s::when_if, 2, {{s::increment, 5}}, {{s::increment, 2}}},
                                  {s::leave}};
  case family::three_way_if:
    return {{s::when_if, 3, {{s::increment, 5}}, {{s::when_if, 1, {{s::increment, 3}},
                                                 {{s::increment, 1}}}}},
            {s::leave}};
  case family::case_when: return {{s::searched_case, 3, {{s::increment, 4}}, {{s::increment, 2}}},
                                  {s::leave}};
  case family::nested_block: return {{s::block, 0, {{s::noop}, {s::increment, 2}}},
                                     {s::increment, 1}, {s::leave}};
  case family::early_return: return {{s::when_if, 2, {{s::increment, 1}, {s::leave}}, {{s::noop}}},
                                     {s::increment, 5}, {s::leave}};
  case family::for_range: return {{s::for_int, 3, {{s::increment, 2}}}, {s::leave}};
  case family::while_bound: return {{s::while_int, 4, {{s::increment, 1}}}, {s::leave}};
  case family::for_continue:
    return {{s::for_int, 3, {{s::skip_second}, {s::increment, 2}}}, {s::leave}};
  case family::for_exit:
    return {{s::for_int, 3, {{s::stop_second}, {s::increment, 2}}}, {s::leave}};
  }
  throw binding_error("unknown body family");
}

void validate(const commands &body, unsigned nesting, unsigned &nodes)
{
  if (body.empty() || nesting > 2) throw binding_error("invalid body shape");
  for (const auto &c : body) {
    if (++nodes > 8) throw binding_error("too many body nodes");
    switch (c.kind) {
    case s::increment:
      if (c.amount < 1 || c.amount > 5) throw binding_error("invalid bounded increment");
      break;
    case s::when_if: case s::searched_case:
      if (c.amount < 1 || c.amount > 3) throw binding_error("invalid body threshold");
      validate(c.tail, nesting + 1, nodes);
      validate(c.head, nesting + 1, nodes);
      continue;
    case s::block:
      if (!c.tail.empty()) throw binding_error("invalid nested block");
      validate(c.head, nesting + 1, nodes);
      continue;
    case s::for_int:
      if (nesting || c.amount < 1 || c.amount > 3 || !c.tail.empty() ||
          c.head.empty() || c.head.size() > 2 || c.head.back().kind != s::increment)
        throw binding_error("invalid bounded FOR loop");
      if (c.head.size() == 2 &&
          (c.head.front().kind != s::skip_second && c.head.front().kind != s::stop_second))
        throw binding_error("invalid FOR control");
      for (const auto &step : c.head)
        if (!step.head.empty() || !step.tail.empty() ||
            (step.kind == s::increment ? step.amount != 2 : step.amount != 0))
          throw binding_error("unexpected branch inside bounded FOR");
      nodes += c.head.size();
      if (nodes > 8) throw binding_error("too many body nodes");
      continue;
    case s::while_int:
      if (nesting || c.amount < 1 || c.amount > 4 || !c.tail.empty() ||
          c.head.size() != 1 || c.head[0].kind != s::increment || c.head[0].amount != 1)
        throw binding_error("WHILE must converge in at most four steps");
      validate(c.head, nesting + 1, nodes);
      continue;
    case s::skip_second: case s::stop_second:
      throw binding_error("loop control outside verified FOR");
    case s::noop: case s::leave:
      if (c.amount) throw binding_error("invalid empty body instruction");
      break;
    }
    if (!c.head.empty() || !c.tail.empty()) throw binding_error("unexpected body child");
  }
}

void render(std::ostream &, const commands &, unsigned);
void condition(std::ostream &out, const command &c, unsigned indent, bool elsif)
{
  const std::string pad(indent, ' ');
  out << pad << (elsif ? "ELSIF " : "IF ") << "v_count >= " << c.amount << " THEN\n";
  render(out, c.head, indent + 2);
  if (c.tail.size() == 1 && c.tail.front().kind == s::when_if)
    condition(out, c.tail.front(), indent, true);
  else {
    out << pad << "ELSE\n";
    render(out, c.tail, indent + 2);
  }
  if (!elsif) out << pad << "END IF;\n";
}

void render(std::ostream &out, const commands &body, unsigned indent)
{
  const std::string pad(indent, ' ');
  for (const auto &c : body) {
    switch (c.kind) {
    case s::increment: out << pad << "v_count := v_count + " << c.amount << ";\n"; break;
    case s::for_int:
      out << pad << "FOR idx IN 1.." << c.amount << " LOOP\n";
      render(out, c.head, indent + 2);
      out << pad << "END LOOP;\n";
      break;
    case s::while_int:
      out << pad << "WHILE v_count < " << c.amount << " LOOP\n";
      render(out, c.head, indent + 2);
      out << pad << "END LOOP;\n";
      break;
    case s::skip_second: out << pad << "CONTINUE WHEN idx = 2;\n"; break;
    case s::stop_second: out << pad << "EXIT WHEN idx = 2;\n"; break;
    case s::noop: out << pad << "NULL;\n"; break;
    case s::leave: out << pad << "RETURN;\n"; break;
    case s::block:
      out << pad << "BEGIN\n";
      render(out, c.head, indent + 2);
      out << pad << "END;\n";
      break;
    case s::when_if: condition(out, c, indent, false); break;
    case s::searched_case:
      out << pad << "CASE WHEN v_count >= " << c.amount << " THEN\n";
      render(out, c.head, indent + 2);
      out << pad << "ELSE\n";
      render(out, c.tail, indent + 2);
      out << pad << "END CASE;\n";
      break;
    }
  }
}

std::string shape(const commands &body)
{
  std::string result;
  for (const auto &c : body) {
    if (!result.empty()) result += ",";
    switch (c.kind) {
    case s::increment: result += "assign(+)"; break;
    case s::for_int: result += "for_int[" + shape(c.head) + "]"; break;
    case s::while_int: result += "while_int[" + shape(c.head) + "]"; break;
    case s::skip_second: result += "continue_when"; break;
    case s::stop_second: result += "exit_when"; break;
    case s::noop: result += "null"; break;
    case s::leave: result += "return"; break;
    case s::block: result += "block[" + shape(c.head) + "]"; break;
    case s::searched_case: result += "case[" + shape(c.head) + "|" + shape(c.tail) + "]"; break;
    case s::when_if:
      result += "if[" + shape(c.head);
      if (c.tail.size() == 1 && c.tail.front().kind == s::when_if) result += ";elsif:";
      else result += "|";
      result += shape(c.tail) + "]";
      break;
    }
  }
  return result;
}

// The interpreter only knows one integer, branch and RETURN. It does not
// accept emitted text or perform database work.
bool step(const commands &body, int &local)
{
  for (const auto &c : body) {
    switch (c.kind) {
    case s::increment: local += c.amount; break;
    case s::for_int:
      for (int idx = 1; idx <= c.amount; ++idx) {
        if (idx == 2 && c.head.front().kind == s::stop_second) break;
        if (idx == 2 && c.head.front().kind == s::skip_second) continue;
        local += c.head.back().amount;
      }
      break;
    case s::while_int: {
      int remaining = 4;
      while (local < c.amount && remaining-- > 0) local += c.head[0].amount;
      if (local < c.amount) throw binding_error("WHILE fixture did not converge");
      break;
    }
    case s::skip_second: case s::stop_second: throw binding_error("unbound loop control");
    case s::noop: break;
    case s::leave: return true;
    case s::block: if (step(c.head, local)) return true; break;
    case s::when_if: case s::searched_case:
      if (step(local >= c.amount ? c.head : c.tail, local)) return true;
      break;
    }
  }
  return false;
}

struct routine_body final : prod {
  commands body;
  unsigned initial;
  routine_body(commands b, unsigned v) : prod(nullptr), body(std::move(b)), initial(v) {
    unsigned nodes = 0;
    validate(body, 0, nodes);
    if (initial > 3 || body.back().kind != s::leave)
      throw binding_error("body must end with bare RETURN");
  }
  void out(std::ostream &o) override {
    o << "DECLARE\n  v_count INTEGER := " << initial << ";\nBEGIN\n";
    render(o, body, 2);
    o << "END;";
  }
};

body_case one(const family_entry &f, unsigned variant, unsigned initial)
{
  routine_body q(plan(f.id), initial);
  std::ostringstream text;
  text << q;
  int local = static_cast<int>(initial);
  if (!step(q.body, local)) throw binding_error("body has no return");
  return {f.name, "declare:int;block[" + shape(q.body) + "]", text.str(), variant, local, f.gold.at(initial)};
}
} // namespace

unsigned family_count(bool breadth) { return families.size() + (breadth ? breadth_families.size() : 0); }
unsigned variant_count(bool breadth) {
  unsigned count = 0;
  for (const auto &f : families) count += f.gold.size();
  if (breadth) for (const auto &f : breadth_families) count += f.gold.size();
  return count;
}
local_inputs prepare_inputs() { return {{0,1,2,3}}; }

std::vector<body_case> build(bool all, std::uint32_t seed)
{
  return build(all, seed, prepare_inputs());
}

std::vector<body_case> build(bool all, std::uint32_t seed, const local_inputs &prepared, bool breadth)
{
  std::vector<const family_entry *> entries;
  for (const auto &f : families) entries.push_back(&f);
  if (breadth) for (const auto &f : breadth_families) entries.push_back(&f);
  std::vector<body_case> result;
  if (all) {
    for (const auto *f : entries)
      for (unsigned n = 0; n < f->gold.size(); ++n)
        result.push_back(one(*f, n, prepared.at(n)));
  } else {
    // Same SplitMix64 stream used by the existing SQL generator.
    auto state = static_cast<std::uint64_t>(seed);
    const auto *f = entries[offline_select_model::next_sample(state) % entries.size()];
    auto n = offline_select_model::next_sample(state) % f->gold.size();
    result.push_back(one(*f, n, prepared.at(n)));
  }
  return result;
}
} // namespace offline_body
