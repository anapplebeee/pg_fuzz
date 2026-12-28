/// @file
/// @brief schema and dut classes for PostgreSQL

#ifndef POSTGRES_HH
#define POSTGRES_HH

#include "dut.hh"
#include "relmodel.hh"
#include "schema.hh"

#include <pqxx/pqxx>

extern "C" {
#include <libpq-fe.h>
}

#define OID long

struct pg_type : sqltype {
  OID oid_;
  char typdelim_;
  OID typrelid_;
  OID typelem_;
  OID typarray_;
  char typtype_;
  pg_type(string name,
	  OID oid,
	  char typdelim,
	  OID typrelid,
	  OID typelem,
	  OID typarray,
	  char typtype)
    : sqltype(name), oid_(oid), typdelim_(typdelim), typrelid_(typrelid),
      typelem_(typelem), typarray_(typarray), typtype_(typtype) {
      // PostgreSQL forks may add non-standard typtype letters (openGauss uses
      // 'o' for Oracle collection types, 's' for anyset and 'u' for
      // undefined).  Treat these internal/collection types as pseudo types so
      // generators never project them or call routines with them.
      pseudo = (typtype_ == 'p' || typtype_ == 'o' ||
                typtype_ == 's' || typtype_ == 'u');
    }

  virtual bool consistent(struct sqltype *rvalue);
  bool consistent_(sqltype *rvalue);
};


struct schema_pqxx : public schema {
  pqxx::connection c;
  map<OID, pg_type*> oid2type;
  map<string, pg_type*> name2type;

  virtual std::string quote_name(const std::string &id) {
    return c.quote_name(id);
  }
  schema_pqxx(std::string &conninfo, bool no_catalog,
              const std::string &generator_override = std::string());
  /// Re-register routines and package members owned by a freshly created
  /// test schema (live pre_test).  Safe to call when the catalog has no
  /// matching objects.
  void reload_test_schema(const std::string &nsp);
private:
  void load_type_value_metadata(pqxx::work &w);
  void load_cast_catalog(pqxx::work &w);
  void load_catalog_names(pqxx::work &w);
  void load_package_members(pqxx::work &w, const std::string &nsp);
  void load_standalone_procedures(pqxx::work &w, const std::string &nsp);
  void load_test_types(pqxx::work &w, const std::string &nsp);
  void load_builtin_catalog(pqxx::work &w);
  void load_test_tables(pqxx::work &w, const std::string &nsp);
  sqltype *resolve_type(const std::string &oracle_type);
};

struct dut_pqxx : dut_base {
  pqxx::connection c;
  virtual void test(const std::string &stmt);
  dut_pqxx(std::string conninfo);
};

struct dut_libpq : dut_base {
     PGconn *conn = 0;
     std::string conninfo_;
     virtual void test(const std::string &stmt);
     virtual dut_exec_result execute(const std::string &stmt,
                                     bool autocommit_hint = false);
     void command(const std::string &stmt, long *rows = 0,
                  dut_exec_result *capture = 0);
     void connect(std::string &conninfo);
     void set_statement_timeout_ms(long ms);
     dut_libpq(std::string conninfo);
};

#endif
