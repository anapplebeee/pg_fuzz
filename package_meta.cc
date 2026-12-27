/// @file
/// @brief Pure parser for IvorySQL Oracle package specification source.

#include "package_meta.hh"

#include <algorithm>
#include <cctype>
#include <map>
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

// Remove SQL comments while preserving quoted strings.  Comments can contain
// semicolons (e.g. utl_file.sql prose) and must not split declarations.
std::string strip_comments(const std::string &src)
{
  std::string out;
  out.reserve(src.size());
  bool in_single = false;
  bool in_double = false;
  for (size_t i = 0; i < src.size(); ++i) {
    char c = src[i];
    if (in_single) {
      out += c;
      if (c == '\'') {
        if (i + 1 < src.size() && src[i + 1] == '\'') {
          out += src[++i];
        } else {
          in_single = false;
        }
      }
      continue;
    }
    if (in_double) {
      out += c;
      if (c == '"') {
        if (i + 1 < src.size() && src[i + 1] == '"') {
          out += src[++i];
        } else {
          in_double = false;
        }
      }
      continue;
    }
    if (c == '\'') {
      in_single = true;
      out += c;
      continue;
    }
    if (c == '"') {
      in_double = true;
      out += c;
      continue;
    }
    if (c == '-' && i + 1 < src.size() && src[i + 1] == '-') {
      i += 2;
      while (i < src.size() && src[i] != '\n')
        ++i;
      out += '\n';
      continue;
    }
    if (c == '/' && i + 1 < src.size() && src[i + 1] == '*') {
      i += 2;
      while (i + 1 < src.size() && !(src[i] == '*' && src[i + 1] == '/'))
        ++i;
      if (i + 1 < src.size())
        ++i;
      out += ' ';
      continue;
    }
    out += c;
  }
  return out;
}

std::vector<std::string> split_top_level(const std::string &s, char delim)
{
  std::vector<std::string> parts;
  size_t start = 0;
  int paren = 0;
  int bracket = 0;
  bool in_single = false;
  bool in_double = false;
  for (size_t i = 0; i < s.size(); ++i) {
    char c = s[i];
    if (in_single) {
      if (c == '\'') {
        if (i + 1 < s.size() && s[i + 1] == '\'')
          ++i;
        else
          in_single = false;
      }
      continue;
    }
    if (in_double) {
      if (c == '"') {
        if (i + 1 < s.size() && s[i + 1] == '"')
          ++i;
        else
          in_double = false;
      }
      continue;
    }
    if (c == '\'') {
      in_single = true;
      continue;
    }
    if (c == '"') {
      in_double = true;
      continue;
    }
    if (c == '(') {
      ++paren;
      continue;
    }
    if (c == ')') {
      if (paren > 0)
        --paren;
      continue;
    }
    if (c == '[') {
      ++bracket;
      continue;
    }
    if (c == ']') {
      if (bracket > 0)
        --bracket;
      continue;
    }
    if (c == delim && paren == 0 && bracket == 0) {
      parts.push_back(s.substr(start, i - start));
      start = i + 1;
    }
  }
  if (start <= s.size())
    parts.push_back(s.substr(start));
  return parts;
}

size_t find_matching_paren(const std::string &s, size_t open)
{
  int depth = 0;
  bool in_single = false;
  bool in_double = false;
  for (size_t i = open; i < s.size(); ++i) {
    char c = s[i];
    if (in_single) {
      if (c == '\'' && !(i + 1 < s.size() && s[i + 1] == '\''))
        in_single = false;
      continue;
    }
    if (in_double) {
      if (c == '"' && !(i + 1 < s.size() && s[i + 1] == '"'))
        in_double = false;
      continue;
    }
    if (c == '\'') {
      in_single = true;
      continue;
    }
    if (c == '"') {
      in_double = true;
      continue;
    }
    if (c == '(')
      ++depth;
    else if (c == ')') {
      --depth;
      if (depth == 0)
        return i;
    }
  }
  return std::string::npos;
}

bool is_direction(const std::string &tok)
{
  std::string t = lower_copy(tok);
  return t == "in" || t == "out" || t == "inout" || t == "in out";
}

std::string normalize_direction(const std::string &raw)
{
  std::string t = lower_copy(trim(raw));
  t.erase(std::remove_if(t.begin(), t.end(),
                         [](unsigned char c) {
                           return std::isspace(c) || c == '_';
                         }),
          t.end());
  if (t == "out")
    return "out";
  if (t == "inout" || t == "in/out")
    return "inout";
  return "in";
}

// Split optional default expression (":= expr" or "DEFAULT expr") at top
// level.  Returns true when a default was present.
bool split_default(const std::string &piece, std::string &decl,
                   bool &has_default)
{
  has_default = false;
  int paren = 0;
  int bracket = 0;
  bool in_single = false;
  bool in_double = false;
  for (size_t i = 0; i < piece.size(); ++i) {
    char c = piece[i];
    if (in_single) {
      if (c == '\'' && !(i + 1 < piece.size() && piece[i + 1] == '\''))
        in_single = false;
      continue;
    }
    if (in_double) {
      if (c == '"' && !(i + 1 < piece.size() && piece[i + 1] == '"'))
        in_double = false;
      continue;
    }
    if (c == '\'') {
      in_single = true;
      continue;
    }
    if (c == '"') {
      in_double = true;
      continue;
    }
    if (c == '(') {
      ++paren;
      continue;
    }
    if (c == ')') {
      if (paren > 0)
        --paren;
      continue;
    }
    if (c == '[') {
      ++bracket;
      continue;
    }
    if (c == ']') {
      if (bracket > 0)
        --bracket;
      continue;
    }
    if (paren != 0 || bracket != 0)
      continue;
    if (c == ':' && i + 1 < piece.size() && piece[i + 1] == '=') {
      decl = trim(piece.substr(0, i));
      has_default = true;
      return true;
    }
    if (i == 0 || std::isspace(static_cast<unsigned char>(piece[i - 1]))) {
      if (i + 7 <= piece.size() &&
          lower_copy(piece.substr(i, 7)) == "default") {
        decl = trim(piece.substr(0, i));
        has_default = true;
        return true;
      }
    }
  }
  decl = trim(piece);
  return false;
}

std::vector<param> parse_params(const std::string &text)
{
  std::vector<param> params;
  for (const auto &raw : split_top_level(text, ',')) {
    std::string decl;
    bool has_default = false;
    split_default(raw, decl, has_default);
    decl = trim(decl);
    if (decl.empty())
      continue;

    // Read the first token (parameter name or unnamed type).
    size_t p = 0;
    std::string first;
    if (decl[p] == '"') {
      size_t endq = decl.find('"', p + 1);
      if (endq == std::string::npos)
        endq = decl.size() - 1;
      first = decl.substr(p, endq - p + 1);
      p = endq + 1;
    } else {
      while (p < decl.size() &&
             !std::isspace(static_cast<unsigned char>(decl[p])))
        ++p;
      first = decl.substr(0, p);
    }
    std::string rest = trim(decl.substr(p));
    param par;
    par.has_default = has_default;
    if (rest.empty()) {
      // Unnamed argument: only a type is present.
      par.type_name = strip_quotes(first);
      params.push_back(par);
      continue;
    }
    par.name = strip_quotes(first);

    // Parse optional IN / OUT / IN OUT / INOUT prefix on the type.
    size_t rp = 0;
    auto read_word = [&](size_t &pos) -> std::string {
      while (pos < rest.size() &&
             std::isspace(static_cast<unsigned char>(rest[pos])))
        ++pos;
      size_t begin = pos;
      while (pos < rest.size() &&
             !std::isspace(static_cast<unsigned char>(rest[pos])))
        ++pos;
      return rest.substr(begin, pos - begin);
    };
    std::string w1 = lower_copy(read_word(rp));
    if (w1 == "in") {
      size_t save = rp;
      std::string w2 = lower_copy(read_word(rp));
      if (w2 == "out") {
        par.direction = "inout";
      } else {
        par.direction = "in";
        rp = save;
      }
      rest = trim(rest.substr(rp));
    } else if (w1 == "out") {
      par.direction = "out";
      rest = trim(rest.substr(rp));
    } else if (w1 == "inout" || w1 == "in_out") {
      par.direction = "inout";
      rest = trim(rest.substr(rp));
    } else {
      par.direction = "in";
    }
    if (par.direction == "out" || par.direction == "inout") {
      size_t np = 0;
      std::string w3 = lower_copy(read_word(np));
      if (w3 == "nocopy")
        rest = trim(rest.substr(np));
    }
    par.type_name = strip_quotes(rest);
    params.push_back(par);
  }
  return params;
}

bool parse_member_decl(const std::string &piece, member &m)
{
  std::string s = trim(piece);
  if (s.empty())
    return false;
  size_t kw_end = 0;
  while (kw_end < s.size() &&
         !std::isspace(static_cast<unsigned char>(s[kw_end])))
    ++kw_end;
  std::string kw = lower_copy(s.substr(0, kw_end));
  if (kw != "function" && kw != "procedure") {
    m.diagnostic = "declaration ignored: " + piece;
    return false;
  }
  m.is_procedure = (kw == "procedure");
  size_t p = kw_end;
  while (p < s.size() && std::isspace(static_cast<unsigned char>(s[p])))
    ++p;
  if (p >= s.size()) {
    m.diagnostic = "member name missing: " + piece;
    return false;
  }

  std::string name;
  if (s[p] == '"') {
    size_t endq = s.find('"', p + 1);
    if (endq == std::string::npos) {
      m.diagnostic = "unterminated quoted member name: " + piece;
      return false;
    }
    name = s.substr(p + 1, endq - p - 1);
    p = endq + 1;
  } else {
    size_t begin = p;
    while (p < s.size() &&
           !std::isspace(static_cast<unsigned char>(s[p])) && s[p] != '(')
      ++p;
    name = s.substr(begin, p - begin);
  }
  if (name.empty()) {
    m.diagnostic = "member name missing: " + piece;
    return false;
  }
  m.name = name;
  while (p < s.size() && std::isspace(static_cast<unsigned char>(s[p])))
    ++p;

  if (p < s.size() && s[p] == '(') {
    size_t close = find_matching_paren(s, p);
    if (close == std::string::npos) {
      m.diagnostic = "unterminated parameter list: " + piece;
      return false;
    }
    m.params = parse_params(s.substr(p + 1, close - p - 1));
    p = close + 1;
  }
  std::string rest = trim(s.substr(p));

  if (!m.is_procedure) {
    std::string lower_rest = lower_copy(rest);
    size_t pos = lower_rest.find("return");
    if (pos == std::string::npos ||
        (pos > 0 && !std::isspace(static_cast<unsigned char>(rest[pos - 1])))) {
      m.diagnostic = "function without RETURN clause: " + piece;
      return false;
    }
    size_t after = pos + 6;
    if (after < rest.size() &&
        !std::isspace(static_cast<unsigned char>(rest[after]))) {
      m.diagnostic = "malformed RETURN clause: " + piece;
      return false;
    }
    m.restype = trim(rest.substr(after));
    // Strip optional Oracle subprogram clauses that may follow RETURN type.
    // Only clauses at top level (outside parentheses/) are considered.
    {
      static const char *clauses[] = {
        "deterministic", "pipelined", "parallel_enable", "result_cache",
        "authid", "accessible", "sharing", "aggregate"
      };
      std::string lower_type = lower_copy(m.restype);
      size_t cut = std::string::npos;
      int depth = 0;
      bool in_quote = false;
      for (size_t i = 0; i < lower_type.size(); ++i) {
        char ch = lower_type[i];
        if (ch == '\'') {
          in_quote = !in_quote;
          continue;
        }
        if (in_quote)
          continue;
        if (ch == '(')
          ++depth;
        else if (ch == ')' && depth > 0)
          --depth;
        if (depth != 0)
          continue;
        if (i > 0 && !std::isspace(static_cast<unsigned char>(lower_type[i - 1])))
          continue;
        for (const char *kw : clauses) {
          size_t len = std::char_traits<char>::length(kw);
          if (lower_type.compare(i, len, kw) != 0)
            continue;
          size_t end = i + len;
          if (end < lower_type.size() &&
              !std::isspace(static_cast<unsigned char>(lower_type[end])) &&
              lower_type[end] != '(')
            continue;
          if (cut == std::string::npos || i < cut)
            cut = i;
          break;
        }
      }
      if (cut != std::string::npos)
        m.restype = trim(m.restype.substr(0, cut));
    }
    if (m.restype.empty()) {
      m.diagnostic = "function with empty RETURN type: " + piece;
      return false;
    }
  } else {
    if (!rest.empty())
      m.diagnostic = "procedure with stray trailing clause: " + piece;
  }
  return true;
}

std::string signature_type_list(const member &m)
{
  std::string out;
  for (size_t i = 0; i < m.params.size(); ++i) {
    if (i)
      out += ",";
    out += canonical_type_name(m.params[i].type_name);
  }
  return out;
}

} // namespace

std::string canonical_type_name(const std::string &oracle_type)
{
  std::string v = trim(oracle_type);
  v = lower_copy(v);
  // Preserve array suffix while normalizing the element type.
  std::string suffix;
  while (v.size() >= 2 &&
         v.compare(v.size() - 2, 2, "[]") == 0) {
    suffix += "[]";
    v = trim(v.substr(0, v.size() - 2));
  }
  // Preserve explicit utl_file record type; its qualified spelling matters
  // to the package generator.
  if (v.find("utl_file.file_type") != std::string::npos)
    return "utl_file.file_type" + suffix;

  size_t dot = v.rfind('.');
  if (dot != std::string::npos)
    v = v.substr(dot + 1);
  v = strip_quotes(v);
  v = lower_copy(trim(v));

  // Remove precision/scale/length specifiers but keep words after them
  // (e.g. timestamp(6) with time zone -> timestamp with time zone).
  std::string no_paren;
  int depth = 0;
  for (char c : v) {
    if (c == '(') {
      ++depth;
      continue;
    }
    if (c == ')') {
      if (depth > 0)
        --depth;
      continue;
    }
    if (depth == 0)
      no_paren += c;
  }
  v = no_paren;
  std::string collapsed;
  bool prev_space = false;
  for (char c : v) {
    if (std::isspace(static_cast<unsigned char>(c))) {
      if (!prev_space)
        collapsed += ' ';
      prev_space = true;
    } else {
      collapsed += c;
      prev_space = false;
    }
  }
  v = trim(collapsed);

  static const std::unordered_map<std::string, const char *> synonyms = {
    {"smallint", "int2"},
    {"integer", "int4"},
    {"int", "int4"},
    {"int4", "int4"},
    {"bigint", "int8"},
    {"int8", "int8"},
    {"real", "float4"},
    {"float", "float4"},
    {"binary_float", "float4"},
    {"double", "float8"},
    {"double precision", "float8"},
    {"binary_double", "float8"},
    {"varchar2", "varchar"},
    {"nvarchar2", "varchar"},
    {"nchar", "varchar"},
    {"varchar", "varchar"},
    {"char", "varchar"},
    {"character", "varchar"},
    {"character varying", "varchar"},
    {"char varying", "varchar"},
    {"text", "text"},
    {"clob", "text"},
    {"long", "text"},
    {"nclob", "text"},
    {"number", "numeric"},
    {"numeric", "numeric"},
    {"decimal", "numeric"},
    {"dec", "numeric"},
    {"boolean", "bool"},
    {"bool", "bool"},
    {"timestamp with time zone", "timestamptz"},
    {"timestamp with local time zone", "timestamptz"},
    {"timestamp without time zone", "timestamp"},
    {"timestamp", "timestamp"},
    {"time with time zone", "timetz"},
    {"time without time zone", "time"},
    {"time", "time"},
    {"raw", "raw"},
    {"bytea", "bytea"},
    {"blob", "blob"}
  };
  auto it = synonyms.find(v);
  if (it != synonyms.end())
    return std::string(it->second) + suffix;
  return v + suffix;
}

package_spec parse_source(const std::string &pkgsrc,
                          const std::string &package_name,
                          const std::string &schema_name)
{
  package_spec spec;
  spec.package_name = package_name;
  spec.schema_name = schema_name;

  std::string clean = strip_comments(pkgsrc);
  std::map<std::pair<std::string, bool>, int> name_counts;
  std::map<std::string, int> signature_counts;
  for (const auto &raw : split_top_level(clean, ';')) {
    std::string piece = trim(raw);
    if (piece.empty())
      continue;

    size_t sep = piece.find_first_of(" \t(");
    std::string head = lower_copy(trim(piece.substr(
        0, sep == std::string::npos ? piece.size() : sep)));
    if (head == "end" || head == "endpackage") {
      member m;
      m.name = "end";
      m.parsed = false;
      m.diagnostic = "end clause, not a member";
      spec.members.push_back(m);
      continue;
    }

    member m;
    m.parsed = parse_member_decl(piece, m);
    if (m.parsed) {
      auto key = std::make_pair(lower_copy(m.name), m.is_procedure);
      m.overload_index = ++name_counts[key];
      std::string base = m.name + "(" + signature_type_list(m) + ")";
      int dup = ++signature_counts[base];
      m.signature = dup == 1 ? base : base + "#" + std::to_string(dup);
    }
    spec.members.push_back(m);
  }
  return spec;
}

} // namespace package_meta