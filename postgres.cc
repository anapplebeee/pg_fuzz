#include "postgres.hh"
#include "config.h"
#include "package_meta.hh"
#include <cctype>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <sstream>

#ifndef HAVE_BOOST_REGEX
#include <regex>
#else
#include <boost/regex.hpp>
using boost::regex;
using boost::smatch;
using boost::regex_match;
#endif

using namespace std;

static regex e_timeout("ERROR:  canceling statement due to statement timeout(\n|.)*");
static regex e_syntax("ERROR:  syntax error at or near(\n|.)*");

namespace {

std::string fnv_hex(const std::string &bytes)
{
  std::uint64_t h = 1469598103934665603ULL;
  for (unsigned char c : bytes) {
    h ^= c;
    h *= 1099511628211ULL;
  }
  std::ostringstream out;
  out << std::hex << std::setfill('0') << std::setw(16) << h;
  return out.str();
}

std::string truncate_text(const std::string &text, size_t limit = 512)
{
  if (text.size() <= limit)
    return text;
  return text.substr(0, limit) + "...";
}

/// Capture a deterministic, boundary-sensitive digest of all returned cells
/// plus the first row/scalar for diagnostics.  The digest encodes nulls and
/// length-prefixes each value so "a|b" and "a","b" cannot collide.
void capture_result(PGresult *res, dut_exec_result &out)
{
  int nrows = PQntuples(res);
  int ncols = PQnfields(res);
  out.has_result_set = true;
  out.columns = ncols;
  out.rows = nrows;
  std::ostringstream canonical;
  canonical << "R" << nrows << "C" << ncols << ";";
  std::ostringstream first;
  for (int r = 0; r < nrows; ++r) {
    for (int c = 0; c < ncols; ++c) {
      bool is_null = PQgetisnull(res, r, c) != 0;
      std::string value = is_null ? "" : std::string(PQgetvalue(res, r, c),
                                                      PQgetlength(res, r, c));
      if (is_null) {
        canonical << "N;";
      } else {
        canonical << "V" << value.size() << ":" << value << ";";
      }
      if (r == 0) {
        if (c)
          first << "|";
        first << (is_null ? "NULL" : value);
      }
      if (r == 0 && c == 0) {
        out.scalar_is_null = is_null;
        out.scalar_value = is_null ? "" : value;
      }
    }
  }
  if (nrows == 0 || ncols == 0) {
    out.scalar_is_null = true;
    out.scalar_value.clear();
  }
  out.first_row = truncate_text(first.str());
  out.digest = fnv_hex(canonical.str());
}

} // namespace

bool pg_type::consistent(sqltype *rvalue)
{
  pg_type *t = dynamic_cast<pg_type*>(rvalue);

  if (!t) {
    cerr << "unknown type: " << rvalue->name  << endl;
    return false;
  }

  switch(typtype_) {
  case 'b': /* base type */
  case 'c': /* composite type */
  case 'd': /* domain */
  case 'r': /* range */
  case 'm': /* multirange */
  case 'e': /* enum */
    return this == t;
    
  case 'p': /* pseudo type: accept any concrete matching type */
    if (name == "anyarray" || name == "anycompatiblearray") {
      return t->typelem_ != InvalidOid;
    } else if (name == "anynonarray" || name == "anycompatiblenonarray") {
      return t->typelem_ == InvalidOid;
    } else if(name == "anyenum") {
      return t->typtype_ == 'e';
    } else if (name == "\"any\"" || name == "anycompatible") { /* as quoted by quote_ident() */
      return t->typtype_ != 'p'; /* any non-pseudo type */
    } else if (name == "anyelement") {
      return t->typelem_ == InvalidOid;
    } else if (name == "anyrange" || name == "anycompatiblerange") {
      return t->typtype_ == 'r';
    } else if (name == "anymultirange" || name == "anycompatiblemultirange") {
      return t->typtype_ == 'm';
    } else if (name == "record") {
      return t->typtype_ == 'c';
    } else if (name == "cstring") {
      return this == t;
    } else {
      return false;
    }
      
  default:
    throw std::logic_error("unknown typtype");
  }
}

dut_pqxx::dut_pqxx(std::string conninfo)
  : c(conninfo)
{
     c.set_variable("statement_timeout", "'1s'");
     c.set_variable("client_min_messages", "'ERROR'");
     c.set_variable("application_name", "'" PACKAGE "::dut'");
}

void dut_pqxx::test(const std::string &stmt)
{
  try {
#if !defined(HAVE_LIBPQXX7) && !defined(HAVE_LIBPQXX8)
    if(!c.is_open())
       c.activate();
#endif

    pqxx::work w(c);
    w.exec(stmt.c_str());
    w.abort();
  } catch (const pqxx::failure &e) {
    if ((dynamic_cast<const pqxx::broken_connection *>(&e))) {
      /* re-throw to outer loop to recover session. */
      throw dut::broken(e.what());
    }

    if (regex_match(e.what(), e_timeout))
      throw dut::timeout(e.what());
    else if (regex_match(e.what(), e_syntax))
      throw dut::syntax(e.what());
    else
      throw dut::failure(e.what());
  }
}


static void load_extra_routine_catalog(pqxx::work &w, const string &query,
                                       map<OID, pg_type*> &oid2type,
                                       vector<routine> &target);

schema_pqxx::schema_pqxx(std::string &conninfo, bool no_catalog,
                         const std::string &generator_override) : c(conninfo)
{
  c.set_variable("application_name", "'" PACKAGE "::schema'");

  pqxx::work w(c);
  generator = std::make_shared<pg_generator>();
  pqxx::result r = w.exec("select version()");
  version = r[0][0].as<string>();

  r = w.exec("SHOW server_version_num");
  version_num = r[0][0].as<int>();

  r = w.exec("select coalesce(current_setting('ivorysql.compatible_mode', true), ''), "
             "pg_is_in_recovery()");
  if (!r.empty()) {
    string mode = r[0][0].as<string>();
    string recovery = r[0][1].as<string>();
    in_recovery = (recovery == "t" || recovery == "true" || recovery == "1");
    if (mode == "oracle")
      generator = make_generator(generator_kind::ivorysql_oracle);
  }
  if (!generator_override.empty()) {
    generator_kind requested = generator_kind::pg;
    if (!parse_generator_kind(generator_override, requested))
      throw runtime_error("unknown generator: " + generator_override);
    generator = make_generator(requested);
  }

  // address the schema change in postgresql 11 that replaced proisagg and proiswindow with prokind
  string procedure_is_aggregate = version_num < 110000 ? "proisagg" : "prokind = 'a'";
  string procedure_is_window = version_num < 110000 ? "proiswindow" : "prokind = 'w'";

  cerr << "Loading types...";

  r = w.exec(generator->type_load_query());
  
  for (auto row = r.begin(); row != r.end(); ++row) {
#ifdef HAVE_LIBPQXX8
    pqxx::row_ref row_ref = row[0];
    string name(row_ref[0].as<string>());
    OID oid(row_ref[1].as<OID>());
    string typdelim(row_ref[2].as<string>());
    OID typrelid(row_ref[3].as<OID>());
    OID typelem(row_ref[4].as<OID>());
    OID typarray(row_ref[5].as<OID>());
    string typtype(row_ref[6].as<string>());
#else
    string name(row[0].as<string>());
    OID oid(row[1].as<OID>());
    string typdelim(row[2].as<string>());
    OID typrelid(row[3].as<OID>());
    OID typelem(row[4].as<OID>());
    OID typarray(row[5].as<OID>());
    string typtype(row[6].as<string>());
#endif
    //       if (schema == "pg_catalog")
    // 	continue;
    //       if (schema == "information_schema")
    // 	continue;

    pg_type *t = new pg_type(name,oid,typdelim[0],typrelid, typelem, typarray, typtype[0]);
    oid2type[oid] = t;
    name2type[name] = t;
    types.push_back(t);
  }

  booltype = find_type("bool");
  inttype = find_type("int4");

  internaltype = find_type("internal");
  arraytype = find_type("anyarray");

  cerr << "done." << endl;

  cerr << "Loading tables...";
  r = w.exec("select table_name, "
		    "table_schema, "
	            "is_insertable_into, "
	            "table_type "
	     "from information_schema.tables "
	     "where table_name <> 'pg_shmem_allocations_numa'");
	     
  for (auto row = r.begin(); row != r.end(); ++row) {
#ifdef HAVE_LIBPQXX8
    pqxx::row_ref row_ref = row[0];
    string schema(row_ref[1].as<string>());
    string insertable(row_ref[2].as<string>());
    string table_type(row_ref[3].as<string>());
#else
    string schema(row[1].as<string>());
    string insertable(row[2].as<string>());
    string table_type(row[3].as<string>());
#endif

	if (no_catalog && ((schema == "pg_catalog") || (schema == "information_schema")))
		continue;
      
    tables.push_back(
#ifdef HAVE_LIBPQXX8
			   table(row[0][0].as<string>(),
#else
			   table(row[0].as<string>(),
#endif
			   schema,
			   ((insertable == "YES") ? true : false),
			   ((table_type == "BASE TABLE") ? true : false)));
  }
	     
  cerr << "done." << endl;

  cerr << "Loading columns and constraints...";

  for (auto t = tables.begin(); t != tables.end(); ++t) {
    string q("select attname, "
	     "atttypid, coalesce(attnotnull, false), "
	     "coalesce(atthasdef or attidentity <> '' or attgenerated <> '', false) "
	     "from pg_attribute join pg_class c on( c.oid = attrelid ) "
	     "join pg_namespace n on n.oid = relnamespace "
	     "where not attisdropped "
	     "and attname not in "
	     "('xmin', 'xmax', 'ctid', 'cmin', 'cmax', 'tableoid', 'oid') "
	     // Composite columns (or arrays of composites) whose row type has
	     // pseudo-typed attributes cannot be projected in views or DML.
	     "and not exists (select 1 from pg_type ct "
	     "join pg_attribute ca on ca.attrelid = ct.typrelid and not ca.attisdropped "
	     "join pg_type cat on cat.oid = ca.atttypid "
	     "where cat.typtype = 'p' and (ct.oid = pg_attribute.atttypid "
	     "or ct.oid = (select t2.typelem from pg_type t2 where t2.oid = pg_attribute.atttypid))) ");
    q += " and relname = " + w.quote(t->name);
    q += " and nspname = " + w.quote(t->schema);

    r = w.exec(q);
    for (auto row : r) {
      sqltype *coltype = oid2type[row[1].as<OID>()];
      // PostgreSQL catalog tables expose internal/pseudo-typed columns
      // (anyarray, anyelement, ...) that cannot appear in ordinary SQL
      // expressions or set operations. Keep them out of the model.
      if (!coltype || coltype->pseudo)
        continue;
      column c(row[0].as<string>(), coltype);
      c.not_null = row[2].as<bool>();
      c.has_default = row[3].as<bool>();
      t->columns().push_back(c);
    }

    // Mark foreign-key columns so INSERT/UPDATE can avoid generating values
    // that violate referential integrity (for nullable FK columns use NULL).
    q = "select distinct a.attname from pg_constraint con "
        "cross join lateral unnest(con.conkey) as k(attnum) "
        "join pg_attribute a on a.attrelid = con.conrelid and a.attnum = k.attnum "
        "where con.contype = 'f' and con.conrelid = ("
        "select oid from pg_class where relname = " + w.quote(t->name) +
        " and relnamespace = (select oid from pg_namespace where nspname = " +
        w.quote(t->schema) + "))";
    for (auto row : w.exec(q)) {
      string fkcol = row[0].as<string>();
      for (auto &c : t->columns())
        if (c.name == fkcol)
          c.is_foreign_key = true;
    }

    q = "select conname from pg_class t "
      "join pg_constraint c on (t.oid = c.conrelid) "
      "where contype in ('u', 'p') ";
    q += " and relnamespace = (select oid from pg_namespace where nspname = " + w.quote(t->schema) + ")";
    q += " and relname = " + w.quote(t->name);
    for (auto row : w.exec(q)) {
      t->constraints.push_back(row[0].as<string>());
    }

    q = "select c.conname, a.attname from pg_constraint c "
        "cross join lateral unnest(c.conkey) with ordinality as k(attnum, ord) "
        "join pg_attribute a on a.attrelid = c.conrelid and a.attnum = k.attnum "
        "where c.contype in ('p', 'u') and c.conrelid = ("
        "select oid from pg_class where relname = " + w.quote(t->name) +
        " and relnamespace = (select oid from pg_namespace where nspname = " +
        w.quote(t->schema) + ")) "
        "order by c.conname, k.ord";
    string previous;
    for (auto row : w.exec(q)) {
      string name = row[0].as<string>();
      if (name != previous) {
        t->unique_keys.push_back({});
        previous = name;
      }
      t->unique_keys.back().push_back(row[1].as<string>());
    }
  }

  string fk_q = "select n.nspname, c.relname from pg_constraint con "
      "join pg_class c on c.oid = con.confrelid "
      "join pg_namespace n on n.oid = c.relnamespace "
      "where con.contype = 'f'";
  for (auto row : w.exec(fk_q)) {
    string schema_name = row[0].as<string>();
    string table_name = row[1].as<string>();
    for (auto &tab : tables) {
      if (tab.schema == schema_name && tab.name == table_name) {
        tab.referenced_by_fk = true;
        break;
      }
    }
  }

  cerr << "Loading operators...";

  r = w.exec("select oprname, oprleft,"
		    "oprright, oprresult "
		    "from pg_catalog.pg_operator "
                    "where 0 not in (oprresult, oprright, oprleft) ");
  for (auto row : r) {
    op o(row[0].as<string>(),
	 oid2type[row[1].as<OID>()],
	 oid2type[row[2].as<OID>()],
	 oid2type[row[3].as<OID>()]);
    register_operator(o);
  }

  cerr << "done." << endl;

  cerr << "Loading routines...";
  string routines_q = "select (select nspname from pg_namespace where oid = pronamespace), oid, prorettype, proname "
	     "from pg_proc "
	     "where prorettype::regtype::text not in ('event_trigger', 'trigger', 'opaque', 'internal') "
	     "and provariadic = 0 "
	     "and proname <> 'pg_event_trigger_table_rewrite_reason' "
	     "and proname <> 'pg_event_trigger_table_rewrite_oid' "
	     "and proname <> 'lastval' "
	     "and proname <> 'pg_has_role' "
	     "and proname <> 'uuid' "
	     "and proname <> 'amvalidate' "
	     "and proname <> 'row_security_active' "
	     "and proname <> 'hashchar' "
	     "and proname !~ '^numeric_(exp|ln|log|sqrt|power)$' "
	     "and proname !~ '^(acldefault|makeaclitem|aclinsert|aclremove|aclcontains)$' "
	     "and proname !~ '^(json|jsonb)_array_length$' "
	     "and not (proname in ('lengthc', 'lengthb') "
	     "and pg_get_function_identity_arguments(oid) ~ '(clob|blob|nclob|raw)') "
	     "and not (proname = 'jsonb_delete' "
	     "and pg_get_function_identity_arguments(oid) ~ '(integer|int4)') "
	     "and proname not in ('set_config', 'current_setting', 'ts_headline', "
	     "'to_ascii', 'char', 'pg_database_size', 'pg_reload_conf', 'pg_rotate_logfile', "
	     "'pg_terminate_backend', 'pg_cancel_backend', 'pg_sleep', "
	     "'pg_backup_start', 'pg_backup_stop', 'pg_start_backup', 'pg_stop_backup', "
	     "'pg_switch_wal', 'pg_switch_xlog', 'pg_current_logfile', "
	     "'pg_get_package_head', 'pg_get_subprocs_in_package', 'pg_package_is_visible', "
	     "'pg_database_collation_actual_version', "
	     "'encode', 'decode', 'convert_from', 'convert_to', 'like_escape', "
	     "'parse_ident', 'json_to_tsvector', 'jsonb_to_tsvector', "
	     "'to_tsquery', 'plainto_tsquery', 'phraseto_tsquery', 'websearch_to_tsquery', "
	     "'regexp_match', 'regexp_matches', 'regexp_replace', "
	     "'regexp_split_to_array', 'regexp_split_to_table', 'interval_div', "
	     "'log', 'log10', 'ln', 'sqrt', 'power', 'pow', 'exp', "
	     "'asin', 'acos', 'asind', 'acosd', 'atanh', 'acosh', "
	     "'factorial', 'gamma', 'lgamma', "
	     "'atanh', 'acosh', 'pg_promote', 'pg_create_restore_point') "
	     "and proname !~ '^pg_(stat_reset|advisory_|replication_origin_|replication_slot_)' "
	     "and proname !~ '^pg_create_(physical|logical)_replication_slot$' "
	     "and proname not in ('pg_get_acl', 'pg_read_file', 'pg_read_binary_file', "
	     "'pg_stat_file') "
	     "and not (proname = 'random' and pg_get_function_identity_arguments(oid) <> '') "
	     "and proname !~ '^pg_ls_' "
	     "and proname !~ 'wal_replay' "
	     "and proname !~ '^binary_upgrade_' "
	     "and proname !~ '^ri_fkey_' "
	     "and proname !~ '^(get_byte|set_byte|get_bit|set_bit)$' "
		     "and proname !~ '^has_.*_privilege$' "
		     "and proname !~ '^(extract|date_part|date_trunc|timezone)$' "
		     "and proname !~ '^pg_tablespace_(size|location)$' "
		     "and proname !~ '^(lo_.*|loread|lowrite)$' "
		     "and proname !~ '^(int2|int4|int8)$' "
		     "and proname !~ '^(to_char|to_date|to_timestamp|to_number|to_binary_float|to_binary_double)$' "
		     "and not (proretset or " + procedure_is_aggregate + " or " + procedure_is_window + ") ";
  routines_q += generator->routine_filter_sql();
  r = w.exec(routines_q);

  for (auto row : r) {
    routine proc(row[0].as<string>(),
		 row[1].as<string>(),
		 oid2type[row[2].as<long>()],
		 row[3].as<string>());
    register_routine(proc);
  }

  cerr << "done." << endl;

  cerr << "Loading routine parameters...";

  for (auto &proc : routines) {
    string q("select unnest(proargtypes) "
	     "from pg_proc ");
    q += " where oid = " + w.quote(proc.specific_name);
      
    r = w.exec(q);
    for (auto row : r) {
      sqltype *t = oid2type[row[0].as<OID>()];
      assert(t);
      proc.argtypes.push_back(t);
    }
  }
  cerr << "done." << endl;

  // Oracle mode: package specification members are kept in pg_package, not
  // pg_proc.  Skip silently when the catalog is absent (PostgreSQL 16 /
  // IvorySQL PG mode) or the generator is not Oracle mode.
  if (generator->oracle_mode()) {
    pqxx::result pkg_check = w.exec(
      "select to_regclass('pg_catalog.pg_package')");
    bool has_package = !pkg_check.empty() && !pkg_check[0][0].is_null();
    if (has_package)
      load_package_members(w, "");
  }

  cerr << "Loading aggregates...";
  r = w.exec("select (select nspname from pg_namespace where oid = pronamespace), oid, prorettype, proname "
	     "from pg_proc "
	     "where prorettype::regtype::text not in ('event_trigger', 'trigger', 'opaque', 'internal') "
	     "and provariadic = 0 "
	     "and proname not in ('pg_event_trigger_table_rewrite_reason') "
	     "and proname not in ('percentile_cont', 'dense_rank', 'cume_dist', "
	     "'rank', 'test_rank', 'percent_rank', 'percentile_disc', 'mode', 'test_percentile_disc') "
	     "and proname !~ '^ri_fkey_' "
	     "and not (proretset or " + procedure_is_window + ") "
	     "and " + procedure_is_aggregate);

  for (auto row : r) {
    routine proc(row[0].as<string>(),
		 row[1].as<string>(),
		 oid2type[row[2].as<OID>()],
		 row[3].as<string>());
    register_aggregate(proc);
  }

  cerr << "done." << endl;

  cerr << "Loading aggregate parameters...";

  for (auto &proc : aggregates) {
    string q("select unnest(proargtypes) "
	     "from pg_proc ");
    q += " where oid = " + w.quote(proc.specific_name);
      
    r = w.exec(q);
    for (auto row : r) {
      sqltype *t = oid2type[row[0].as<OID>()];
      assert(t);
      proc.argtypes.push_back(t);
    }
  }
  cerr << "done." << endl;

  auto usable = [&](const routine &proc) {
    if (!proc.restype || proc.restype->pseudo ||
        proc.restype == internaltype || proc.restype == arraytype)
      return false;
    for (auto arg : proc.argtypes)
      if (!arg || arg->pseudo || arg == internaltype || arg == arraytype)
        return false;
    return true;
  };

  cerr << "Loading window functions...";
  {
    string q = "select (select nspname from pg_namespace where oid = p.pronamespace), "
               "p.oid, p.prorettype, p.proname from pg_proc p "
               "where p.prorettype::regtype::text not in "
               "('event_trigger', 'trigger', 'opaque', 'internal') "
               "and not p.proretset and " + procedure_is_window;
    load_extra_routine_catalog(w, q, oid2type, window_functions);
    vector<routine> kept;
    for (auto &proc : window_functions)
      if (usable(proc))
        kept.push_back(proc);
    window_functions.swap(kept);
  }
  cerr << "done." << endl;

  cerr << "Loading set-returning functions...";
  {
    string kind_filter = version_num < 110000
      ? "not p.proisagg and not p.proiswindow"
      : "p.prokind = 'f'";
    string q = "select (select nspname from pg_namespace where oid = p.pronamespace), "
               "p.oid, p.prorettype, p.proname from pg_proc p "
               "where p.proretset and " + kind_filter + " "
               "and p.proname in ('generate_series', 'json_object_keys', "
               "'jsonb_object_keys', 'string_to_table', 'regexp_split_to_table') "
               "and p.prorettype::regtype::text not in "
               "('event_trigger', 'trigger', 'opaque', 'internal')";
    load_extra_routine_catalog(w, q, oid2type, set_routines);
    vector<routine> kept;
    for (auto &proc : set_routines)
      if (usable(proc))
        kept.push_back(proc);
    set_routines.swap(kept);
  }
  cerr << "done." << endl;

  // Pseudo-type arguments (anyelement, cstring, internal, ...) cannot be
  // emitted with the simple cast(expr as argtype) syntax used by funcall.
  // Keep only signatures with concrete argument and result types.
  {
    auto keep_usable = [&](vector<routine> &list) {
      vector<routine> kept;
      for (auto &proc : list)
        if (usable(proc))
          kept.push_back(proc);
      list.swap(kept);
    };
    keep_usable(routines);
    keep_usable(aggregates);
  }

// Keep the connection open: pre_test refresh, package reload and metadata
  // queries use schema_pqxx::c after construction.  Its destructor closes it.
  generate_indexes();
}

sqltype *schema_pqxx::resolve_type(const std::string &oracle_type)
{
  std::string canonical = package_meta::canonical_type_name(oracle_type);
  std::string raw;
  for (char ch : oracle_type)
    raw += std::tolower(static_cast<unsigned char>(ch));
  std::vector<std::string> candidates = {canonical, raw};
  if (canonical == "varchar")
    candidates.push_back("varchar2");
  if (canonical == "numeric")
    candidates.push_back("number");
  for (const auto &candidate : candidates) {
    if (sqltype *t = find_type(candidate))
      return t;
  }
  return 0;
}

void schema_pqxx::load_package_members(pqxx::work &w, const std::string &nsp)
{
  pqxx::result check = w.exec("select to_regclass('pg_catalog.pg_package')");
  if (check.empty() || check[0][0].is_null())
    return;

  std::string where;
  if (!nsp.empty())
    where = " and n.nspname = " + w.quote(nsp);

  pqxx::result r = w.exec(
    "select n.nspname, p.pkgname, p.pkgsrc "
    "from pg_catalog.pg_package p "
    "join pg_catalog.pg_namespace n on n.oid = p.pkgnamespace "
    "where p.pkgsrc is not null" + where);

  for (auto row : r) {
    string nspname = row[0].as<string>();
    string pkg = row[1].as<string>();
    if (nspname == "sys" || nspname == "pg_catalog" ||
        nspname == "information_schema")
      continue;

    package_meta::package_spec spec =
      package_meta::parse_source(row[2].as<string>(), pkg, nspname);

    for (auto &m : spec.members) {
      if (!m.parsed)
        continue;

      vector<sqltype *> args;
      bool types_ok = true;
      for (auto &par : m.params) {
        sqltype *t = resolve_type(par.type_name);
        if (!t) { types_ok = false; break; }
        args.push_back(t);
      }

      if (m.is_procedure) {
        if (!types_ok) {
          cerr << "skip package procedure " << pkg << "." << m.name
               << ": unresolved argument type" << endl;
          continue;
        }
        package_proc pp;
        pp.schema = nspname;
        pp.package = pkg;
        pp.name = m.name;
        pp.argtypes = args;
        package_procedures.push_back(pp);
      } else {
        sqltype *rt = resolve_type(m.restype);
        if (!rt || !types_ok) {
          cerr << "skip package function " << pkg << "." << m.name
               << ": unresolved result or argument type" << endl;
          continue;
        }
        // Routine::ident() emits schema + "." + name, so keep the package
        // namespace in `schema` to produce schema.package.member.
        routine proc(nspname + "." + pkg,
                     nspname + "." + pkg + ":" + m.name, rt, m.name);
        proc.argtypes = args;
        register_routine(proc);
      }
    }
  }
}

void schema_pqxx::load_test_tables(pqxx::work &w, const std::string &nsp)
{
  pqxx::result r = w.exec(
    "select table_name, is_insertable_into, table_type "
    "from information_schema.tables where table_schema = " +
    w.quote(nsp));

  size_t first_new = tables.size();
  for (auto row : r) {
    string name = row[0].as<string>();
    bool exists = false;
    for (const auto &t : tables)
      if (t.schema == nsp && t.name == name) {
        exists = true;
        break;
      }
    if (exists)
      continue;
    string insertable = row[1].as<string>();
    string table_type = row[2].as<string>();
    tables.push_back(table(name, nsp, insertable == "YES",
                           table_type == "BASE TABLE"));
  }

  for (size_t ti = first_new; ti < tables.size(); ++ti) {
    table &t = tables[ti];
    string q = "select attname, atttypid, coalesce(attnotnull, false), "
               "coalesce(atthasdef or attidentity <> '' or attgenerated <> '', false) "
               "from pg_attribute join pg_class c on (c.oid = attrelid) "
               "join pg_namespace n on n.oid = relnamespace "
               "where not attisdropped "
               "and attname not in ('xmin','xmax','ctid','cmin','cmax','tableoid','oid') "
               "and not exists (select 1 from pg_type ct "
               "join pg_attribute ca on ca.attrelid = ct.typrelid and not ca.attisdropped "
               "join pg_type cat on cat.oid = ca.atttypid "
               "where cat.typtype = 'p' and (ct.oid = pg_attribute.atttypid "
               "or ct.oid = (select t2.typelem from pg_type t2 where t2.oid = pg_attribute.atttypid))) "
               "and relname = " + w.quote(t.name) +
               " and nspname = " + w.quote(nsp);
    for (auto row : w.exec(q)) {
      sqltype *coltype = oid2type[row[1].as<OID>()];
      if (!coltype || coltype->pseudo)
        continue;
      column c(row[0].as<string>(), coltype);
      c.not_null = row[2].as<bool>();
      c.has_default = row[3].as<bool>();
      t.columns().push_back(c);
    }

    q = "select distinct a.attname from pg_constraint con "
        "cross join lateral unnest(con.conkey) as k(attnum) "
        "join pg_attribute a on a.attrelid = con.conrelid and a.attnum = k.attnum "
        "where con.contype = 'f' and con.conrelid = ("
        "select oid from pg_class where relname = " + w.quote(t.name) +
        " and relnamespace = (select oid from pg_namespace where nspname = " +
        w.quote(nsp) + "))";
    for (auto row : w.exec(q)) {
      string fkcol = row[0].as<string>();
      for (auto &c : t.columns())
        if (c.name == fkcol)
          c.is_foreign_key = true;
    }

    q = "select c.conname, a.attname from pg_constraint c "
        "cross join lateral unnest(c.conkey) with ordinality as k(attnum, ord) "
        "join pg_attribute a on a.attrelid = c.conrelid and a.attnum = k.attnum "
        "where c.contype in ('p', 'u') and c.conrelid = ("
        "select oid from pg_class where relname = " + w.quote(t.name) +
        " and relnamespace = (select oid from pg_namespace where nspname = " +
        w.quote(nsp) + ")) order by c.conname, k.ord";
    string previous;
    for (auto row : w.exec(q)) {
      string cname = row[0].as<string>();
      if (cname != previous) {
        t.unique_keys.push_back({});
        previous = cname;
      }
      t.unique_keys.back().push_back(row[1].as<string>());
    }
  }
}

void schema_pqxx::reload_test_schema(const std::string &nsp)
{
  if (nsp.empty())
    return;
  pqxx::work w(c);

  pqxx::result r = w.exec(
    "select n.nspname, p.proname, p.prorettype, p.oid "
    "from pg_proc p "
    "join pg_namespace n on n.oid = p.pronamespace "
    "where n.nspname = " + w.quote(nsp) + " and p.prokind = 'f'");
  for (auto row : r) {
    OID oid = row[3].as<OID>();
    sqltype *rt = oid2type[row[2].as<OID>()];
    if (!rt || rt->pseudo)
      continue;
    routine proc(row[0].as<string>(), row[3].as<string>(), rt,
                 row[1].as<string>());
    pqxx::result args = w.exec(
      "select unnest(proargtypes) from pg_proc where oid = " +
      w.quote(proc.specific_name));
    for (auto a : args) {
      sqltype *t = oid2type[a[0].as<OID>()];
      if (t)
        proc.argtypes.push_back(t);
    }
    register_routine(proc);
  }

  load_package_members(w, nsp);
  load_test_tables(w, nsp);

  // register_routine()/tables growth invalidates pointers stored in the
  // catalog indexes.  Rebuild all indexes after a pre_test refresh.
  routines_returning_type.clear();
  aggregates_returning_type.clear();
  parameterless_routines_returning_type.clear();
  tables_with_columns_of_type.clear();
  operators_returning_type.clear();
  concrete_type.clear();
  base_tables.clear();
  generate_indexes();
}

static void load_extra_routine_catalog(pqxx::work &w, const string &query,
                                       map<OID, pg_type*> &oid2type,
                                       vector<routine> &target)
{
  pqxx::result r = w.exec(query);
  for (auto row : r) {
    routine proc(row[0].as<string>(), row[1].as<string>(),
                 oid2type[row[2].as<long>()], row[3].as<string>());
    if (!proc.restype || proc.restype->pseudo)
      continue;
    target.push_back(proc);
  }
  for (auto &proc : target) {
    string q("select unnest(proargtypes) from pg_proc where oid = ");
    q += w.quote(proc.specific_name);
    pqxx::result args = w.exec(q);
    for (auto row : args) {
      sqltype *t = oid2type[row[0].as<OID>()];
      if (!t)
        break;
      proc.argtypes.push_back(t);
    }
  }
}

extern "C" {
    void dut_libpq_notice_rx(void *arg, const PGresult *res);
}

void dut_libpq_notice_rx(void *arg, const PGresult *res)
{
    (void) arg;
    (void) res;
}

void dut_libpq::connect(std::string &conninfo)
{
    if (conn) {
	PQfinish(conn);
    }
    conn = PQconnectdb(conninfo.c_str());
    if (PQstatus(conn) != CONNECTION_OK)
    {
	char *errmsg = PQerrorMessage(conn);
	std::string message = (errmsg && *errmsg) ? errmsg : "connection failed";
	PQfinish(conn);
	conn = 0;
	throw dut::broken(message, "08001");
    }

    command("set statement_timeout to '10s'");
    command("set client_min_messages to 'ERROR';");
    command("set application_name to '" PACKAGE "::dut';");

    PQsetNoticeReceiver(conn, dut_libpq_notice_rx, (void *) 0);
}

dut_libpq::dut_libpq(std::string conninfo)
    : conninfo_(conninfo)
{
    connect(conninfo);
}

void dut_libpq::set_statement_timeout_ms(long ms)
{
    if (ms <= 0)
	return;
    command("set statement_timeout to '" + std::to_string(ms) + "ms'");
}

void dut_libpq::command(const std::string &stmt, long *rows,
                        dut_exec_result *capture)
{
    if (!conn)
	connect(conninfo_);
    PGresult *res = PQexec(conn, stmt.c_str());

    switch (PQresultStatus(res)) {

    case PGRES_FATAL_ERROR:
    default:
    {
	const char *errmsg = PQresultErrorMessage(res);
	if (!errmsg || !strlen(errmsg))
	     errmsg = PQerrorMessage(conn);

	const char *sqlstate = PQresultErrorField(res, PG_DIAG_SQLSTATE);
	if (!sqlstate || !strlen(sqlstate))
	     sqlstate =  (CONNECTION_OK != PQstatus(conn)) ? "08000" : "?????";
	
	std::string error_string(errmsg);
	std::string sqlstate_string(sqlstate);
	PQclear(res);

	if (CONNECTION_OK != PQstatus(conn)) {
            PQfinish(conn);
	    conn = 0;
	    throw dut::broken(error_string, sqlstate_string);
	}
	if (sqlstate_string == "57014" ||
	    regex_match(error_string, e_timeout))
	    throw dut::timeout(error_string, sqlstate_string);
	if (sqlstate_string == "42601")
	     throw dut::syntax(error_string, sqlstate_string);
	else
	     throw dut::failure(error_string, sqlstate_string);
    }

    case PGRES_COPY_OUT:
    {
	// COPY ... TO STDOUT returns COPY_OUT; consume the stream and the
	// trailing result so the connection stays usable for ROLLBACK.
	PQclear(res);
	char *buf = 0;
	int copy_ret = 0;
	long copied = 0;
	while ((copy_ret = PQgetCopyData(conn, &buf, 0)) > 0) {
	    ++copied;
	    PQfreemem(buf);
	}

	std::string error_string;
	std::string sqlstate_string;
	if (copy_ret == -2)
	    error_string = PQerrorMessage(conn);

	PGresult *end = 0;
	while ((end = PQgetResult(conn)) != 0) {
	    ExecStatusType st = PQresultStatus(end);
	    if (st != PGRES_COMMAND_OK && st != PGRES_TUPLES_OK) {
		const char *sqlstate =
		    PQresultErrorField(end, PG_DIAG_SQLSTATE);
		if (sqlstate && strlen(sqlstate))
		    sqlstate_string = sqlstate;
		if (error_string.empty()) {
		    const char *errmsg = PQresultErrorMessage(end);
		    if (!errmsg || !strlen(errmsg))
			errmsg = PQerrorMessage(conn);
		    error_string = errmsg;
		}
	    }
	    PQclear(end);
	}
	if (!error_string.empty()) {
	    if (sqlstate_string.empty())
		sqlstate_string = (CONNECTION_OK != PQstatus(conn))
		    ? "08000" : "?????";
	    if (CONNECTION_OK != PQstatus(conn)) {
		PQfinish(conn);
		conn = 0;
		throw dut::broken(error_string, sqlstate_string);
	    }
	    if (sqlstate_string == "57014" ||
		regex_match(error_string, e_timeout))
		throw dut::timeout(error_string, sqlstate_string);
	    if (sqlstate_string == "42601")
		throw dut::syntax(error_string, sqlstate_string);
	    throw dut::failure(error_string, sqlstate_string);
	}
	if (rows)
	    *rows = copied;
	return;
    }

    case PGRES_NONFATAL_ERROR:
    case PGRES_TUPLES_OK:
    case PGRES_SINGLE_TUPLE:
    case PGRES_COMMAND_OK:
	if (PQresultStatus(res) == PGRES_TUPLES_OK ||
	    PQresultStatus(res) == PGRES_SINGLE_TUPLE) {
	    if (capture)
		capture_result(res, *capture);
	    if (rows)
		*rows = PQntuples(res);
	} else {
	    if (rows) {
		const char *tuples = PQcmdTuples(res);
		*rows = (tuples && *tuples) ? strtol(tuples, 0, 10) : 0;
	    }
	}
	PQclear(res);
	return;
    }
}

static bool libpq_autocommit_statement(const std::string &stmt,
                                       bool autocommit_hint)
{
    if (autocommit_hint)
	return true;
    // Legacy safety net for drivers/callers that do not pass metadata.
    // VACUUM, ALTER SYSTEM, CREATE/DROP DATABASE and DROP TABLESPACE are
    // forbidden inside a transaction block and are safe on the disposable
    // test DB; CREATE DATABASE is emitted as a create/drop pair.
    return stmt.compare(0, 7, "vacuum ") == 0 ||
           stmt.compare(0, 13, "alter system ") == 0 ||
           stmt.compare(0, 14, "drop database ") == 0 ||
           stmt.compare(0, 16, "drop tablespace ") == 0 ||
           stmt.compare(0, 16, "create database ") == 0;
}

dut_exec_result dut_libpq::execute(const std::string &stmt,
                                   bool autocommit_hint)
{
    dut_exec_result out;
    auto start = std::chrono::steady_clock::now();
    try {
	if (libpq_autocommit_statement(stmt, autocommit_hint)) {
	    if (stmt.compare(0, 16, "create database ") == 0) {
		size_t sep = stmt.find("; drop database ");
		if (sep != std::string::npos) {
		    command(stmt.substr(0, sep));
		    command(stmt.substr(sep + 2), &out.rows, &out);
		} else {
		    command(stmt, &out.rows, &out);
		}
	    } else {
		command(stmt, &out.rows, &out);
	    }
	} else {
	    command("ROLLBACK;");
	    command("BEGIN;");
	    command(stmt, &out.rows, &out);
	    command("ROLLBACK;");
	}
    } catch (const dut::failure &e) {
	out.ok = false;
	out.sqlstate = e.sqlstate;
	out.message = e.what();
	out.broken = dynamic_cast<const dut::broken *>(&e) != 0;
	out.timeout = dynamic_cast<const dut::timeout *>(&e) != 0 ||
		      out.sqlstate == "57014";
	if (!out.broken) {
	    try {
		command("ROLLBACK;");
	    } catch (const dut::failure &) {
		/* next execute() reconnects if the session died */
	    }
	}
    } catch (const std::exception &e) {
	out.ok = false;
	out.message = e.what();
    }
    out.elapsed_ms = std::chrono::duration<double, std::milli>(
	std::chrono::steady_clock::now() - start).count();
    return out;
}

void dut_libpq::test(const std::string &stmt)
{
    dut_exec_result r = execute(stmt, false);
    if (r.ok)
	return;
    if (r.broken)
	throw dut::broken(r.message, r.sqlstate);
    if (r.timeout)
	throw dut::timeout(r.message, r.sqlstate);
    if (r.sqlstate == "42601")
	throw dut::syntax(r.message, r.sqlstate);
    throw dut::failure(r.message, r.sqlstate);
}
