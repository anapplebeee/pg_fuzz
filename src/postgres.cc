#include "postgres.hh"
#include "config.h"
#include "package_meta.hh"
#include "server_version.hh"
#include "skip_filter.hh"
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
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
        if (c < 2)
          out.first_cells.push_back({is_null, value});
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

// Parse PostgreSQL array output such as "{1,2}" into integers.  Used by
// openGauss-compatible catalog queries that cannot use WITH ORDINALITY.
std::vector<int> parse_int_array(const std::string &text)
{
  std::vector<int> out;
  size_t i = 0;
  while (i < text.size()) {
    if (text[i] == '-' || std::isdigit(static_cast<unsigned char>(text[i]))) {
      bool neg = text[i] == '-';
      if (neg)
        ++i;
      int value = 0;
      bool any = false;
      while (i < text.size() &&
             std::isdigit(static_cast<unsigned char>(text[i]))) {
        value = value * 10 + (text[i] - '0');
        any = true;
        ++i;
      }
      if (any)
        out.push_back(neg ? -value : value);
    } else {
      ++i;
    }
  }
  return out;
}

void load_table_fk_and_unique_keys(pqxx::work &w, const meta_generator *gen,
                                   table &t)
{
  std::string conrelid =
      "(select oid from pg_class where relname = " + w.quote(t.name) +
      " and relnamespace = (select oid from pg_namespace where nspname = " +
      w.quote(t.schema) + "))";

  // Mark foreign-key columns so INSERT/UPDATE can avoid generating values
  // that violate referential integrity (for nullable FK columns use NULL).
  std::string q;
  if (gen && gen->supports_lateral_unnest()) {
    q = "select distinct a.attname from pg_constraint con "
        "cross join lateral unnest(con.conkey) as k(attnum) "
        "join pg_attribute a on a.attrelid = con.conrelid and a.attnum = k.attnum "
        "where con.contype = 'f' and con.conrelid = " + conrelid +
        " order by a.attname";
  } else {
    // openGauss 9.2-based builds lack LATERAL; `attnum = ANY(conkey)`
    // preserves the same FK-column semantics without a lateral scan.
    q = "select distinct a.attname from pg_constraint con "
        "join pg_attribute a on a.attrelid = con.conrelid "
        "and a.attnum = any(con.conkey) "
        "where con.contype = 'f' and con.conrelid = " + conrelid +
        " order by a.attname";
  }
  for (auto row : w.exec(q)) {
    string fkcol = row[0].as<string>();
    for (auto &c : t.columns())
      if (c.name == fkcol)
        c.is_foreign_key = true;
  }

  if (gen && gen->supports_lateral_unnest()) {
    q = "select c.conname, a.attname from pg_constraint c "
        "cross join lateral unnest(c.conkey) with ordinality as k(attnum, ord) "
        "join pg_attribute a on a.attrelid = c.conrelid and a.attnum = k.attnum "
        "where c.contype in ('p', 'u') and c.conrelid = " + conrelid +
        " order by c.conname, k.ord";
    string previous;
    for (auto row : w.exec(q)) {
      string name = row[0].as<string>();
      if (name != previous) {
        t.unique_keys.push_back({});
        previous = name;
      }
      t.unique_keys.back().push_back(row[1].as<string>());
    }
    return;
  }

  // Without LATERAL/WITH ORDINALITY, expand conkey membership in the join
  // and restore each constraint's key order from its conkey array.
  q = "select c.conname, c.conkey::text, a.attname, a.attnum "
      "from pg_constraint c "
      "join pg_attribute a on a.attrelid = c.conrelid "
      "and a.attnum = any(c.conkey) "
      "where c.contype in ('p', 'u') and c.conrelid = " + conrelid +
      " order by c.conname, a.attnum";
  struct unique_key_group {
    std::string conkey;
    std::map<int, std::string> names;
  };
  std::map<std::string, unique_key_group> groups;
  for (auto row : w.exec(q)) {
    std::string cname = row[0].as<string>();
    auto &g = groups[cname];
    g.conkey = row[1].as<string>();
    g.names[row[3].as<int>()] = row[2].as<string>();
  }
  for (const auto &entry : groups) {
    std::vector<std::string> cols;
    for (int attnum : parse_int_array(entry.second.conkey)) {
      auto it = entry.second.names.find(attnum);
      if (it != entry.second.names.end())
        cols.push_back(it->second);
    }
    if (!cols.empty())
      t.unique_keys.push_back(cols);
  }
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
    // Unknown typtype from a PostgreSQL-fork catalog: only identical types
    // are known to be compatible instead of throwing during index generation.
    return this == t;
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

static void prune_skipped_routines(schema &sc)
{
  const skip_filter::list *skip = skip_filter::active();
  if (!skip || skip->empty())
    return;
  for (auto &t : sc.builtin.targets) {
    if (t.targetable && skip->matches_target(t)) {
      t.targetable = false;
      t.filter_reason = "skip_list";
    }
  }
  auto filter_routines = [&](vector<routine> &list,
                             builtin_catalog::kind fixed_kind,
                             bool split_package) {
    list.erase(std::remove_if(list.begin(), list.end(),
                              [&](const routine &r) {
      std::string ns = r.schema;
      std::string pkg;
      if (split_package) {
        size_t dot = r.schema.find('.');
        if (dot != std::string::npos) {
          ns = r.schema.substr(0, dot);
          pkg = r.schema.substr(dot + 1);
        }
      }
      vector<string> args;
      args.reserve(r.argtypes.size());
      for (auto *at : r.argtypes)
        args.push_back(at ? at->name : std::string());
      builtin_catalog::kind k =
          (!pkg.empty()) ? builtin_catalog::kind::package_function
                         : fixed_kind;
      return skip->matches_callable(k, ns, pkg, r.name, args);
    }), list.end());
  };
  filter_routines(sc.routines, builtin_catalog::kind::scalar, true);
  filter_routines(sc.aggregates, builtin_catalog::kind::aggregate, false);
  filter_routines(sc.window_functions,
                  builtin_catalog::kind::window_function, false);
  filter_routines(sc.set_routines,
                  builtin_catalog::kind::set_returning, false);
  sc.package_procedures.erase(
      std::remove_if(sc.package_procedures.begin(),
                     sc.package_procedures.end(),
                     [&](const package_proc &pp) {
    vector<string> args;
    args.reserve(pp.argtypes.size());
    for (auto *at : pp.argtypes)
      args.push_back(at ? at->name : std::string());
    return skip->matches_callable(builtin_catalog::kind::package_procedure,
                                  pp.schema, pp.package, pp.name, args);
  }), sc.package_procedures.end());
  sc.standalone_procedures.erase(
      std::remove_if(sc.standalone_procedures.begin(),
                     sc.standalone_procedures.end(),
                     [&](const package_proc &pp) {
    vector<string> args;
    args.reserve(pp.argtypes.size());
    for (auto *at : pp.argtypes)
      args.push_back(at ? at->name : std::string());
    return skip->matches_callable(builtin_catalog::kind::standalone_procedure,
                                  pp.schema, "", pp.name, args);
  }), sc.standalone_procedures.end());
}

void schema_pqxx::load_type_value_metadata(pqxx::work &w)
{
  type_specs.clear();
  map<OID, type_value::spec> by_oid;
  map<OID, OID> domain_base;
  map<OID, string> raw_base;

  try {
    pqxx::result r = w.exec(
      "select oid, typname, typtype::text, typbasetype "
      "from pg_catalog.pg_type");
    for (auto row : r) {
      OID oid = row[0].as<OID>();
      auto type_it = oid2type.find(oid);
      if (type_it == oid2type.end() || !type_it->second)
        continue;
      pg_type *t = type_it->second;
      if (t->pseudo)
        continue;
      string base = schema::base_type_name(t->name);
      raw_base[oid] = base;
      char typtype = row[2].as<string>().empty() ? '\0'
                                                  : row[2].as<string>()[0];
      OID basetype = row[3].as<OID>();
      if (typtype == 'd' && basetype != 0) {
        domain_base[oid] = basetype;
        continue;
      }
      type_value::spec sp;
      if (type_value::builtin_spec(base, sp)) {
        by_oid[oid] = sp;
      }
    }

    // Resolve domains (including domains over domains) from their base type.
    for (int pass = 0; pass < 8 && !domain_base.empty(); ++pass) {
      bool progress = false;
      for (auto it = domain_base.begin(); it != domain_base.end();) {
        auto base_it = by_oid.find(it->second);
        if (base_it == by_oid.end()) {
          ++it;
          continue;
        }
        type_value::spec sp = base_it->second;
        sp.base = raw_base[it->first];
        by_oid[it->first] = sp;
        it = domain_base.erase(it);
        progress = true;
      }
      if (!progress)
        break;
    }
  } catch (const std::exception &) {
    // Some reduced catalog views may not expose all pg_type columns; fall
    // back to the expression-level builtin_spec lookup.
  }

  // Enum labels are part of the value domain: sampling must draw from the
  // live label set instead of generating arbitrary strings.
  map<OID, vector<string> > enum_labels;
  try {
    pqxx::result er = w.exec(
      "select enumtypid, enumlabel from pg_catalog.pg_enum "
      "order by enumtypid, enumsortorder");
    for (auto row : er)
      enum_labels[row[0].as<OID>()].push_back(row[1].as<string>());
  } catch (const std::exception &) {
  }

  for (auto &entry : enum_labels) {
    auto type_it = oid2type.find(entry.first);
    if (type_it == oid2type.end() || !type_it->second)
      continue;
    string base = raw_base[entry.first];
    if (base.empty())
      base = schema::base_type_name(type_it->second->name);
    type_value::spec sp;
    sp.kind = type_value::family::enumeration;
    sp.base = base;
    sp.labels = entry.second;
    by_oid[entry.first] = sp;
  }

  for (auto &entry : by_oid) {
    auto raw_it = raw_base.find(entry.first);
    string raw = raw_it != raw_base.end() ? raw_it->second : entry.second.base;
    type_specs[entry.second.base] = entry.second;
    type_specs[raw] = entry.second;
    type_specs[type_value::canonical_name(raw)] = entry.second;
  }
}

void schema_pqxx::load_cast_catalog(pqxx::work &w)
{
  catalog_casts.clear();
  cast_catalog_loaded = false;
  try {
    pqxx::result r = w.exec(
      "select castsource, casttarget from pg_catalog.pg_cast "
      "where castsource <> casttarget");
    for (auto row : r) {
      auto from = oid2type.find(row[0].as<OID>());
      auto to = oid2type.find(row[1].as<OID>());
      if (from != oid2type.end() && to != oid2type.end() &&
          from->second && to->second)
        catalog_casts.insert(std::make_pair(from->second, to->second));
    }
    cast_catalog_loaded = true;
  } catch (const std::exception &) {
    // Backends without pg_cast keep the dialect family fallback.
  }
}

void schema_pqxx::load_catalog_names(pqxx::work &w)
{
  auto load_list = [&](const string &query, vector<string> &out) {
    out.clear();
    try {
      pqxx::result r = w.exec(query);
      for (auto row : r) {
        string name = row[0].as<string>();
        if (!name.empty() &&
            std::find(out.begin(), out.end(), name) == out.end())
          out.push_back(name);
      }
    } catch (const std::exception &) {
    }
  };

  load_list(
    "select nspname from pg_catalog.pg_namespace "
    "where nspname !~ '^pg_toast' and nspname !~ '^pg_temp_' "
    "order by nspname", catalog_schemas);
  load_list(
    "select datname from pg_catalog.pg_database "
    "where not datistemplate order by datname", catalog_databases);
  load_list(
    "select spcname from pg_catalog.pg_tablespace "
    "where spcname !~ '^pg_temp' order by spcname", catalog_tablespaces);
  load_list(
    "select rolname from pg_catalog.pg_roles order by rolname",
    catalog_roles);
}

schema_pqxx::schema_pqxx(std::string &conninfo, bool no_catalog,
                         const std::string &generator_override) : c(conninfo)
{
  c.set_variable("application_name", "'" PACKAGE "::schema'");

  pqxx::work w(c);
  pqxx::result r = w.exec("select version()");
  version = r[0][0].as<string>();
  server_version_info parsed_version;
  if (!parse_server_version(version, parsed_version)) {
    // openGauss allows --with-gs-version to customize version() so the
    // vendor token can be absent; fall back to opengauss_version() when the
    // function exists (PostgreSQL/IvorySQL reject it and stay unaffected).
    try {
      pqxx::result ov = w.exec("select opengauss_version()");
      if (!ov.empty()) {
        server_version_info og;
        if (parse_opengauss_version(ov[0][0].as<string>(), og)) {
          og.raw = version;
          parsed_version = og;
        }
      }
    } catch (const std::exception &) {
    }
  }
  if (!parsed_version.valid())
    throw runtime_error("cannot parse server version from select version(): " +
                        version);
  version_num = parsed_version.version_num;

  const bool open_gauss_server = parsed_version.has_opengauss();
  generator_kind selected_kind = generator_kind::pg;
  if (open_gauss_server)
    selected_kind = generator_kind::opengauss;
  string mode;
  if (open_gauss_server) {
    // openGauss is PostgreSQL 9.2 based and lacks current_setting(text,bool).
    try {
      pqxx::result mr = w.exec(
          "select current_setting('sql_compatibility')");
      if (!mr.empty())
        mode = mr[0][0].as<string>();
    } catch (const std::exception &) {
    }
    try {
      pqxx::result rr = w.exec("select pg_is_in_recovery()");
      if (!rr.empty()) {
        string recovery = rr[0][0].as<string>();
        in_recovery =
            (recovery == "t" || recovery == "true" || recovery == "1");
      }
    } catch (const std::exception &) {
    }
  } else {
    r = w.exec("select coalesce(current_setting('ivorysql.compatible_mode', true), ''), "
               "pg_is_in_recovery()");
    if (!r.empty()) {
      mode = r[0][0].as<string>();
      string recovery = r[0][1].as<string>();
      in_recovery = (recovery == "t" || recovery == "true" || recovery == "1");
    }
    if (mode == "oracle")
      selected_kind = generator_kind::ivorysql_oracle;
  }
  if (!generator_override.empty()) {
    if (!parse_generator_kind(generator_override, selected_kind))
      throw runtime_error("unknown generator: " + generator_override);
  }
  generator = make_generator(selected_kind, parsed_version);
  cerr << "Generator: " << generator->version_tag() << endl;

  // address the schema change in postgresql 11 that replaced proisagg and proiswindow with prokind
  string procedure_is_aggregate = version_num < 110000 ? "proisagg" : "prokind = 'a'";
  string procedure_is_window = version_num < 110000 ? "proiswindow" : "prokind = 'w'";

  cerr << "Loading types...";

  r = w.exec(generator->type_load_query() + " order by oid");
  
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

    bool excluded_type = generator->exclude_catalog_type(name);
    pg_type *t = new pg_type(name,oid,typdelim[0],typrelid, typelem, typarray, typtype[0]);
    oid2type[oid] = t;
    if (excluded_type) {
      t->pseudo = true;
    } else {
      name2type[name] = t;
      types.push_back(t);
    }
  }

  booltype = find_type("bool");
  inttype = find_type("int4");

  internaltype = find_type("internal");
  arraytype = find_type("anyarray");

  load_type_value_metadata(w);
  load_cast_catalog(w);
  load_catalog_names(w);

  cerr << "done." << endl;

  cerr << "Loading tables...";
  r = w.exec("select table_name, "
		    "table_schema, "
	            "is_insertable_into, "
	            "table_type "
	     "from information_schema.tables "
	     "where table_name <> 'pg_shmem_allocations_numa' "
	     "order by table_schema, table_name");
	     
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
	if (generator->exclude_system_schema_table(schema))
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

  const char *has_default_expr =
      generator->supports_attgenerated_column()
          ? "coalesce(atthasdef or attidentity <> '' or attgenerated <> '', false)"
          : "coalesce(atthasdef or attidentity <> '', false)";
  for (auto t = tables.begin(); t != tables.end(); ++t) {
    string q("select attname, atttypid, coalesce(attnotnull, false), ");
    q += has_default_expr;
    q += ", "
	     "coalesce(pg_catalog.format_type(atttypid, atttypmod), '') "
	     "from pg_attribute join pg_class c on( c.oid = attrelid ) "
	     "join pg_namespace n on n.oid = relnamespace "
	     "where not attisdropped and attnum > 0 "
	     "and attname not in "
	     "('xmin', 'xmax', 'ctid', 'cmin', 'cmax', 'tableoid', 'oid') "
	     // Composite columns (or arrays of composites) whose row type has
	     // pseudo-typed attributes cannot be projected in views or DML.
	     "and not exists (select 1 from pg_type ct "
	     "join pg_attribute ca on ca.attrelid = ct.typrelid and not ca.attisdropped "
	     "join pg_type cat on cat.oid = ca.atttypid "
	     "where cat.typtype = 'p' and (ct.oid = pg_attribute.atttypid "
	     "or ct.oid = (select t2.typelem from pg_type t2 where t2.oid = pg_attribute.atttypid))) ";
    q += " and relname = " + w.quote(t->name);
    q += " and nspname = " + w.quote(t->schema);
    q += " order by attnum";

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
      c.type_decl = row[4].as<string>();
      t->columns().push_back(c);
    }

    // Mark foreign-key columns and load unique/primary key column order.
    load_table_fk_and_unique_keys(w, generator.get(), *t);

    q = "select conname from pg_class t "
      "join pg_constraint c on (t.oid = c.conrelid) "
      "where contype in ('u', 'p') ";
    q += " and relnamespace = (select oid from pg_namespace where nspname = " + w.quote(t->schema) + ")";
    q += " and relname = " + w.quote(t->name) + " order by conname";
    for (auto row : w.exec(q)) {
      t->constraints.push_back(row[0].as<string>());
    }
  }

  string fk_q = "select n.nspname, c.relname from pg_constraint con "
      "join pg_class c on c.oid = con.confrelid "
      "join pg_namespace n on n.oid = c.relnamespace "
      "where con.contype = 'f' order by 1, 2";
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
                    "where 0 not in (oprresult, oprright, oprleft) "
                    "order by oprname, oprleft, oprright, oprresult");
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
	     "'pg_stat_file', 'pg_describe_object', 'pg_identify_object', "
	     "'pg_identify_object_as_address', 'xpath', 'xpath_exists', "
	     "'xmlexists', 'bpchar', 'pg_xact_commit_timestamp', "
	     "'pg_xact_commit_timestamp_origin', 'pg_collation_actual_version') "
	     "and not (proname = 'random' and pg_get_function_identity_arguments(oid) <> '') "
	     "and proname !~ '^pg_ls_' "
	     "and proname !~ 'wal_replay' "
	     "and proname !~ '^binary_upgrade_' "
	     "and proname !~ '^ri_fkey_' "
	     "and proname !~ '^(get_byte|set_byte|get_bit|set_bit)$' "
		     "and proname !~ '^has_.*_privilege$' "
		     "and proname !~ 'equalimage' "
	     "and proname !~ '^(extract|date_part|date_trunc|timezone)$' "
		     "and proname !~ '^pg_tablespace_(size|location)$' "
		     "and proname !~ '^(lo_.*|loread|lowrite)$' "
		     "and proname !~ '^(int2|int4|int8)$' "
		     "and proname !~ '^(to_char|to_date|to_timestamp|to_number|to_binary_float|to_binary_double)$' "
		     "and not (proretset or " + procedure_is_aggregate + " or " + procedure_is_window + ") ";
  routines_q += generator->routine_filter_sql();
  routines_q += " order by 2";
  r = w.exec(routines_q);

  for (auto row : r) {
    auto rt = oid2type.find(row[2].as<OID>());
    if (rt == oid2type.end() || !rt->second || rt->second->pseudo)
      continue;
    routine proc(row[0].as<string>(),
		 row[1].as<string>(),
		 rt->second,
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
    bool params_ok = true;
    vector<sqltype *> args;
    for (auto row : r) {
      auto at = oid2type.find(row[0].as<OID>());
      if (at == oid2type.end() || !at->second) {
	params_ok = false;
	break;
      }
      args.push_back(at->second);
    }
    if (params_ok)
      proc.argtypes = std::move(args);
    else
      proc.restype = nullptr;
  }
  cerr << "done." << endl;

  // Oracle mode: package specification members are kept in pg_package, not
  // pg_proc.  Skip silently when the catalog is absent (PostgreSQL 16 /
  // IvorySQL PG mode) or the generator is not Oracle mode.
  if (generator->oracle_mode()) {
    pqxx::result pkg_check = w.exec(
      "select c.oid from pg_catalog.pg_class c "
      "join pg_catalog.pg_namespace n on n.oid = c.relnamespace "
      "where n.nspname = 'pg_catalog' and c.relname = 'pg_package' limit 1");
    bool has_package = !pkg_check.empty();
    if (has_package)
      load_package_members(w, "");
  }
  if (version_num >= 110000)
    load_standalone_procedures(w, "");

  cerr << "Loading aggregates...";
  string aggregate_package_filter = generator->excludes_package_owned_routines()
                                        ? "and not propackage " : "";
  r = w.exec("select (select nspname from pg_namespace where oid = pronamespace), oid, prorettype, proname "
	     "from pg_proc "
	     "where prorettype::regtype::text not in ('event_trigger', 'trigger', 'opaque', 'internal') "
	     "and provariadic = 0 "
	     "and proname not in ('pg_event_trigger_table_rewrite_reason') "
	     "and proname not in ('percentile_cont', 'dense_rank', 'cume_dist', "
	     "'rank', 'test_rank', 'percent_rank', 'percentile_disc', 'mode', 'test_percentile_disc') "
	     "and proname !~ '^ri_fkey_' "
	     "and not (proretset or " + procedure_is_window + ") "
	     + aggregate_package_filter +
	     "and " + procedure_is_aggregate + " order by 2");

  for (auto row : r) {
    auto rt = oid2type.find(row[2].as<OID>());
    if (rt == oid2type.end() || !rt->second || rt->second->pseudo)
      continue;
    routine proc(row[0].as<string>(),
		 row[1].as<string>(),
		 rt->second,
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
    bool params_ok = true;
    vector<sqltype *> args;
    for (auto row : r) {
      auto at = oid2type.find(row[0].as<OID>());
      if (at == oid2type.end() || !at->second) {
	params_ok = false;
	break;
      }
      args.push_back(at->second);
    }
    if (params_ok)
      proc.argtypes = std::move(args);
    else
      proc.restype = nullptr;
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
    string package_filter = generator->excludes_package_owned_routines()
                                ? "not p.propackage and " : "";
    string q = "select (select nspname from pg_namespace where oid = p.pronamespace), "
               "p.oid, p.prorettype, p.proname from pg_proc p "
               "where p.prorettype::regtype::text not in "
               "('event_trigger', 'trigger', 'opaque', 'internal') "
               "and not p.proretset and " + package_filter + procedure_is_window +
               " order by p.oid";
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
    string package_filter = generator->excludes_package_owned_routines()
                                ? "not p.propackage and " : "";
    string q = "select (select nspname from pg_namespace where oid = p.pronamespace), "
               "p.oid, p.prorettype, p.proname from pg_proc p "
               "where p.proretset and " + package_filter + kind_filter + " "
               "and p.proname in ('generate_series', 'json_object_keys', "
               "'jsonb_object_keys', 'string_to_table', 'regexp_split_to_table') "
               "and p.prorettype::regtype::text not in "
               "('event_trigger', 'trigger', 'opaque', 'internal') "
               "order by p.oid";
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

  load_builtin_catalog(w);

// Keep the connection open: pre_test refresh, package reload and metadata
  // queries use schema_pqxx::c after construction.  Its destructor closes it.
  prune_skipped_routines(*this);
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
  pqxx::result check = w.exec(
      "select c.oid from pg_catalog.pg_class c "
      "join pg_catalog.pg_namespace n on n.oid = c.relnamespace "
      "where n.nspname = 'pg_catalog' and c.relname = 'pg_package' limit 1");
  if (check.empty())
    return;

  std::string where;
  if (!nsp.empty()) {
    where = " and n.nspname = " + w.quote(nsp);
    // Package functions are stored in routines with schema "nsp.pkg", while
    // package procedures keep the bare namespace.  Drop the previous copy so
    // repeated catalog reloads replace rather than duplicate members.
    const std::string pkg_prefix = nsp + ".";
    routines.erase(
      std::remove_if(routines.begin(), routines.end(),
                     [&](const routine &r) {
                       return r.schema.compare(0, pkg_prefix.size(),
                                               pkg_prefix) == 0;
                     }),
      routines.end());
    package_procedures.erase(
      std::remove_if(package_procedures.begin(), package_procedures.end(),
                     [&](const package_proc &pp) {
                       return pp.schema == nsp && !pp.package.empty();
                     }),
      package_procedures.end());
  }

  pqxx::result r = w.exec(
    "select n.nspname, p.pkgname, p.pkgsrc "
    "from pg_catalog.pg_package p "
    "join pg_catalog.pg_namespace n on n.oid = p.pkgnamespace "
    "where p.pkgsrc is not null" + where + " order by n.nspname, p.pkgname");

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

void schema_pqxx::load_builtin_catalog(pqxx::work &w)
{
  builtin = builtin_catalog::catalog();

  auto lower = [](std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    return s;
  };
  auto is_builtin_schema = [](const std::string &s) {
    return s == "pg_catalog" || s == "sys";
  };
  auto catalog_arg_type = [&](std::string a) {
      a = lower(a);
      size_t dot = a.rfind('.');
      if (dot != std::string::npos)
        a = a.substr(dot + 1);
      std::string out;
      for (char c : a)
        if (c != '"')
          out += c;
      return out;
    };
  auto routine_key = [&](const std::string &schema,
                         const std::string &name,
                         const std::vector<std::string> &arg_types) {
    std::string key = lower(schema) + "." + lower(name) + "(";
    for (size_t i = 0; i < arg_types.size(); ++i) {
      if (i)
        key += ",";
      key += arg_types[i];
    }
    key += ")";
    return key;
  };

  // Existing generator loaders (routines / aggregates / window_functions /
  // set_routines) encode the current safety and pseudo-type filters.  Use
  // those loaded sets as the targetable whitelist, while the direct catalog
  // query below keeps the full denominator with an explicit filter reason.
  std::unordered_map<std::string, builtin_catalog::kind> loaded_kinds;
  auto index_loaded = [&](const std::vector<routine> &list,
                          builtin_catalog::kind k) {
    for (const auto &r : list) {
      if (!is_builtin_schema(r.schema))
        continue;
      std::vector<std::string> args;
      for (auto *at : r.argtypes)
        args.push_back(at ? catalog_arg_type(at->name) : std::string());
      loaded_kinds[routine_key(r.schema, r.name, args)] = k;
    }
  };
  index_loaded(routines, builtin_catalog::kind::scalar);
  index_loaded(aggregates, builtin_catalog::kind::aggregate);
  index_loaded(window_functions, builtin_catalog::kind::window_function);
  index_loaded(set_routines, builtin_catalog::kind::set_returning);

  auto split_csv = [](const std::string &text) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : text) {
      if (c == ',') {
        out.push_back(cur);
        cur.clear();
      } else {
        cur += c;
      }
    }
    if (!cur.empty() || !out.empty())
      out.push_back(cur);
    return out;
  };
  auto is_pseudo_type = [](const std::string &t) {
    if (t.rfind("any", 0) == 0)
      return true;
    return t == "internal" || t == "cstring" || t == "trigger" ||
           t == "opaque" || t == "record" || t == "event_trigger" ||
           t == "void" || t == "unknown";
  };
  auto pg_unsafe_target = [](const std::string &n) {
    static const std::set<std::string> exact = {
      "set_config", "nextval", "currval", "setval", "lastval",
      "pg_terminate_backend", "pg_cancel_backend", "pg_reload_conf",
      "pg_rotate_logfile", "pg_sleep", "pg_sleep_for", "pg_sleep_until",
      "pg_switch_wal", "pg_switch_xlog", "pg_start_backup",
      "pg_stop_backup", "pg_backup_start", "pg_backup_stop",
      "pg_export_snapshot", "pg_import_snapshot", "pg_notify",
      "pg_replication_origin_advance", "pg_replication_origin_create",
      "pg_replication_origin_drop", "pg_replication_origin_session_setup",
      "pg_replication_origin_session_reset",
      "pg_create_physical_replication_slot",
      "pg_drop_replication_slot", "pg_log_backend_memory_contexts",
      "brin_summarize_new_values", "brin_summarize_range",
      "gin_clean_pending_list", "pg_import_system_collations",
      "pg_promote", "pg_create_restore_point", "pg_stat_force_next_flush"
    };
    if (exact.count(n))
      return true;
    if (n.rfind("lo_", 0) == 0 || n.rfind("dblink", 0) == 0 ||
        n.rfind("pg_advisory", 0) == 0 ||
        n.find("stat_reset") != std::string::npos ||
        n.find("replication_slot") != std::string::npos ||
        n.find("stat_clear_snapshot") != std::string::npos)
      return true;
    return false;
  };
  bool pg_generator_mode = !(generator && generator->oracle_mode());
  string builtin_package_filter =
      (generator && generator->excludes_package_owned_routines())
          ? "  and not p.propackage "
          : "";

  auto col_text = [](const pqxx::field &f) -> std::string {
    return f.is_null() ? std::string() : f.as<std::string>();
  };
  pqxx::result fr = w.exec(
      "select n.nspname, p.oid::text, p.proname, p.prokind::text, "
      "       p.proretset::text, rt.typname::text, "
      + std::string(generator && generator->supports_unnest_with_ordinality()
            ? "(select coalesce(string_agg(t.typname::text, ',' order by a.ord), '') "
              "   from unnest(p.proargtypes::oid[]) with ordinality as a(oid, ord) "
              "   join pg_type t on t.oid = a.oid), "
            : "p.proargtypes::text, ") +
      "       coalesce(ag.aggkind::text, ''), p.provolatile::text "
      "from pg_proc p "
      "join pg_namespace n on n.oid = p.pronamespace "
      "join pg_type rt on rt.oid = p.prorettype "
      "left join pg_aggregate ag on ag.aggfnoid = p.oid "
      "where n.nspname in ('pg_catalog', 'sys') "
      "  and p.prokind in ('f', 'a', 'w') "
      + builtin_package_filter +
      "  order by n.nspname, p.proname, p.oid");
  for (auto row : fr) {
    builtin_catalog::target t;
    std::string schema = lower(col_text(row[0]));
    std::string name = lower(col_text(row[2]));
    std::string prokind = col_text(row[3]);
    bool proretset = (col_text(row[4]) == "t" ||
                      col_text(row[4]) == "true");
    std::string restype = package_meta::canonical_type_name(
        col_text(row[5]));
    std::vector<std::string> args;
    if (generator && generator->supports_unnest_with_ordinality()) {
      args = split_csv(col_text(row[6]));
    } else {
      // openGauss's oidvector::text is space-separated ("23 25" or "{}").
      std::istringstream arg_stream(col_text(row[6]));
      std::string token;
      while (arg_stream >> token) {
        if (token == "{}")
          continue;
        char *end = nullptr;
        OID type_oid = static_cast<OID>(std::strtoul(token.c_str(), &end, 10));
        if (!end || *end != '\0')
          continue;
        auto type_it = oid2type.find(type_oid);
        if (type_it != oid2type.end() && type_it->second)
          args.push_back(type_it->second->name);
        else
          args.push_back(token);
      }
    }
    for (auto &a : args)
      a = catalog_arg_type(a);
    std::string aggkind = col_text(row[7]);
    t.deterministic = col_text(row[8]) == "i";
    if (prokind == "a")
      t.target_kind = builtin_catalog::kind::aggregate;
    else if (prokind == "w")
      t.target_kind = builtin_catalog::kind::window_function;
    else if (proretset)
      t.target_kind = builtin_catalog::kind::set_returning;
    else
      t.target_kind = builtin_catalog::kind::scalar;
    t.schema = schema;
    t.name = name;
    t.family = pg_generator_mode ? "pg_builtin_function"
                                 : "oracle_builtin_function";
    t.risk_class = (pg_generator_mode && !t.deterministic)
                       ? builtin_catalog::risk::session_state
                       : builtin_catalog::risk::pure;
    t.restype = restype;
    for (const auto &a : args) {
      builtin_catalog::param p;
      p.type_name = a;
      p.direction = "in";
      t.params.push_back(std::move(p));
    }
    t.signature = builtin_catalog::make_signature(name, args);
    t.id = builtin_catalog::make_target_id(t.target_kind, schema, "", name,
                                           t.signature, 1, args);
    t.targetable = true;
    if (is_pseudo_type(restype)) {
      t.targetable = false;
      t.filter_reason = "pseudo_type:" + restype;
    }
    for (const auto &a : args) {
      if (is_pseudo_type(a)) {
        t.targetable = false;
        if (t.filter_reason.empty())
          t.filter_reason = "pseudo_type:" + a;
      }
    }
    if (t.target_kind == builtin_catalog::kind::aggregate &&
        !aggkind.empty() && aggkind != "n") {
      t.targetable = false;
      t.filter_reason = "aggregate_kind:" + aggkind;
    }
    if (t.targetable && pg_generator_mode &&
        schema != "pg_catalog") {
      t.targetable = false;
      t.filter_reason = "non_pg_schema";
    }
    if (t.targetable && pg_generator_mode && pg_unsafe_target(name)) {
      t.targetable = false;
      t.filter_reason = "unsafe_side_effect";
      t.risk_class = builtin_catalog::risk::resource;
    }
    if (t.targetable && name == "xmlvalidate") {
      // PostgreSQL ships this stub as "xmlvalidate is not implemented".
      t.targetable = false;
      t.filter_reason = "unimplemented:pg_stub";
    }
    if (t.targetable && name.find("equalimage") != std::string::npos) {
      // Btree equalimage support functions require an operator-class call
      // context (PG_GET_COLLATION), not a direct SQL invocation.
      t.targetable = false;
      t.filter_reason = "support_context_only";
    }
    if (t.targetable &&
        name.find("pg_xact_commit_timestamp") == 0) {
      // Requires track_commit_timestamp=on at server start.
      t.targetable = false;
      t.filter_reason = "requires_config:track_commit_timestamp";
    }
    if (t.targetable && pg_generator_mode) {
      static const std::set<std::string> context_only = {
        "currtid2", "pg_nextoid", "pg_sequence_last_value",
        "pg_read_file", "pg_read_file_old", "int4_avg_combine"
      };
      if (context_only.count(name) ||
          (name == "interval" && args.size() == 2)) {
        // Needs a concrete relation/index/sequence/file argument or an
        // aggregate combine context, or a valid interval typmod that is not
        // expressible as a plain int4 literal.
        t.targetable = false;
        t.filter_reason = "requires_context";
      }
    }
    if (t.targetable) {
      auto it = loaded_kinds.find(routine_key(schema, name, args));
      if (it == loaded_kinds.end()) {
        t.targetable = false;
        t.filter_reason = "generator_filter";
      } else {
        t.target_kind = it->second;
        t.id = builtin_catalog::make_target_id(t.target_kind, schema, "",
                                               name, t.signature, 1, args);
      }
    }
    builtin.add(t);
  }

  // Built-in package definitions live in sys.pg_package in IvorySQL Oracle
  // mode.  Keep them separate from user package_procedures and routines:
  // package members have OUT/IN OUT parameters and side effects that need the
  // dedicated built-in target generator.
  pqxx::result pkg_check = w.exec(
      "select c.oid from pg_catalog.pg_class c "
      "join pg_catalog.pg_namespace n on n.oid = c.relnamespace "
      "where n.nspname = 'pg_catalog' and c.relname = 'pg_package' limit 1");
  if (!pkg_check.empty()) {
    builtin.has_sys_package_table = true;
    pqxx::result r = w.exec(
        "select n.nspname, p.pkgname, p.pkgsrc "
        "from pg_catalog.pg_package p "
        "join pg_catalog.pg_namespace n on n.oid = p.pkgnamespace "
        "where n.nspname = 'sys' and p.pkgsrc is not null "
        "order by n.nspname, p.pkgname");
    builtin.sys_packages_loaded = true;
    for (auto row : r) {
      string schema = lower(col_text(row[0]));
      string pkg = lower(col_text(row[1]));
      package_meta::package_spec spec =
          package_meta::parse_source(col_text(row[2]), pkg, schema);
      for (const auto &m : spec.members) {
        if (!m.parsed)
          continue;
        builtin_catalog::target t;
        t.target_kind = m.is_procedure
            ? builtin_catalog::kind::package_procedure
            : builtin_catalog::kind::package_function;
        t.schema = schema;
        t.package = pkg;
        t.name = lower(m.name);
        t.overload_index = m.overload_index;
        t.risk_class = builtin_catalog::classify_package_member(pkg, t.name);
        t.family = m.is_procedure ? "oracle_builtin_pkg_proc"
                                  : "oracle_builtin_pkg_func";
        std::vector<std::string> arg_names;
        bool types_ok = true;
        for (const auto &pm : m.params) {
          std::string ct = package_meta::canonical_type_name(pm.type_name);
          if (!builtin_catalog::package_type_supported(ct)) {
            types_ok = false;
            if (t.filter_reason.empty())
              t.filter_reason = "unresolved_type:" + pm.type_name;
          }
          builtin_catalog::param p;
          p.name = lower(pm.name);
          p.type_name = ct;
          p.direction = pm.direction;
          p.has_default = pm.has_default;
          arg_names.push_back(ct);
          t.params.push_back(std::move(p));
        }
        if (!m.is_procedure) {
          t.restype = package_meta::canonical_type_name(m.restype);
          if (!builtin_catalog::package_type_supported(t.restype)) {
            types_ok = false;
            if (t.filter_reason.empty())
              t.filter_reason = "unresolved_type:" + m.restype;
          }
        }
        t.signature = builtin_catalog::make_signature(t.name, arg_names);
        t.id = builtin_catalog::make_target_id(t.target_kind, schema, pkg,
                                               t.name, t.signature,
                                               t.overload_index, arg_names);
        if (t.risk_class == builtin_catalog::risk::needs_review) {
          types_ok = false;
          t.filter_reason = "no_generation_policy";
        }
        t.targetable = types_ok;
        if (t.targetable && pkg == "dbms_scheduler" &&
            t.name == "stop_job") {
          // STOP_JOB requires a live background scheduler worker row; the
          // synchronous sweep cannot own a running background job reliably.
          t.targetable = false;
          t.filter_reason = "requires_background_job";
        }
        builtin.add(t);
      }
      // Record members that failed package_meta parsing so coverage reports
      // can explain why they are absent instead of silently losing them.
      for (const auto &m : spec.members) {
        if (m.parsed || m.name == "end" || m.name.empty())
          continue;
        builtin_catalog::target t;
        t.target_kind = builtin_catalog::kind::package_procedure;
        t.schema = schema;
        t.package = pkg;
        t.name = lower(m.name.empty() ? "unknown" : m.name);
        t.signature = t.name + "()";
        t.id = builtin_catalog::make_target_id(t.target_kind, schema, pkg,
                                               t.name, t.signature, 1, {});
        t.targetable = false;
        t.filter_reason = "package_parse_error";
        t.risk_class = builtin_catalog::risk::needs_review;
        t.family = "oracle_builtin_pkg_proc";
        builtin.add(t);
      }
    }
  }

  // utl_file needs a directory mapping in sys.utl_file_directory.  A
  // superuser can provision one transactionally (the generated statement
  // inserts a temporary 'sqlsmith_pf_dir' row and the runner rolls it back).
  // Without that capability, keep the members in the inventory but mark them
  // explicitly non-targetable instead of emitting guaranteed permission
  // errors.
  bool can_provision_utl_dir = false;
  try {
    pqxx::result sr = w.exec(
        "select rolsuper from pg_catalog.pg_roles where rolname = current_user");
    if (!sr.empty() && (sr[0][0].as<string>() == "t" ||
                        sr[0][0].as<string>() == "true"))
      can_provision_utl_dir = true;
    pqxx::result dr = w.exec(
        "select count(*) from pg_catalog.pg_class c "
        "join pg_catalog.pg_namespace n on n.oid = c.relnamespace "
        "where n.nspname = 'sys' and c.relname = 'utl_file_directory'");
    if (!dr.empty() && dr[0][0].as<long>() > 0) {
      pqxx::result er = w.exec(
          "select count(*) from sys.utl_file_directory");
      if (!er.empty() && er[0][0].as<long>() > 0)
        can_provision_utl_dir = true;
    }
  } catch (const std::exception &) {
    can_provision_utl_dir = false;
  }
  if (!can_provision_utl_dir) {
    for (auto &t : builtin.targets) {
      if (t.package == "utl_file") {
        t.targetable = false;
        t.filter_reason = "requires_utl_file_directory";
      }
    }
  }

  // IVORYSQL_VERSION_NUM exposes standalone procedures in some versions; if
  // present record them in the inventory.  Their argument metadata is not
  // consumed by the package generator yet, so mark them as needing a
  // dedicated generator rather than silently omitting them.
  std::string procs_q =
      "select n.nspname, p.proname, p.oid::text "
      "from pg_proc p join pg_namespace n on n.oid = p.pronamespace "
      "where p.prokind = 'p' and n.nspname in ('sys', 'pg_catalog') "
      "order by p.oid";
  try {
    pqxx::result pr = w.exec(procs_q);
    for (auto row : pr) {
      builtin_catalog::target t;
      t.target_kind = builtin_catalog::kind::standalone_procedure;
      t.schema = lower(row[0].as<string>());
      t.name = lower(row[1].as<string>());
      t.signature = t.name + "()";
      t.id = builtin_catalog::make_target_id(t.target_kind, t.schema, "",
                                             t.name, t.signature, 1, {});
      t.targetable = false;
      t.filter_reason = "standalone_procedure_args_unsupported";
      t.family = "oracle_builtin_proc";
      builtin.add(t);
    }
  } catch (const std::exception &) {
    // Older versions do not have prokind='p' rows; nothing to add.
  }
}

void schema_pqxx::load_test_tables(pqxx::work &w, const std::string &nsp)
{
  pqxx::result r = w.exec(
    "select table_name, is_insertable_into, table_type "
    "from information_schema.tables where table_schema = " +
    w.quote(nsp) + " order by table_name");

  // Replace the namespace's table entries so dropped/created tables and
  // altered columns are reflected on metadata refresh.  Pointers into
  // schema::tables change; callers rebuild scope.tables after refresh.
  tables.erase(std::remove_if(tables.begin(), tables.end(),
                              [&](const table &t) { return t.schema == nsp; }),
               tables.end());
  size_t first_new = tables.size();
  for (auto row : r) {
    string name = row[0].as<string>();
    string insertable = row[1].as<string>();
    string table_type = row[2].as<string>();
    tables.push_back(table(name, nsp, insertable == "YES",
                           table_type == "BASE TABLE"));
  }

  for (size_t ti = first_new; ti < tables.size(); ++ti) {
    table &t = tables[ti];
    string q = "select attname, atttypid, coalesce(attnotnull, false), ";
    q += generator->supports_attgenerated_column()
             ? "coalesce(atthasdef or attidentity <> '' or attgenerated <> '', false), "
             : "coalesce(atthasdef or attidentity <> '', false), ";
    q += "coalesce(pg_catalog.format_type(atttypid, atttypmod), '') "
         "from pg_attribute join pg_class c on (c.oid = attrelid) "
               "join pg_namespace n on n.oid = relnamespace "
               "where not attisdropped and attnum > 0 "
               "and attname not in ('xmin','xmax','ctid','cmin','cmax','tableoid','oid') "
               "and not exists (select 1 from pg_type ct "
               "join pg_attribute ca on ca.attrelid = ct.typrelid and not ca.attisdropped "
               "join pg_type cat on cat.oid = ca.atttypid "
               "where cat.typtype = 'p' and (ct.oid = pg_attribute.atttypid "
               "or ct.oid = (select t2.typelem from pg_type t2 where t2.oid = pg_attribute.atttypid))) "
               "and relname = " + w.quote(t.name) +
               " and nspname = " + w.quote(nsp) + " order by attnum";
    for (auto row : w.exec(q)) {
      sqltype *coltype = oid2type[row[1].as<OID>()];
      if (!coltype || coltype->pseudo)
        continue;
      column c(row[0].as<string>(), coltype);
      c.not_null = row[2].as<bool>();
      c.has_default = row[3].as<bool>();
      c.type_decl = row[4].as<string>();
      t.columns().push_back(c);
    }

    load_table_fk_and_unique_keys(w, generator.get(), t);
  }
}

void schema_pqxx::load_test_types(pqxx::work &w, const std::string &nsp)
{
  if (nsp.empty())
    return;
  pqxx::result r = w.exec(
    generator->type_load_query() +
    "where typnamespace = (select oid from pg_namespace where nspname = " +
    w.quote(nsp) + ") order by oid");
  for (auto row : r) {
    string name = row[0].as<string>();
    OID oid = row[1].as<OID>();
    if (oid2type.count(oid))
      continue;
    string typdelim = row[2].as<string>();
    OID typrelid = row[3].as<OID>();
    OID typelem = row[4].as<OID>();
    OID typarray = row[5].as<OID>();
    string typtype = row[6].as<string>();
    bool excluded_type = generator->exclude_catalog_type(name);
    pg_type *t = new pg_type(name, oid,
                             typdelim.empty() ? ';' : typdelim[0],
                             typrelid, typelem, typarray,
                             typtype.empty() ? 'b' : typtype[0]);
    oid2type[oid] = t;
    if (excluded_type) {
      t->pseudo = true;
    } else {
      name2type[name] = t;
      types.push_back(t);
    }
  }
  load_type_value_metadata(w);
}

void schema_pqxx::load_standalone_procedures(pqxx::work &w,
                                             const std::string &nsp)
{
  // Initial load refreshes all user schemas; reload_test_schema() refreshes
  // only the requested namespace so built-in procedures are not duplicated.
  std::string where;
  if (nsp.empty()) {
    standalone_procedures.clear();
    where = "n.nspname not in ('pg_catalog', 'information_schema', 'sys')";
  } else {
    standalone_procedures.erase(
      std::remove_if(standalone_procedures.begin(),
                     standalone_procedures.end(),
                     [&](const package_proc &pp) { return pp.schema == nsp; }),
      standalone_procedures.end());
    where = "n.nspname = " + w.quote(nsp);
  }

  pqxx::result r = w.exec(
    "select n.nspname, p.oid::text, p.proname "
    "from pg_proc p join pg_namespace n on n.oid = p.pronamespace "
    "where " + where + " and p.prokind = 'p' "
    "order by p.oid");
  for (auto row : r) {
    package_proc pp;
    pp.schema = row[0].as<string>();
    pp.name = row[2].as<string>();
    pqxx::result args = w.exec(
      "select unnest(proargtypes) from pg_proc where oid = " +
      w.quote(row[1].as<string>()));
    bool usable = true;
    for (auto arow : args) {
      auto it = oid2type.find(arow[0].as<OID>());
      if (it == oid2type.end() || !it->second || it->second->pseudo) {
        usable = false;
        break;
      }
      pp.argtypes.push_back(it->second);
    }
    if (usable)
      standalone_procedures.push_back(pp);
  }
}

void schema_pqxx::reload_test_schema(const std::string &nsp)
{
  if (nsp.empty())
    return;
  pqxx::work w(c);

  load_test_types(w, nsp);

  const std::string pkg_prefix = nsp + ".";
  routines.erase(
    std::remove_if(routines.begin(), routines.end(),
                   [&](const routine &r) {
                     return r.schema == nsp ||
                            r.schema.compare(0, pkg_prefix.size(),
                                             pkg_prefix) == 0;
                   }),
    routines.end());

  pqxx::result r = w.exec(
    "select n.nspname, p.proname, p.prorettype, p.oid "
    "from pg_proc p "
    "join pg_namespace n on n.oid = p.pronamespace "
    "where n.nspname = " + w.quote(nsp) + " and p.prokind = 'f' "
    "order by p.oid");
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

  load_standalone_procedures(w, nsp);
  load_package_members(w, nsp);
  load_test_tables(w, nsp);
  load_cast_catalog(w);
  if (std::find(catalog_schemas.begin(), catalog_schemas.end(), nsp) ==
      catalog_schemas.end())
    catalog_schemas.push_back(nsp);

  // register_routine()/tables growth invalidates pointers stored in the
  // catalog indexes.  generate_indexes() rebuilds them from scratch.
  prune_skipped_routines(*this);
  generate_indexes();
}

static void load_extra_routine_catalog(pqxx::work &w, const string &query,
                                       map<OID, pg_type*> &oid2type,
                                       vector<routine> &target)
{
  pqxx::result r = w.exec(query);
  for (auto row : r) {
    auto rt = oid2type.find(row[2].as<OID>());
    if (rt == oid2type.end() || !rt->second || rt->second->pseudo)
      continue;
    routine proc(row[0].as<string>(), row[1].as<string>(),
                 rt->second, row[3].as<string>());
    string q("select unnest(proargtypes) from pg_proc where oid = ");
    q += w.quote(proc.specific_name);
    pqxx::result args = w.exec(q);
    bool args_ok = true;
    vector<sqltype *> argtypes;
    for (auto arg_row : args) {
      auto at = oid2type.find(arg_row[0].as<OID>());
      if (at == oid2type.end() || !at->second) {
        args_ok = false;
        break;
      }
      argtypes.push_back(at->second);
    }
    if (!args_ok)
      continue;
    proc.argtypes = std::move(argtypes);
    target.push_back(proc);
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
           stmt.compare(0, 8, "cluster ") == 0 ||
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
    auto run_script = [&](const std::string &script, long *rows,
                          dut_exec_result *cap) {
	static const std::string marker = "/*sqlsmith-statement-boundary*/";
	size_t pos = script.find(marker);
	if (pos == std::string::npos) {
	    command(script, rows, cap);
	    return;
	}
	size_t begin = 0;
	while (pos != std::string::npos) {
	    std::string part = script.substr(begin, pos - begin);
	    if (part.find_first_not_of(" \t\r\n") != std::string::npos)
		command(part);
	    begin = pos + marker.size();
	    pos = script.find(marker, begin);
	}
	command(script.substr(begin), rows, cap);
    };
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
		run_script(stmt, &out.rows, &out);
	    }
	} else {
	    command("ROLLBACK;");
	    command("BEGIN;");
	    run_script(stmt, &out.rows, &out);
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
