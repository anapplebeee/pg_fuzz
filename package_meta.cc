/// @file
/// @brief Pure parser for IvorySQL Oracle package specification source.

#include "package_meta.hh"

#include <algorithm>
#include <cctype>
#include <regex>
#include <sstream>
#include <unordered_map>

namespace package_meta {

namespace {

std::string trim(const std::string &s)
{
  size_t first = s.find_first_not_of(" \t\r\n");
  if (first == std::string::npos)
    return "";
  size_t last = s.find_last_not_of(" \t\r\n");
  return s.substr(first, last - first + 1);
}

std::string lower_copy(std::string s)
{
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return std::tolower(c); });
  return s;
}

std::string strip_quotes(std::string s)
{
  s = trim(s);
  if (s.size() >= 2 && s.front() == '"' && s.back() == '"')
    s = s.substr(1, s.size() - 2);
  return s;
}

std::vector<std::string> split(const std::string &s, char delim)
{
  std::vector<std::string> parts;
  std::istringstream in(s);
  std::string part;
  while (std::getline(in, part, delim))
    parts.push_back(part);
  return parts;
}

bool is_direction(const std::string &tok)
{
  static const std::unordered_map<std::string, bool> dirs = {
    {"in", true}, {"out", true}, {"inout", true}, {"in out", true}
  };
  return dirs.count(lower_copy(tok)) > 0;
}

std::vector<param> parse_params(const std::string &text)
{
  std::vector<param> params;
  for (const auto &raw : split(text, ',')) {
    std::string piece = trim(raw);
    if (piece.empty())
      continue;
    std::istringstream in(piece);
    std::vector<std::string> tokens;
    std::string tok;
    while (in >> tok)
      tokens.push_back(tok);

    param p;
    if (tokens.size() == 1) {
      p.type_name = strip_quotes(tokens[0]);
    } else if (tokens.size() == 2) {
      if (is_direction(tokens[1])) {
        p.name = strip_quotes(tokens[0]);
        p.direction = lower_copy(tokens[1]);
      } else {
        p.name = strip_quotes(tokens[0]);
        p.type_name = strip_quotes(tokens[1]);
      }
    } else {
      size_t name_idx = 0;
      if (is_direction(tokens[1])) {
        p.name = strip_quotes(tokens[0]);
        p.direction = lower_copy(tokens[1]);
        name_idx = 2;
      } else {
        p.name = strip_quotes(tokens[0]);
        name_idx = 1;
      }
      std::string type_text;
      for (size_t i = name_idx; i < tokens.size(); ++i)
        type_text += tokens[i];
      p.type_name = strip_quotes(type_text);
    }
    params.push_back(p);
  }
  return params;
}

} // namespace

std::string canonical_type_name(const std::string &oracle_type)
{
  std::string v = trim(oracle_type);
  size_t dot = v.rfind('.');
  if (dot != std::string::npos)
    v = v.substr(dot + 1);
  v = strip_quotes(v);
  size_t paren = v.find('(');
  if (paren != std::string::npos)
    v = v.substr(0, paren);
  v = lower_copy(trim(v));

  static const std::unordered_map<std::string, const char *> synonyms = {
    {"smallint", "int2"},
    {"integer", "int4"},
    {"int", "int4"},
    {"int4", "int4"},
    {"bigint", "int8"},
    {"int8", "int8"},
    {"varchar2", "varchar"},
    {"nvarchar2", "varchar"},
    {"nchar", "varchar"},
    {"varchar", "varchar"},
    {"char", "varchar"},
    {"character", "varchar"},
    {"number", "numeric"},
    {"numeric", "numeric"},
    {"decimal", "numeric"},
    {"dec", "numeric"},
    {"binary_float", "float4"},
    {"float", "float4"},
    {"binary_double", "float8"},
    {"double", "float8"},
    {"clob", "text"},
    {"long", "text"},
    {"boolean", "bool"},
    {"bool", "bool"}
  };
  auto it = synonyms.find(v);
  if (it != synonyms.end())
    return it->second;
  return v;
}

package_spec parse_source(const std::string &pkgsrc,
                          const std::string &package_name,
                          const std::string &schema_name)
{
  package_spec spec;
  spec.package_name = package_name;
  spec.schema_name = schema_name;

  static const std::regex member_re(
    R"(^\s*(function|procedure)\s+("?[A-Za-z_][A-Za-z0-9_$]*"?)\s*(?:\(([^)]*)\))?\s*(?:return\s+(.+?))?\s*$)",
    std::regex::icase);

  for (const auto &raw : split(pkgsrc, ';')) {
    std::string piece = trim(raw);
    if (piece.empty())
      continue;

    size_t sep = piece.find_first_of(" \t(");
    std::string head = lower_copy(trim(piece.substr(0, sep == std::string::npos ? piece.size() : sep)));
    if (head == "end" || head == "endpackage") {
      member m;
      m.name = "end";
      m.parsed = false;
      m.diagnostic = "end clause, not a member";
      spec.members.push_back(m);
      continue;
    }

    std::smatch what;
    if (!std::regex_match(piece, what, member_re)) {
      member m;
      m.parsed = false;
      m.diagnostic = "declaration ignored: " + piece;
      spec.members.push_back(m);
      continue;
    }

    member m;
    m.is_procedure = (lower_copy(what[1].str()) == "procedure");
    m.name = strip_quotes(what[2].str());
    if (what[3].matched)
      m.params = parse_params(what[3].str());
    if (what[4].matched)
      m.restype = trim(what[4].str());
    m.parsed = true;
    if (m.is_procedure && !m.restype.empty())
      m.diagnostic = "procedure with stray return clause";
    spec.members.push_back(m);
  }

  return spec;
}

} // namespace package_meta
