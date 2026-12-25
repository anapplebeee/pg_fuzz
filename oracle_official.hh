/// @file
/// @brief Oracle Database official-syntax generator.
///
/// Unlike PG and IvorySQL Oracle generators, this generator does not use
/// PostgreSQL or IvorySQL gram.y statement families as a coverage claim. It
/// emits only Oracle SQL/PLSQL families authored from Oracle Database 21c SQL
/// Language Reference categories.

#ifndef ORACLE_OFFICIAL_HH
#define ORACLE_OFFICIAL_HH

#include "ivory_oracle.hh"

struct oracle_official_generator : ivory_oracle_generator {
  generator_kind kind() const override { return generator_kind::oracle; }
  bool include_base_families() const override { return false; }
  bool supports_ivory_family() const override { return false; }
  bool supports_oracle_family() const override { return true; }
};

#endif