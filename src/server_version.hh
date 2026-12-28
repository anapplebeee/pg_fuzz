/// @file
/// @brief Parse PostgreSQL-compatible server version strings.
///
/// Version selection is driven by the output of `select version()` rather
/// than a separate `SHOW server_version_num` query.  IvorySQL reports its own
/// version in parentheses, e.g.
/// "PostgreSQL 19.0 (IvorySQL 6.0) on x86_64-pc-linux-gnu ...".

#ifndef SERVER_VERSION_HH
#define SERVER_VERSION_HH

#include <string>

struct server_version_info {
  std::string raw;
  int major = 0;
  int minor = 0;
  int patch = 0;
  /// PostgreSQL-compatible version number (16.4 -> 160004, 19.0 -> 190000).
  int version_num = 0;
  int ivorysql_major = 0;
  int ivorysql_minor = 0;
  int ivorysql_patch = 0;
  /// IvorySQL semantic version number (6.0 -> 60000).
  int ivorysql_version_num = 0;

  bool valid() const { return major > 0 && version_num > 0; }
  bool has_ivorysql() const { return ivorysql_major > 0; }
};

/// Policy family selected for PostgreSQL servers.  Higher version families
/// inherit from lower ones and override only version-specific behavior.
enum class pg_generator_version {
  generic,
  pg16,
  pg17,
  pg18,
  pg19
};

bool parse_server_version(const std::string &version_output,
                          server_version_info &out);
pg_generator_version select_pg_generator_version(
    const server_version_info &version);
const char *pg_generator_version_name(pg_generator_version version);

#endif