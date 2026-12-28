#include "skip_filter.hh"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>

#include "package_meta.hh"

namespace skip_filter {
namespace {

using builtin_catalog::kind;

const list *g_active = nullptr;

bool starts_with(const std::string &s, const char *prefix)
{
  size_t n = std::char_traits<char>::length(prefix);
  return s.size() >= n && s.compare(0, n, prefix) == 0;
}

std::string lower_copy(std::string s)
{
  for (char &c : s)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

std::string trim_copy(const std::string &s)
{
  size_t b = 0;
  size_t e = s.size();
  while (b < e && std::isspace(static_cast<unsigned char>(s[b])))
    ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1])))
    --e;
  return s.substr(b, e - b);
}

bool is_ident_char(char c)
{
  return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$';
}

std::string normalize_ident(const std::string &raw)
{
  std::string out;
  for (char c : raw) {
    if (c == '"' || std::isspace(static_cast<unsigned char>(c)))
      continue;
    out += static_cast<char>(
        std::tolower(static_cast<unsigned char>(c)));
  }
  return out;
}

std::string normalize_target_id(const std::string &raw)
{
  return normalize_ident(raw);
}

std::vector<std::string> split_segments(const std::string &ident)
{
  std::vector<std::string> out;
  std::string cur;
  for (char c : ident) {
    if (c == '.') {
      out.push_back(cur);
      cur.clear();
    } else {
      cur += c;
    }
  }
  out.push_back(cur);
  return out;
}

bool valid_qualified_ident(const std::string &ident,
                           std::string &reason)
{
  if (ident.empty()) {
    reason = "empty identifier";
    return false;
  }
  std::vector<std::string> segs = split_segments(ident);
  for (const auto &seg : segs) {
    if (seg.empty()) {
      reason = "empty identifier segment";
      return false;
    }
    for (char c : seg) {
      if (!is_ident_char(c)) {
        reason = "invalid character '" + std::string(1, c) +
                 "' in identifier";
        return false;
      }
    }
  }
  return true;
}

bool category_kind(const std::string &token, rule_kind &out)
{
  if (token == "function" || token == "func" || token == "fn") {
    out = rule_kind::function;
    return true;
  }
  if (token == "aggregate" || token == "agg") {
    out = rule_kind::aggregate;
    return true;
  }
  if (token == "window" || token == "window_function" ||
      token == "window-function" || token == "win") {
    out = rule_kind::window_function;
    return true;
  }
  if (token == "set" || token == "set_returning" ||
      token == "set-returning" || token == "srf") {
    out = rule_kind::set_returning;
    return true;
  }
  if (token == "package_function" || token == "package_func" ||
      token == "package-function" || token == "pkgfn" ||
      token == "pkg_func") {
    out = rule_kind::package_function;
    return true;
  }
  if (token == "package_procedure" || token == "package_proc" ||
      token == "package-procedure" || token == "pkgproc" ||
      token == "pkg_proc") {
    out = rule_kind::package_procedure;
    return true;
  }
  if (token == "procedure" || token == "proc") {
    out = rule_kind::procedure;
    return true;
  }
  if (token == "package" || token == "pkg") {
    out = rule_kind::package;
    return true;
  }
  if (token == "feature" || token == "family" ||
      token == "feature_group" || token == "statement_family") {
    out = rule_kind::family;
    return true;
  }
  if (token == "command" || token == "cmd" ||
      token == "redis_command" || token == "redis-command") {
    out = rule_kind::command;
    return true;
  }
  return false;
}

bool target_id_kind(const std::string &prefix, rule_kind &out)
{
  if (prefix == "fn") {
    out = rule_kind::function;
    return true;
  }
  if (prefix == "agg") {
    out = rule_kind::aggregate;
    return true;
  }
  if (prefix == "win") {
    out = rule_kind::window_function;
    return true;
  }
  if (prefix == "set") {
    out = rule_kind::set_returning;
    return true;
  }
  if (prefix == "pkgfn") {
    out = rule_kind::package_function;
    return true;
  }
  if (prefix == "pkgproc") {
    out = rule_kind::package_procedure;
    return true;
  }
  if (prefix == "proc") {
    out = rule_kind::procedure;
    return true;
  }
  return false;
}

std::string canonical_type(const std::string &raw)
{
  std::string t = trim_copy(raw);
  if (t.empty())
    return std::string();
  t = package_meta::canonical_type_name(t);
  return lower_copy(trim_copy(t));
}

bool args_match(const std::vector<std::string> &expected,
                const std::vector<std::string> &actual)
{
  if (expected.size() != actual.size())
    return false;
  for (size_t i = 0; i < expected.size(); ++i) {
    std::string got = canonical_type(actual[i]);
    if (got != expected[i])
      return false;
  }
  return true;
}

bool kind_compatible(rule_kind rk, kind k)
{
  switch (rk) {
  case rule_kind::function:
    return k == kind::scalar;
  case rule_kind::aggregate:
    return k == kind::aggregate;
  case rule_kind::window_function:
    return k == kind::window_function;
  case rule_kind::set_returning:
    return k == kind::set_returning;
  case rule_kind::package_function:
    return k == kind::package_function;
  case rule_kind::package_procedure:
    return k == kind::package_procedure;
  case rule_kind::procedure:
    return k == kind::standalone_procedure;
  case rule_kind::package:
  case rule_kind::any:
    return true;
  case rule_kind::family:
  case rule_kind::command:
    return false;
  }
  return false;
}

bool rule_matches_callable(const rule &r, kind k,
                           const std::string &schema,
                           const std::string &package,
                           const std::string &name,
                           const std::vector<std::string> &arg_types)
{
  if (!kind_compatible(r.kind, k))
    return false;
  const std::string ns = normalize_ident(schema);
  const std::string np = normalize_ident(package);
  const std::string nn = normalize_ident(name);
  std::vector<std::string> candidates;
  if (r.kind == rule_kind::package) {
    if (np.empty())
      return false;
    candidates.push_back(np);
    if (!ns.empty())
      candidates.push_back(ns + "." + np);
  } else if (r.kind == rule_kind::package_function ||
             r.kind == rule_kind::package_procedure) {
    if (nn.empty() || np.empty())
      return false;
    candidates.push_back(nn);
    candidates.push_back(np + "." + nn);
    if (!ns.empty())
      candidates.push_back(ns + "." + np + "." + nn);
  } else if (r.kind == rule_kind::any) {
    if (!nn.empty()) {
      candidates.push_back(nn);
      if (!ns.empty())
        candidates.push_back(ns + "." + nn);
      if (!np.empty()) {
        candidates.push_back(np + "." + nn);
        if (!ns.empty())
          candidates.push_back(ns + "." + np + "." + nn);
      }
    }
    if (!np.empty()) {
      candidates.push_back(np);
      if (!ns.empty())
        candidates.push_back(ns + "." + np);
    }
    if (candidates.empty())
      return false;
  } else {
    if (nn.empty())
      return false;
    candidates.push_back(nn);
    if (!ns.empty())
      candidates.push_back(ns + "." + nn);
  }
  bool ident_match = false;
  for (const auto &candidate : candidates) {
    if (candidate == r.pattern) {
      ident_match = true;
      break;
    }
  }
  if (!ident_match)
    return false;
  if (!r.has_signature)
    return true;
  return args_match(r.arg_types, arg_types);
}

bool has_call_reference(const std::string &sql, const std::string &token)
{
  if (token.empty())
    return false;
  size_t pos = 0;
  while ((pos = sql.find(token, pos)) != std::string::npos) {
    bool left_ok = pos == 0 || !is_ident_char(sql[pos - 1]);
    size_t i = pos + token.size();
    if (left_ok) {
      while (i < sql.size() &&
             std::isspace(static_cast<unsigned char>(sql[i])))
        ++i;
      if (i < sql.size() && sql[i] == '(')
        return true;
    }
    ++pos;
  }
  return false;
}

bool has_member_reference(const std::string &sql, const std::string &token)
{
  if (token.empty())
    return false;
  size_t pos = 0;
  while ((pos = sql.find(token, pos)) != std::string::npos) {
    bool left_ok = pos == 0 || !is_ident_char(sql[pos - 1]);
    size_t i = pos + token.size();
    if (left_ok) {
      while (i < sql.size() &&
             std::isspace(static_cast<unsigned char>(sql[i])))
        ++i;
      if (i < sql.size() && sql[i] == '.')
        return true;
    }
    ++pos;
  }
  return false;
}

std::string join_segments(const std::vector<std::string> &segs, size_t from)
{
  std::string out;
  for (size_t i = from; i < segs.size(); ++i) {
    if (i != from)
      out += ".";
    out += segs[i];
  }
  return out;
}

} // namespace

parse_error::parse_error(std::size_t line_no, const std::string &message)
    : std::runtime_error(message), line(line_no)
{
}

void list::parse(std::istream &in, const std::string &source_name)
{
  source_ = source_name;
  std::string line;
  std::size_t line_no = 0;
  bool first_line = true;
  std::vector<rule> parsed_rules;

  auto fail = [&](std::size_t ln, const std::string &msg) {
    std::string where = source_.empty()
                            ? ("line " + std::to_string(ln))
                            : (source_ + ":" + std::to_string(ln));
    throw parse_error(ln, where + ": " + msg);
  };

  auto parse_pattern = [&](rule &r, const std::string &raw,
                           std::size_t ln) {
    std::string text = trim_copy(raw);
    if (text.empty())
      fail(ln, "missing target name");
    size_t open = text.find('(');
    std::string head;
    if (open != std::string::npos) {
      if (text.back() != ')')
        fail(ln, "unterminated signature; expected trailing ')'");
      head = trim_copy(text.substr(0, open));
      std::string args_text =
          text.substr(open + 1, text.size() - open - 2);
      r.has_signature = true;
      r.arg_types.clear();
      std::string err;
      std::vector<std::string> raw_args;
      if (!trim_copy(args_text).empty()) {
        std::string cur;
        int depth = 0;
        for (char c : args_text) {
          if (c == '(') {
            ++depth;
            cur += c;
          } else if (c == ')') {
            --depth;
            if (depth < 0) {
              err = "unbalanced ')' in signature";
              break;
            }
            cur += c;
          } else if (c == ',' && depth == 0) {
            raw_args.push_back(trim_copy(cur));
            cur.clear();
          } else {
            cur += c;
          }
        }
        if (err.empty() && depth != 0)
          err = "unbalanced '(' in signature";
        if (err.empty()) {
          raw_args.push_back(trim_copy(cur));
          for (const auto &a : raw_args)
            if (a.empty()) {
              err = "empty argument type in signature";
              break;
            }
        }
      }
      if (!err.empty())
        fail(ln, err);
      for (const auto &a : raw_args) {
        std::string ct = canonical_type(a);
        if (ct.empty())
          fail(ln, "empty argument type in signature");
        r.arg_types.push_back(ct);
      }
    } else {
      if (text.find(')') != std::string::npos)
        fail(ln, "unexpected ')' without '('");
      head = text;
      r.has_signature = false;
      r.arg_types.clear();
    }
    r.pattern = normalize_ident(head);
    std::string reason;
    if (!valid_qualified_ident(r.pattern, reason))
      fail(ln, "invalid target '" + head + "': " + reason);
  };

  while (std::getline(in, line)) {
    ++line_no;
    if (first_line) {
      first_line = false;
      if (line.size() >= 3 &&
          static_cast<unsigned char>(line[0]) == 0xEF &&
          static_cast<unsigned char>(line[1]) == 0xBB &&
          static_cast<unsigned char>(line[2]) == 0xBF)
        line.erase(0, 3);
    }
    if (!line.empty() && line.back() == '\r')
      line.pop_back();

    // Inline comments start at '#' preceded by whitespace or at column 0.
    // This keeps catalog duplicate suffixes such as "(int4)#2" intact.
    for (size_t i = 0; i < line.size(); ++i) {
      if (line[i] == '#' &&
          (i == 0 ||
           std::isspace(static_cast<unsigned char>(line[i - 1])))) {
        line.erase(i);
        break;
      }
    }
    line = trim_copy(line);
    if (line.empty())
      continue;
    if (starts_with(line, "//") || starts_with(line, "--"))
      continue;
    if (!line.empty() && line.back() == ';') {
      line.pop_back();
      line = trim_copy(line);
      if (line.empty())
        continue;
    }

    size_t colon = line.find(':');
    if (colon != std::string::npos) {
      rule_kind id_kind = rule_kind::any;
      if (target_id_kind(lower_copy(line.substr(0, colon)), id_kind)) {
        rule r;
        r.kind = id_kind;
        r.target_id = normalize_target_id(line);
        std::string body = trim_copy(line.substr(colon + 1));
        size_t open = body.find('(');
        std::string head = open == std::string::npos
                               ? body
                               : body.substr(0, open);
        if (head.find_first_of(" \t\r\n") != std::string::npos)
          fail(line_no, "unexpected whitespace in target id");
        std::string for_parse = body;
        size_t hash = body.rfind('#');
        if (hash != std::string::npos && hash + 1 < body.size()) {
          bool digits = true;
          for (size_t i = hash + 1; i < body.size(); ++i)
            if (!std::isdigit(static_cast<unsigned char>(body[i]))) {
              digits = false;
              break;
            }
          if (digits)
            for_parse = body.substr(0, hash);
        }
        parse_pattern(r, for_parse, line_no);
        parsed_rules.push_back(std::move(r));
        continue;
      }
    }

    size_t sep = 0;
    while (sep < line.size() &&
           !std::isspace(static_cast<unsigned char>(line[sep])))
      ++sep;
    std::string first = lower_copy(line.substr(0, sep));
    std::string rest = sep < line.size() ? trim_copy(line.substr(sep))
                                         : std::string();

    rule_kind ck = rule_kind::any;
    if (category_kind(first, ck)) {
      if (rest.empty())
        fail(line_no, "category '" + first + "' requires a target name");
      rule r;
      r.kind = ck;
      parse_pattern(r, rest, line_no);
      if (ck == rule_kind::family) {
        if (r.has_signature)
          fail(line_no, "feature/family rules do not take a signature");
        if (r.pattern.find('.') != std::string::npos)
          fail(line_no, "feature/family name must not be qualified");
      }
      if (ck == rule_kind::command) {
        if (r.has_signature)
          fail(line_no, "command rules do not take a signature");
        if (r.pattern.find('.') != std::string::npos ||
            split_segments(r.pattern).size() != 1)
          fail(line_no, "command rule takes a single command name");
      }
      if (ck == rule_kind::package &&
          split_segments(r.pattern).size() > 2)
        fail(line_no, "package rule accepts PACKAGE or SCHEMA.PACKAGE");
      parsed_rules.push_back(std::move(r));
      continue;
    }

    if (!rest.empty())
      fail(line_no, "unknown category '" + first + "'");

    rule r;
    r.kind = rule_kind::any;
    parse_pattern(r, line, line_no);
    parsed_rules.push_back(std::move(r));
  }
  rules_.swap(parsed_rules);
}

void list::load_file(const std::string &path)
{
  std::ifstream in(path);
  if (!in)
    throw std::runtime_error("cannot open skip file: " + path);
  parse(in, path);
}

bool list::matches_target(const builtin_catalog::target &t) const
{
  const std::string tid = normalize_target_id(t.id);
  std::vector<std::string> args;
  args.reserve(t.params.size());
  for (const auto &p : t.params)
    args.push_back(p.type_name);
  for (const auto &r : rules_) {
    if (!r.target_id.empty()) {
      if (tid == r.target_id)
        return true;
      continue;
    }
    if (rule_matches_callable(r, t.target_kind, t.schema, t.package,
                              t.name, args))
      return true;
  }
  return false;
}

bool list::matches_callable(builtin_catalog::kind kind,
                            const std::string &schema,
                            const std::string &package,
                            const std::string &name,
                            const std::vector<std::string> &arg_types) const
{
  for (const auto &r : rules_)
    if (rule_matches_callable(r, kind, schema, package, name, arg_types))
      return true;
  return false;
}

bool list::matches_family(const std::string &name) const
{
  const std::string wanted = normalize_ident(name);
  if (wanted.empty())
    return false;
  for (const auto &r : rules_) {
    if (r.kind != rule_kind::family && r.kind != rule_kind::any)
      continue;
    if (r.has_signature || !r.target_id.empty())
      continue;
    if (r.pattern == wanted)
      return true;
  }
  return false;
}

bool list::skips_command(const std::string &name) const
{
  const std::string wanted = normalize_ident(name);
  if (wanted.empty())
    return false;
  for (const auto &r : rules_) {
    if (r.kind != rule_kind::command)
      continue;
    if (r.has_signature || !r.target_id.empty())
      continue;
    if (r.pattern == wanted)
      return true;
  }
  return false;
}

bool list::skips_function(const std::string &schema,
                          const std::string &name,
                          const std::vector<std::string> &arg_types) const
{
  return matches_callable(builtin_catalog::kind::scalar, schema, "", name,
                          arg_types);
}

bool list::skips_package(const std::string &package,
                         const std::string &schema) const
{
  return matches_callable(builtin_catalog::kind::scalar, schema, package,
                          "", {});
}

bool list::skips_package_function(const std::string &package,
                                  const std::string &member,
                                  const std::string &schema) const
{
  return matches_callable(builtin_catalog::kind::package_function, schema,
                          package, member, {});
}

bool list::sql_references_skipped(const std::string &sql) const
{
  if (rules_.empty())
    return false;
  std::string lower;
  lower.reserve(sql.size());
  for (char c : sql) {
    if (c == '"')
      continue;
    lower += static_cast<char>(
        std::tolower(static_cast<unsigned char>(c)));
  }
  for (const auto &r : rules_) {
    if (r.kind == rule_kind::family || r.kind == rule_kind::command)
      continue;
    if (r.pattern.empty())
      continue;
    std::vector<std::string> segs = split_segments(r.pattern);
    if (r.kind != rule_kind::package) {
      for (size_t i = 0; i < segs.size(); ++i) {
        if (has_call_reference(lower, join_segments(segs, i)))
          return true;
      }
    }
    if (r.kind == rule_kind::package) {
      for (size_t i = 0; i < segs.size(); ++i) {
        if (has_member_reference(lower, join_segments(segs, i)))
          return true;
      }
    } else if (r.kind == rule_kind::any && !r.has_signature) {
      if (segs.size() == 1 && has_member_reference(lower, segs[0]))
        return true;
      if (segs.size() == 2 &&
          (segs[0] == "sys" || segs[0] == "pg_catalog") &&
          has_member_reference(lower, segs[1]))
        return true;
    }
  }
  return false;
}

void set_active(const list *lst)
{
  g_active = lst;
}

const list *active()
{
  return g_active;
}

} // namespace skip_filter