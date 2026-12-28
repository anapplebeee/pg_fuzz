/// @file
/// @brief Parse PostgreSQL-compatible server version strings.

#include "server_version.hh"

#include <cctype>
#include <cstdlib>
#include <sstream>

namespace {

/// Parse "major.minor[.patch]" starting at pos.  PostgreSQL version strings
/// usually have two numeric components ("16.4"), while IvorySQL and some
/// builds include a patch component ("6.0.1").
bool parse_version_parts(const std::string &text, size_t pos,
                         int *values, size_t *end_pos = nullptr)
{
  size_t i = pos;
  int parsed_count = 0;
  while (parsed_count < 3) {
    if (i >= text.size() || !std::isdigit(static_cast<unsigned char>(text[i])))
      break;
    const char *begin = text.c_str() + i;
    char *end = nullptr;
    long parsed = std::strtol(begin, &end, 10);
    if (end == begin || parsed < 0 || parsed > 1000000)
      return false;
    values[parsed_count++] = static_cast<int>(parsed);
    i += static_cast<size_t>(end - begin);
    if (i < text.size() && text[i] == '.') {
      if (i + 1 >= text.size() ||
          !std::isdigit(static_cast<unsigned char>(text[i + 1])))
        return false;
      ++i;
      continue;
    }
    break;
  }
  if (parsed_count < 2)
    return false;
  if (end_pos)
    *end_pos = i;
  return true;
}

int pg_version_num(int major, int minor, int patch)
{
  // Matches SHOW server_version_num: PG >= 10 uses major*10000 + minor
  // (16.4 -> 160004, 19.0 -> 190000); 9.x uses major*10000 + minor*100 +
  // patch.
  if (major >= 10)
    return major * 10000 + minor;
  return major * 10000 + minor * 100 + patch;
}

int semantic_version_num(int major, int minor, int patch)
{
  // Application-style semantic version number (IvorySQL 6.0.0 -> 60000,
  // openGauss 7.0.0 -> 70000).
  return major * 10000 + minor * 100 + patch;
}

size_t find_case_insensitive(const std::string &text, const char *needle,
                             size_t start = 0)
{
  const std::string n(needle);
  if (n.empty() || start >= text.size())
    return std::string::npos;
  for (size_t i = start; i + n.size() <= text.size(); ++i) {
    size_t j = 0;
    while (j < n.size() &&
           std::tolower(static_cast<unsigned char>(text[i + j])) ==
               std::tolower(static_cast<unsigned char>(n[j])))
      ++j;
    if (j == n.size())
      return i;
  }
  return std::string::npos;
}

bool parse_opengauss_fields(const std::string &text, server_version_info &out)
{
  size_t pos = find_case_insensitive(text, "opengauss");
  if (pos == std::string::npos)
    return false;
  out.open_gauss_marker = true;
  size_t i = pos + std::string("opengauss").size();
  while (i < text.size() &&
         (std::isspace(static_cast<unsigned char>(text[i])) ||
          text[i] == '-' || text[i] == '_'))
    ++i;
  int parts[3] = {0, 0, 0};
  size_t end = 0;
  if (!parse_version_parts(text, i, parts, &end))
    return true;
  out.opengauss_major = parts[0];
  out.opengauss_minor = parts[1];
  out.opengauss_patch = parts[2];
  out.opengauss_version_num =
      semantic_version_num(parts[0], parts[1], parts[2]);
  return true;
}

} // namespace

bool parse_server_version(const std::string &version_output,
                          server_version_info &out)
{
  out = server_version_info();
  out.raw = version_output;

  const bool has_opengauss = parse_opengauss_fields(version_output, out);

  size_t pos = version_output.find("PostgreSQL");
  if (pos == std::string::npos)
    return has_opengauss;
  pos += std::string("PostgreSQL").size();
  while (pos < version_output.size() &&
         std::isspace(static_cast<unsigned char>(version_output[pos])))
    ++pos;

  // Pre-release/driver suffixes such as "16beta1" are not accepted here;
  // production servers used by pg_fuzz report numeric versions.
  int parts[3] = {0, 0, 0};
  size_t end = 0;
  if (!parse_version_parts(version_output, pos, parts, &end))
    return has_opengauss;
  out.major = parts[0];
  out.minor = parts[1];
  out.patch = parts[2];
  if (out.major <= 0)
    return has_opengauss;
  // PostgreSQL >= 10 uses major/minor only; pg_version_num matches SHOW
  // server_version_num for all supported versions.
  out.version_num = pg_version_num(out.major, out.minor, out.patch);

  size_t ivory = version_output.find("IvorySQL", end);
  if (ivory != std::string::npos) {
    size_t i = ivory + std::string("IvorySQL").size();
    while (i < version_output.size() &&
           std::isspace(static_cast<unsigned char>(version_output[i])))
      ++i;
    int ivers[3] = {0, 0, 0};
    size_t iend = 0;
    if (parse_version_parts(version_output, i, ivers, &iend)) {
      out.ivorysql_major = ivers[0];
      out.ivorysql_minor = ivers[1];
      out.ivorysql_patch = ivers[2];
      if (out.ivorysql_major > 0)
        out.ivorysql_version_num =
            semantic_version_num(out.ivorysql_major, out.ivorysql_minor,
                                 out.ivorysql_patch);
    }
  }
  return out.valid();
}

bool parse_opengauss_version(const std::string &version_text,
                             server_version_info &out)
{
  out = server_version_info();
  out.raw = version_text;
  if (parse_opengauss_fields(version_text, out))
    return out.has_opengauss();
  size_t i = 0;
  while (i < version_text.size() &&
         std::isspace(static_cast<unsigned char>(version_text[i])))
    ++i;
  int parts[3] = {0, 0, 0};
  size_t end = 0;
  if (!parse_version_parts(version_text, i, parts, &end))
    return false;
  out.open_gauss_marker = true;
  out.opengauss_major = parts[0];
  out.opengauss_minor = parts[1];
  out.opengauss_patch = parts[2];
  out.opengauss_version_num =
      semantic_version_num(parts[0], parts[1], parts[2]);
  return out.has_opengauss();
}

pg_generator_version select_pg_generator_version(
    const server_version_info &version)
{
  if (!version.valid())
    return pg_generator_version::generic;
  if (version.major >= 19)
    return pg_generator_version::pg19;
  if (version.major == 18)
    return pg_generator_version::pg18;
  if (version.major == 17)
    return pg_generator_version::pg17;
  return pg_generator_version::pg16;
}

const char *pg_generator_version_name(pg_generator_version version)
{
  switch (version) {
  case pg_generator_version::pg16: return "pg16";
  case pg_generator_version::pg17: return "pg17";
  case pg_generator_version::pg18: return "pg18";
  case pg_generator_version::pg19: return "pg19";
  case pg_generator_version::generic: break;
  }
  return "pg";
}