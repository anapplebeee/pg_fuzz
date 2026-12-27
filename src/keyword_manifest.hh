/// @file
/// @brief Declared keyword catalogues embedded from the dialect kwlist.h files.
///
/// The three catalogues are denominators only.  They record which keywords each
/// dialect declares and how its parser classifies them:
///
///   * PostgreSQL 16.4              src/include/parser/kwlist.h            (471)
///   * IvorySQL 6.0 PG mode         src/include/parser/kwlist.h            (511)
///   * IvorySQL 6.0 Oracle mode     src/include/oracle_parser/ora_kwlist.h (582)
///
/// They are not a grammar coverage measurement.  Counting keywords that happen
/// to appear in generated SQL text says nothing about statement, clause or
/// expression coverage, so keyword coverage stays NOT_MEASURED in the
/// --grammar-coverage output.

#ifndef KEYWORD_MANIFEST_HH
#define KEYWORD_MANIFEST_HH

#include <cstddef>
#include <vector>

/// Keyword category from the third PG_KEYWORD() argument in kwlist.h.
enum keyword_category {
  KEYWORD_UNRESERVED,
  KEYWORD_COL_NAME,
  KEYWORD_TYPE_FUNC_NAME,
  KEYWORD_RESERVED,
  KEYWORD_CATEGORY_COUNT
};

struct keyword_entry {
  const char *word;
  keyword_category category;
};

enum keyword_dialect {
  KEYWORD_DIALECT_POSTGRESQL16 = 0,
  KEYWORD_DIALECT_IVORYSQL6_PG,
  KEYWORD_DIALECT_IVORYSQL6_ORACLE,
  KEYWORD_DIALECT_COUNT
};

struct keyword_dialect_manifest {
  const char *name;
  const char *source;
  const keyword_entry *entries;
  std::size_t count;
};

const keyword_dialect_manifest &keyword_manifest(keyword_dialect dialect);

struct keyword_category_counts {
  std::size_t total = 0;
  std::size_t by_category[KEYWORD_CATEGORY_COUNT] = {};
};

keyword_category_counts keyword_manifest_counts(keyword_dialect dialect);

/// Canonical kwlist.h category token, e.g. "UNRESERVED_KEYWORD".
const char *keyword_category_token(keyword_category category);
/// Stable lowercase key used in --grammar-coverage JSON, e.g. "unreserved".
const char *keyword_category_key(keyword_category category);

/// Keyword set difference from one dialect catalogue to another.
struct keyword_delta {
  std::vector<const char *> added;          // in `to`, not in `from`
  std::vector<const char *> removed;        // in `from`, not in `to`
  std::vector<const char *> recategorized;  // in both, category differs
};
keyword_delta keyword_manifest_delta(keyword_dialect from, keyword_dialect to);

#endif