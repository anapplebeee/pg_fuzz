#include "grammar_tree.hh"

#include "random.hh"

#include <algorithm>
#include <iomanip>
#include <random>
#include <sstream>

namespace grammar_tree {

node_ptr text(const std::string &value)
{
  auto n = std::make_shared<node>();
  n->type = kind::terminal;
  n->text = value;
  return n;
}

node_ptr seq(std::vector<node_ptr> children)
{
  auto n = std::make_shared<node>();
  n->type = kind::sequence;
  n->children = std::move(children);
  return n;
}

node_ptr seq(std::initializer_list<node_ptr> children)
{
  return seq(std::vector<node_ptr>(children));
}

node_ptr choice(std::vector<node_ptr> alternatives)
{
  auto n = std::make_shared<node>();
  n->type = kind::choice;
  n->children = std::move(alternatives);
  return n;
}

node_ptr choice(std::initializer_list<node_ptr> alternatives)
{
  return choice(std::vector<node_ptr>(alternatives));
}

node_ptr optional(node_ptr child, int percent)
{
  auto n = std::make_shared<node>();
  n->type = kind::optional;
  n->percent = percent;
  n->children.push_back(std::move(child));
  return n;
}

node_ptr repeat(node_ptr child, const std::string &separator,
                int min_count, int max_count)
{
  auto n = std::make_shared<node>();
  n->type = kind::repetition;
  n->separator = separator;
  n->min_count = min_count;
  n->max_count = max_count;
  n->children.push_back(std::move(child));
  return n;
}

namespace {

void render_into(const node_ptr &n, std::string &out)
{
  if (!n)
    return;
  switch (n->type) {
  case kind::terminal:
    out += n->text;
    break;
  case kind::sequence:
    for (const auto &child : n->children)
      render_into(child, out);
    break;
  case kind::choice:
    if (!n->children.empty())
      render_into(n->children[random_int(0, (int)n->children.size() - 1)], out);
    break;
  case kind::optional:
    if (!n->children.empty() && probability(n->percent))
      render_into(n->children[0], out);
    break;
  case kind::repetition: {
    if (n->children.empty())
      break;
    int count = random_int(n->min_count, n->max_count);
    for (int i = 0; i < count; ++i) {
      if (i)
        out += n->separator;
      render_into(n->children[0], out);
    }
    break;
  }
  }
}

} // namespace

std::string render(const node_ptr &root)
{
  std::string out;
  render_into(root, out);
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