/// @file
/// @brief Small delta-debugging minimizer for failing generated SQL.

#include "sql_minimizer.hh"

#include <algorithm>
#include <cctype>

namespace sql_minimizer {

namespace {

bool is_word_char(unsigned char c)
{
  return std::isalnum(c) || c == '_' || c == '$' || c >= 0x80;
}

std::string read_dollar_quoted(const std::string &sql, size_t pos)
{
  // $tag$ ... $tag$
  size_t end_tag = pos + 1;
  while (end_tag < sql.size() &&
         (std::isalnum(static_cast<unsigned char>(sql[end_tag])) ||
          sql[end_tag] == '_'))
    ++end_tag;
  if (end_tag >= sql.size() || sql[end_tag] != '$')
    return "";
  std::string tag = sql.substr(pos, end_tag - pos + 1);
  size_t close = sql.find(tag, end_tag + 1);
  if (close == std::string::npos)
    return sql.substr(pos);
  return sql.substr(pos, close + tag.size() - pos);
}

} // namespace

std::vector<std::string> tokenize(const std::string &sql)
{
  std::vector<std::string> tokens;
  size_t i = 0;
  const size_t n = sql.size();
  while (i < n) {
    unsigned char c = static_cast<unsigned char>(sql[i]);
    if (std::isspace(c)) {
      ++i;
      continue;
    }
    if (c == '-' && i + 1 < n && sql[i + 1] == '-') {
      size_t start = i;
      while (i < n && sql[i] != '\n')
        ++i;
      tokens.push_back(sql.substr(start, i - start));
      continue;
    }
    if (c == '/' && i + 1 < n && sql[i + 1] == '*') {
      size_t start = i;
      i += 2;
      while (i + 1 < n && !(sql[i] == '*' && sql[i + 1] == '/'))
        ++i;
      if (i + 1 < n)
        i += 2;
      tokens.push_back(sql.substr(start, i - start));
      continue;
    }
    // E'..', B'..', X'..', U&'..' literal prefixes stay attached.
    if ((c == 'e' || c == 'E' || c == 'b' || c == 'B' || c == 'x' ||
         c == 'X') && i + 1 < n && sql[i + 1] == '\'') {
      bool escape_aware = (c == 'e' || c == 'E');
      size_t start = i;
      i += 2;
      while (i < n) {
        if (sql[i] == '\'') {
          if (i + 1 < n && sql[i + 1] == '\'') {
            i += 2;
            continue;
          }
          ++i;
          break;
        }
        if (escape_aware && sql[i] == '\\' && i + 1 < n)
          i += 2;
        else
          ++i;
      }
      tokens.push_back(sql.substr(start, i - start));
      continue;
    }
    if ((c == 'u' || c == 'U') && i + 2 < n && sql[i + 1] == '&' &&
        sql[i + 2] == '\'') {
      size_t start = i;
      i += 3;
      while (i < n) {
        if (sql[i] == '\'') {
          if (i + 1 < n && sql[i + 1] == '\'') {
            i += 2;
            continue;
          }
          ++i;
          break;
        }
        ++i;
      }
      tokens.push_back(sql.substr(start, i - start));
      continue;
    }
    if (c == '\'') {
      size_t start = i++;
      while (i < n) {
        if (sql[i] == '\'') {
          if (i + 1 < n && sql[i + 1] == '\'') {
            i += 2;
            continue;
          }
          ++i;
          break;
        }
        ++i;
      }
      tokens.push_back(sql.substr(start, i - start));
      continue;
    }
    if (c == '"') {
      size_t start = i++;
      while (i < n) {
        if (sql[i] == '"') {
          if (i + 1 < n && sql[i + 1] == '"') {
            i += 2;
            continue;
          }
          ++i;
          break;
        }
        ++i;
      }
      tokens.push_back(sql.substr(start, i - start));
      continue;
    }
    if (c == '$') {
      std::string dollar = read_dollar_quoted(sql, i);
      if (!dollar.empty()) {
        tokens.push_back(dollar);
        i += dollar.size();
        continue;
      }
    }
    if (is_word_char(c)) {
      size_t start = i++;
      while (i < n && is_word_char(static_cast<unsigned char>(sql[i])))
        ++i;
      tokens.push_back(sql.substr(start, i - start));
      continue;
    }
    // Keep multi-character operators together.
    static const char *ops[] = {"->>", "::", ":=", "<=", ">=", "<>", "!=",
                                "||", "->", "#>>", "#>", "@>", "<@", "&&",
                                "..", "=>", "?|", "?&"};
    bool matched = false;
    for (const char *op : ops) {
      size_t len = std::char_traits<char>::length(op);
      if (sql.compare(i, len, op) == 0) {
        tokens.push_back(op);
        i += len;
        matched = true;
        break;
      }
    }
    if (!matched) {
      tokens.push_back(std::string(1, static_cast<char>(c)));
      ++i;
    }
  }
  return tokens;
}

std::string join(const std::vector<std::string> &tokens)
{
  std::string out;
  for (size_t i = 0; i < tokens.size(); ++i) {
    if (i)
      out += ' ';
    out += tokens[i];
  }
  return out;
}

outcome minimize(const std::string &sql,
                 const std::function<bool(const std::string &)> &still_fails,
                 size_t max_evaluations)
{
  outcome result;
  result.original_tokens = tokenize(sql).size();
  result.minimized_tokens = result.original_tokens;
  result.sql = sql;
  if (!still_fails)
    return result;
  ++result.evaluations;
  if (!still_fails(sql))
    return result;
  result.minimized = true;

  std::vector<std::string> tokens = tokenize(sql);
  size_t granularity = 2;
  while (tokens.size() >= 2 && result.evaluations < max_evaluations) {
    size_t chunk = (tokens.size() + granularity - 1) / granularity;
    if (chunk == 0)
      chunk = 1;
    bool reduced = false;
    for (size_t start = 0; start < tokens.size() &&
                           result.evaluations < max_evaluations;
         start += chunk) {
      size_t end = std::min(tokens.size(), start + chunk);
      std::vector<std::string> candidate;
      candidate.insert(candidate.end(), tokens.begin(), tokens.begin() + start);
      candidate.insert(candidate.end(), tokens.begin() + end, tokens.end());
      if (candidate.empty())
        continue;
      std::string text = join(candidate);
      ++result.evaluations;
      if (still_fails(text)) {
        tokens.swap(candidate);
        granularity = std::max<size_t>(2, granularity - 1);
        reduced = true;
        break;
      }
    }
    if (reduced)
      continue;
    if (granularity >= tokens.size())
      break;
    granularity = std::min(tokens.size(), granularity * 2);
    if (granularity >= tokens.size() && chunk == 1) {
      // The last granularity level tried all individual tokens.
      break;
    }
  }
  result.sql = join(tokens);
  result.minimized_tokens = tokens.size();
  return result;
}

} // namespace sql_minimizer