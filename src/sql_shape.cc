/// @file
/// @brief SQL shape normalization and per-family shape frequency limiting.

#include "sql_shape.hh"

#include <cctype>
#include <cstring>
#include <sstream>
#include <unordered_set>

#include "keyword_manifest.hh"

namespace sql_shape {

namespace {

bool is_ident_start(unsigned char c)
{
  return std::isalpha(c) || c == '_';
}

bool is_ident_char(unsigned char c)
{
  return std::isalnum(c) || c == '_' || c == '$';
}

const std::unordered_set<std::string> &sql_keywords()
{
  static const std::unordered_set<std::string> keywords = [] {
    std::unordered_set<std::string> set;
    for (int d = 0; d < KEYWORD_DIALECT_COUNT; ++d) {
      const keyword_dialect_manifest &manifest =
          keyword_manifest(static_cast<keyword_dialect>(d));
      for (std::size_t i = 0; i < manifest.count; ++i) {
        std::string word = manifest.entries[i].word;
        for (char &ch : word)
          ch = static_cast<char>(
              std::tolower(static_cast<unsigned char>(ch)));
        set.insert(word);
      }
    }
    return set;
  }();
  return keywords;
}

bool is_keyword(const std::string &lower_word)
{
  return sql_keywords().count(lower_word) != 0;
}

void append_token(std::string &out, const std::string &token)
{
  if (token.empty())
    return;
  if (!out.empty() && out.back() != ' ')
    out.push_back(' ');
  out += token;
}

/// Parse a dollar-quote delimiter at pos: returns tag length (including both
/// '$' signs) or 0 when pos does not start a valid delimiter.
std::size_t dollar_delimiter_length(const std::string &sql, std::size_t pos)
{
  if (pos >= sql.size() || sql[pos] != '$')
    return 0;
  std::size_t i = pos + 1;
  if (i < sql.size() && sql[i] == '$')
    return 2;
  if (i >= sql.size() || !is_ident_start(static_cast<unsigned char>(sql[i])))
    return 0;
  while (i < sql.size() && sql[i] != '$') {
    unsigned char c = static_cast<unsigned char>(sql[i]);
    if (!(std::isalnum(c) || c == '_'))
      return 0;
    ++i;
  }
  if (i >= sql.size() || sql[i] != '$')
    return 0;
  return i - pos + 1;
}

/// Skip a quoted region starting at quote position.  Returns index just past
/// the closing quote, or sql.size() when unterminated.
std::size_t skip_quoted(const std::string &sql, std::size_t pos, char quote)
{
  std::size_t i = pos + 1;
  while (i < sql.size()) {
    if (sql[i] == quote) {
      if (i + 1 < sql.size() && sql[i + 1] == quote) {
        i += 2;
        continue;
      }
      return i + 1;
    }
    if (sql[i] == '\\' && i + 1 < sql.size())
      i += 2;
    else
      ++i;
  }
  return sql.size();
}

std::string normalize_impl(const std::string &sql, int depth);

/// Look ahead to the first non-space character after pos.
std::size_t next_nonspace(const std::string &sql, std::size_t pos)
{
  while (pos < sql.size() &&
         std::isspace(static_cast<unsigned char>(sql[pos])))
    ++pos;
  return pos;
}

std::string normalize_impl(const std::string &sql, int depth)
{
  std::string out;
  out.reserve(sql.size());
  std::size_t i = 0;
  while (i < sql.size()) {
    unsigned char c = static_cast<unsigned char>(sql[i]);
    if (std::isspace(c)) {
      ++i;
      continue;
    }
    // Line comment.
    if (c == '-' && i + 1 < sql.size() && sql[i + 1] == '-') {
      i += 2;
      while (i < sql.size() && sql[i] != '\n')
        ++i;
      continue;
    }
    // Block comment, including nested PostgreSQL comments.
    if (c == '/' && i + 1 < sql.size() && sql[i + 1] == '*') {
      int nesting = 1;
      i += 2;
      while (i < sql.size() && nesting > 0) {
        if (sql[i] == '/' && i + 1 < sql.size() && sql[i + 1] == '*') {
          ++nesting;
          i += 2;
        } else if (sql[i] == '*' && i + 1 < sql.size() &&
                   sql[i + 1] == '/') {
          --nesting;
          i += 2;
        } else {
          ++i;
        }
      }
      continue;
    }
    // Single-quoted string literal.
    if (c == '\'') {
      i = skip_quoted(sql, i, '\'');
      append_token(out, "?S");
      continue;
    }
    // Double-quoted identifier; quoted function names are rare, so mask.
    if (c == '"') {
      i = skip_quoted(sql, i, '"');
      append_token(out, "?I");
      continue;
    }
    // Positional parameter $1.
    if (c == '$' && i + 1 < sql.size() &&
        std::isdigit(static_cast<unsigned char>(sql[i + 1]))) {
      ++i;
      while (i < sql.size() &&
             std::isdigit(static_cast<unsigned char>(sql[i])))
        ++i;
      append_token(out, "?P");
      continue;
    }
    // Dollar-quoted body: normalize its SQL content so different generated
    // function bodies remain distinct shapes instead of one giant blob.
    if (c == '$') {
      std::size_t delim = dollar_delimiter_length(sql, i);
      if (delim > 0) {
        std::string tag = sql.substr(i, delim);
        std::size_t body_start = i + delim;
        std::size_t close = sql.find(tag, body_start);
        if (close != std::string::npos) {
          std::string inner = sql.substr(body_start, close - body_start);
          if (depth < 4) {
            append_token(out, "?D(" + normalize_impl(inner, depth + 1) + ")");
          } else {
            append_token(out, "?D");
          }
          i = close + delim;
          continue;
        }
      }
      append_token(out, "$");
      ++i;
      continue;
    }
    // Numeric literal (including leading dot and scientific notation).
    if (std::isdigit(c) ||
        (c == '.' && i + 1 < sql.size() &&
         std::isdigit(static_cast<unsigned char>(sql[i + 1])))) {
      bool seen_dot = false;
      while (i < sql.size()) {
        unsigned char d = static_cast<unsigned char>(sql[i]);
        if (std::isdigit(d))
          ++i;
        else if (d == '.' && !seen_dot) {
          seen_dot = true;
          ++i;
        } else {
          break;
        }
      }
      if (i < sql.size() && (sql[i] == 'e' || sql[i] == 'E')) {
        std::size_t save = i;
        ++i;
        if (i < sql.size() && (sql[i] == '+' || sql[i] == '-'))
          ++i;
        if (i < sql.size() &&
            std::isdigit(static_cast<unsigned char>(sql[i]))) {
          while (i < sql.size() &&
                 std::isdigit(static_cast<unsigned char>(sql[i])))
            ++i;
        } else {
          i = save;
        }
      }
      append_token(out, "?N");
      continue;
    }
    // Unquoted identifier or keyword.
    if (is_ident_start(c)) {
      std::size_t start = i++;
      while (i < sql.size() &&
             is_ident_char(static_cast<unsigned char>(sql[i])))
        ++i;
      std::string word = sql.substr(start, i - start);
      for (char &ch : word)
        ch = static_cast<char>(
            std::tolower(static_cast<unsigned char>(ch)));
      std::size_t la = next_nonspace(sql, i);
      bool call = la < sql.size() && sql[la] == '(';
      if (is_keyword(word) || call)
        append_token(out, word);
      else
        append_token(out, "?I");
      continue;
    }
    // Runs of operators are kept together (for example ::, <>, ||, ->).
    if (std::strchr("+-*/%<>=!~^&|#@?:", c)) {
      std::size_t start = i++;
      while (i < sql.size() &&
             std::strchr("+-*/%<>=!~^&|#@?:",
                         sql[i])) {
        // Do not consume a comment start inside an operator run.
        if ((sql[i] == '-' && i + 1 < sql.size() && sql[i + 1] == '-') ||
            (sql[i] == '/' && i + 1 < sql.size() && sql[i + 1] == '*'))
          break;
        ++i;
      }
      append_token(out, sql.substr(start, i - start));
      continue;
    }
    // Punctuation.
    std::string token(1, static_cast<char>(c));
    append_token(out, token);
    ++i;
  }
  // Trim trailing spaces.
  while (!out.empty() && out.back() == ' ')
    out.pop_back();
  return out;
}

std::uint64_t fnv1a64(const std::string &text)
{
  std::uint64_t hash = 1469598103934665603ULL;
  for (unsigned char c : text) {
    hash ^= c;
    hash *= 1099511628211ULL;
  }
  return hash;
}

} // namespace

std::string normalize(const std::string &sql)
{
  return normalize_impl(sql, 0);
}

std::uint64_t hash_sql(const std::string &sql)
{
  return fnv1a64(normalize(sql));
}

void shape_limiter::configure(int max_per_family_shape)
{
  max_per_family_shape_ = max_per_family_shape;
}

void shape_limiter::reset()
{
  counts_.clear();
  accepted_ = 0;
  rejected_ = 0;
  unique_shapes_ = 0;
}

bool shape_limiter::try_accept(const std::string &family,
                               const std::string &sql)
{
  if (!enabled()) {
    ++accepted_;
    return true;
  }
  std::uint64_t h = hash_sql(sql);
  auto &per_family = counts_[family];
  auto it = per_family.find(h);
  if (it == per_family.end()) {
    per_family.emplace(h, 1);
    ++unique_shapes_;
    ++accepted_;
    return true;
  }
  if (it->second >= max_per_family_shape_) {
    ++rejected_;
    return false;
  }
  ++it->second;
  ++accepted_;
  return true;
}

std::string shape_limiter::stats_json() const
{
  std::ostringstream out;
  out << "\"max_per_family_shape\": " << max_per_family_shape_
      << ", \"accepted\": " << accepted_
      << ", \"rejected_duplicates\": " << rejected_
      << ", \"unique_shapes\": " << unique_shapes_;
  return out.str();
}

} // namespace sql_shape