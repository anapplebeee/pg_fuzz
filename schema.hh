/// @file
/// @brief Base class providing schema information to grammar

#ifndef SCHEMA_HH
#define SCHEMA_HH

#include <string>
#include <iostream>
#include <pqxx/pqxx>
#include <numeric>
#include <memory>

#include "relmodel.hh"
#include "random.hh"
#include "dialect.hh"
#include "builtin_catalog.hh"

/// Package procedure discovered in Oracle mode: a callable member with no
/// scalar result.  Kept separate from scalar routines because CALL syntax
/// differs and the routine model requires a non-null result type.
struct package_proc {
  std::string schema;   /// namespace owner (empty for unqualified lookups)
  std::string package;  /// package name qualifier
  std::string name;
  std::vector<sqltype *> argtypes;
  std::string ident() const {
    std::string out;
    if (!schema.empty())
      out += schema + ".";
    if (!package.empty())
      out += package + ".";
    return out + name;
  }
};

struct schema {
  sqltype *booltype;
  sqltype *inttype;
  sqltype *internaltype;
  sqltype *arraytype;

  std::vector<sqltype *> types;
  
  std::vector<table> tables;
  std::vector<op> operators;
  std::vector<routine> routines;
  std::vector<package_proc> package_procedures;
  std::vector<routine> aggregates;
  // Window functions (pg_proc.prokind = 'w') and set-returning functions
  // usable as FROM items. Kept separate from scalar routines because their
  // call syntax is different.
  std::vector<routine> window_functions;
  std::vector<routine> set_routines;

  /// Live built-in catalog inventory (functions, aggregates, window/set
  /// functions, built-in package members and standalone procedures).
  builtin_catalog::catalog builtin;

  std::shared_ptr<grammar_generator> generator =
      std::make_shared<pg_generator>();

  // pg_catalog type names are loaded through quote_ident(), so reserved
  // keywords such as numeric/timestamp/interval arrive as "\"numeric\"".
  // Compare logical type names independently of that quoting.
  static std::string base_type_name(const std::string &n) {
    // Strip an optional schema qualifier (pg_catalog.numeric,
    // sys."number", "pg_catalog"."varchar", ...) before comparing names.
    std::string v = n;
    size_t dot = v.rfind('.');
    if (dot != std::string::npos && dot + 1 < v.size())
      v = v.substr(dot + 1);
    if (v.size() >= 2 && v.front() == '"' && v.back() == '"') {
      std::string r = v.substr(1, v.size() - 2);
      std::string out;
      for (size_t i = 0; i < r.size(); ++i) {
        out += r[i];
        if (r[i] == '"' && i + 1 < r.size() && r[i + 1] == '"')
          ++i;
      }
      return out;
    }
    return v;
  }

  sqltype *find_type(const std::string &name) const {
    std::string wanted = base_type_name(name);
    for (auto t : types)
      if (t && base_type_name(t->name) == wanted)
        return t;
    return 0;
  }

  // Scalar, non-pseudo built-in types that are safe for generated casts,
  // DDL columns and literals. Falls back to whatever the catalog offers.
  std::vector<sqltype *> common_types() const {
    static const char *names[] = {
      "int2", "int4", "int8", "float4", "float8", "numeric", "text",
      "varchar", "bool", "date", "time", "timestamp", "timestamptz",
      "interval", "bytea", "uuid", "jsonb"
    };
    std::vector<sqltype *> result;
    for (auto name : names)
      if (sqltype *t = find_type(name))
        if (!t->pseudo)
          result.push_back(t);
    if (result.empty()) {
      for (auto t : types)
        if (t && !t->pseudo && t != internaltype && t != arraytype)
          result.push_back(t);
    }
    return result;
  }

  typedef std::tuple<sqltype *,sqltype *,sqltype *> typekey;
  std::multimap<typekey, op> index;
  typedef std::multimap<typekey, op>::iterator op_iterator;

  std::map<sqltype*, std::vector<routine*>>  routines_returning_type;
  std::map<sqltype*, std::vector<routine*>>  aggregates_returning_type;
  std::map<sqltype*, std::vector<routine*>>  parameterless_routines_returning_type;
  std::map<sqltype*, std::vector<table*>> tables_with_columns_of_type;
  std::map<sqltype*, std::vector<op*>> operators_returning_type;
  std::map<sqltype*, std::vector<sqltype*>> concrete_type;
  std::vector<table*> base_tables;

  string version;
  int version_num; // comparable version number
  bool in_recovery = false;

  const char *true_literal = "true";
  const char *false_literal = "false";
  
  virtual std::string quote_name(const std::string &id) = 0;
  
  void summary() {
    std::cout << "Found " << tables.size() <<
      " user table(s) in information schema." << std::endl;
  }
  void fill_scope(struct scope &s) {
    for (auto &t : tables)
      s.tables.push_back(&t);
    s.schema = this;
  }
  virtual void register_operator(op& o) {
    operators.push_back(o);
    typekey t(o.left, o.right, o.result);
    index.insert(std::pair<typekey,op>(t,o));
  }
  virtual void register_routine(routine& r) {
    routines.push_back(r);
  }
  virtual void register_aggregate(routine& r) {
    aggregates.push_back(r);
  }
  virtual op_iterator find_operator(sqltype *left, sqltype *right, sqltype *res) {
    typekey t(left, right, res);
    auto cons = index.equal_range(t);
    if (cons.first == cons.second)
      return index.end();
    else
      return random_pick<>(cons.first, cons.second);
  }
  schema() { }
  void generate_indexes();
};

#endif

