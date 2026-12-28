/// @file
/// @brief Parse PostgreSQL-compatible server version strings.
///
/// Version selection is driven by the output of `select version()` rather
/// than a separate `SHOW server_version_num` query.  IvorySQL reports its own
/// version in parentheses, e.g.
/// "PostgreSQL 19.0 (IvorySQL 6.0) on x86_64-pc-linux-gnu ...".
/// openGauss reports its own version without a PostgreSQL prefix, e.g.
/// "(openGauss 8.0.0-RC1 build ...)" or the older
/// "PostgreSQL 9.2.4 (openGauss-1.0.0 build ...)".

#ifndef SERVER_VERSION_HH
#define SERVER_VERSION_HH

#include <string>

struct server_version_info {
  std::string raw;
  int major = 0;
  int minor = 0;
  int patch = 0;
  /// PostgreSQL-compatible version number (16.4 -> 160004, 19.0 -> 190000).
  /// openGauss version strings without a PostgreSQL prefix leave this 0.
  int version_num = 0;
  int ivorysql_major = 0;
  int ivorysql_minor = 0;
  int ivorysql_patch = 0;
  /// IvorySQL semantic version number (6.0 -> 60000).
  int ivorysql_version_num = 0;
  int opengauss_major = 0;
  int opengauss_minor = 0;
  int opengauss_patch = 0;
  /// openGauss semantic version number (7.0.0 -> 70000).
  int opengauss_version_num = 0;
  /// True when the version output names openGauss even if no numeric
  /// openGauss version component could be parsed.
  bool open_gauss_marker = false;

  bool valid() const { return (major > 0 && version_num > 0) || has_opengauss(); }
  bool has_ivorysql() const { return ivorysql_major > 0; }
  bool has_opengauss() const { return open_gauss_marker || opengauss_major > 0; }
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
/// Parse a bare or prefixed openGauss version returned by
/// `select opengauss_version()` (e.g. "7.0.0" or "openGauss 7.0.0").
bool parse_opengauss_version(const std::string &version_text,
                             server_version_info &out);
pg_generator_version select_pg_generator_version(
    const server_version_info &version);
const char *pg_generator_version_name(pg_generator_version version);

#endif