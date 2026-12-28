#include "grammar_tree.hh"

#include "random.hh"

#include <algorithm>
#include <iomanip>
#include <map>
#include <random>
#include <sstream>

namespace grammar_tree {

namespace {
std::string site_name(const char *file, int line)
{
  std::string path(file ? file : "");
  auto pos = path.find_last_of("/\\");
  if (pos != std::string::npos)
    path = path.substr(pos + 1);
  return path.empty() ? "unspecified" : path + ":" + std::to_string(line);
}

thread_local std::string family_context;
bool balance_branches = false;
std::map<std::string, std::uint64_t> accepted_branch_hits;

std::vector<std::string> ids_for(const std::string &base,
                                 const std::vector<std::string> &labels)
{
  std::vector<std::string> ids;
  for (const auto &label : labels)
    ids.push_back(base + "/" + label);
  return ids;
}

int pick_outcome(const std::vector<std::string> &ids)
{
  if (ids.empty())
    return 0;
  if (!balance_branches || probability(20))
    return random_int(0, static_cast<int>(ids.size()) - 1);
  std::vector<int> least;
  std::uint64_t best = ~std::uint64_t(0);
  for (size_t i = 0; i < ids.size(); ++i) {
    auto n = branch_hits(ids[i]);
    if (n < best) {
      best = n;
      least.clear();
    }
    if (n == best)
      least.push_back(static_cast<int>(i));
  }
  return least[random_int(0, static_cast<int>(least.size()) - 1)];
}

void note(branch_trace *trace, const std::vector<std::string> &ids, int index)
{
  if (trace && !ids.empty())
    trace->push_back({ids, ids[static_cast<size_t>(index)]});
}
} // namespace

family_scope::family_scope(const std::string &family) : previous_(family_context)
{
  family_context = family;
}

family_scope::~family_scope() { family_context = previous_; }

void configure_branch_balance(bool enabled)
{
  balance_branches = enabled;
  accepted_branch_hits.clear();
}

void commit_rendered_branches(const branch_trace &trace)
{
  for (const auto &item : trace)
    ++accepted_branch_hits[item.selected];
}

int choose_ast_branch(const std::string &site,
                      const std::vector<std::string> &labels,
                      int default_index, branch_trace &trace)
{
  if (family_context.empty() || labels.empty())
    return default_index;
  const auto ids = ids_for(family_context + "/ast/" + site, labels);
  int selected = balance_branches ? pick_outcome(ids) : default_index;
  note(&trace, ids, selected);
  return selected;
}

std::uint64_t branch_hits(const std::string &id)
{
  const auto it = accepted_branch_hits.find(id);
  return it == accepted_branch_hits.end() ? 0 : it->second;
}

node_ptr text(const std::string &value, const char *file, int line)
{
  auto n = std::make_shared<node>();
  n->site = site_name(file, line);
  n->type = kind::terminal;
  n->text = value;
  return n;
}

node_ptr seq(std::vector<node_ptr> children, const char *file, int line)
{
  auto n = std::make_shared<node>();
  n->site = site_name(file, line);
  n->type = kind::sequence;
  n->children = std::move(children);
  return n;
}

node_ptr seq(std::initializer_list<node_ptr> children, const char *file, int line)
{
  return seq(std::vector<node_ptr>(children), file, line);
}

node_ptr choice(std::vector<node_ptr> alternatives, const char *file, int line)
{
  auto n = std::make_shared<node>();
  n->site = site_name(file, line);
  n->type = kind::choice;
  n->children = std::move(alternatives);
  return n;
}

node_ptr choice(std::initializer_list<node_ptr> alternatives, const char *file, int line)
{
  return choice(std::vector<node_ptr>(alternatives), file, line);
}

node_ptr optional(node_ptr child, int percent, const char *file, int line)
{
  auto n = std::make_shared<node>();
  n->site = site_name(file, line);
  n->type = kind::optional;
  n->percent = percent;
  n->children.push_back(std::move(child));
  return n;
}

node_ptr repeat(node_ptr child, const std::string &separator,
                int min_count, int max_count, const char *file, int line)
{
  auto n = std::make_shared<node>();
  n->site = site_name(file, line);
  n->type = kind::repetition;
  n->separator = separator;
  n->min_count = min_count;
  n->max_count = max_count;
  n->children.push_back(std::move(child));
  return n;
}

namespace {

void render_into(const node_ptr &n, std::string &out, branch_trace *trace,
                 const std::string &path)
{
  if (!n)
    return;
  // IDs describe generator decisions in emitted trees, never official grammar
  // RHS alternatives. Source anchors disambiguate different trees of a family.
  const std::string base = path + "@" + n->site;
  switch (n->type) {
  case kind::terminal:
    out += n->text;
    break;
  case kind::sequence:
    for (size_t i = 0; i < n->children.size(); ++i)
      render_into(n->children[i], out, trace, path + "/s" + std::to_string(i));
    break;
  case kind::choice:
    if (!n->children.empty()) {
      int picked;
      if (trace) {
        std::vector<std::string> labels;
        std::map<std::string, int> duplicates;
        for (const auto &child : n->children) {
          std::string label = child ? child->site : "null";
          labels.push_back(label + "#" + std::to_string(duplicates[label]++));
        }
        auto ids = ids_for(base + "/choice", labels);
        picked = pick_outcome(ids);
        note(trace, ids, picked);
        // Path follows the alternative identity, not its position in a
        // dynamically filtered/shuffled vector.
        render_into(n->children[picked], out, trace, base + "/selected/" + labels[picked]);
      } else {
        picked = random_int(0, static_cast<int>(n->children.size()) - 1);
        render_into(n->children[picked], out, nullptr, path);
      }
    }
    break;
  case kind::optional:
    if (!n->children.empty()) {
      bool emit;
      if (trace) {
        std::vector<std::string> choices;
        if (n->percent < 100) choices.push_back("omitted");
        if (n->percent > 0) choices.push_back("included");
        auto ids = ids_for(base + "/optional", choices);
        int chosen;
        if (balance_branches) {
          chosen = pick_outcome(ids);
          emit = choices[chosen] == "included";
        } else {
          emit = probability(n->percent);
          chosen = emit && choices.size() == 2 ? 1 : 0;
        }
        note(trace, ids, chosen);
      } else {
        emit = probability(n->percent);
      }
      if (emit)
        render_into(n->children[0], out, trace, base + "/included");
    }
    break;
  case kind::repetition: {
    if (n->children.empty())
      break;
    int lo = std::min(n->min_count,n->max_count);
    int hi = std::max(n->min_count,n->max_count);
    int count;
    if (trace) {
      std::vector<std::string> labels = {"min=" + std::to_string(lo)};
      if (hi > lo + 1) labels.push_back("interior");
      if (hi > lo) labels.push_back("max=" + std::to_string(hi));
      auto ids = ids_for(base + "/repeat", labels);
      int chosen;
      if (balance_branches) {
        chosen = pick_outcome(ids);
        if (chosen == 0) count = lo;
        else if (static_cast<size_t>(chosen + 1) == labels.size()) count = hi;
        else count = random_int(lo + 1, hi - 1);
      } else {
        count = random_int(lo, hi);
        chosen = count == lo ? 0 : (count == hi ? static_cast<int>(labels.size()) - 1 : 1);
      }
      note(trace, ids, chosen);
    } else {
      count = random_int(lo, hi);
    }
    for (int i = 0; i < count; ++i) {
      if (i)
        out += n->separator;
      render_into(n->children[0], out, trace, base + "/item");
    }
    break;
  }
  }
}

} // namespace

std::string render(const node_ptr &root)
{
  std::string out;
  render_into(root, out, nullptr, "");
  return out;
}

std::string render_traced(const node_ptr &root, branch_trace &trace)
{
  trace.clear();
  // Outside native generation (e.g. standalone built-in sweep), do not
  // invent a family association. Render exactly as before.
  if (family_context.empty())
    return render(root);
  std::string out;
  render_into(root, out, &trace, family_context + "/root");
  return out;
}

int random_int(int low, int high)
{
  if (high < low)
    std::swap(low, high);
  std::uniform_int_distribution<int> dist(low, high);
  return dist(smith::rng);
}

bool probability(int percent)
{
  if (percent <= 0)
    return false;
  if (percent >= 100)
    return true;
  return random_int(1, 100) <= percent;
}

std::string random_suffix()
{
  std::uniform_int_distribution<unsigned long long> dist(0, 0xffffffffULL);
  std::ostringstream os;
  os << std::hex << std::setw(8) << std::setfill('0') << dist(smith::rng);
  return os.str();
}

std::string identifier(const std::string &prefix, int max_length)
{
  std::string result = prefix.empty() ? "g" : prefix;
  const std::string suffix = "_" + random_suffix();
  if ((int)(result.size() + suffix.size()) > max_length)
    result.resize(std::max(1, max_length - (int)suffix.size()));
  result += suffix;
  return result;
}

std::string quoted_text(int min_length, int max_length, bool allow_empty)
{
  static const char alphabet[] =
    "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 _-.@";
  if (max_length < min_length)
    max_length = min_length;
  int length = allow_empty && random_int(1, 4) == 1
    ? 0 : random_int(min_length, max_length);
  std::string value;
  value.reserve((size_t)length * 2);
  value.push_back('\'');
  for (int i = 0; i < length; ++i) {
    char c = alphabet[random_int(0, (int)sizeof(alphabet) - 2)];
    if (c == '\'')
      value.push_back('\'');
    value.push_back(c);
  }
  value.push_back('\'');
  return value;
}

std::string int_literal(int low, int high)
{
  return std::to_string(random_int(low, high));
}

std::string bool_literal()
{
  return probability(50) ? "true" : "false";
}

} // namespace grammar_tree