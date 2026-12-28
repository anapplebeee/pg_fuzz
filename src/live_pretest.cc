/// @file
/// @brief Live pre-test phase: deterministic plan generation and execution.
///
/// The plan creates an isolated schema containing scenario fixtures (base
/// table with constraints, view, sequence, index, fixture rows, functions,
/// procedures, trigger and -- in Oracle mode -- package/type objects) plus
/// random callable members.  All identifiers derive from the seed and the
/// isolated schema is dropped by post_test cleanup.

#include "live_pretest.hh"

#include <algorithm>
#include <iomanip>
#include <map>
#include <numeric>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace live_pretest {

namespace {

using std::map;
using std::set;
using std::sort;
using std::string;
using std::vector;

struct planned_member {
  std::string name;
  std::string arg_type;
  std::string restype;
  bool is_procedure = false;
};

std::string hex_seed(std::uint64_t seed)
{
  std::ostringstream out;
  out << std::hex << std::setw(8) << std::setfill('0') << (seed & 0xffffffffULL);
  return out.str();
}

std::string pg_type_name(const std::string &oracle_type)
{
  if (oracle_type == "number")
    return "numeric";
  return oracle_type;
}

std::string oracle_package_ddl(const std::string &schema,
                               const std::string &pkg,
                               const std::vector<planned_member> &members)
{
  std::ostringstream spec, body;
  spec << "create or replace package " << schema << "." << pkg << " as";
  body << "create or replace package body " << schema << "." << pkg << " as";
  for (const auto &m : members) {
    if (m.is_procedure) {
      std::string sig = m.name;
      if (!m.arg_type.empty())
        sig += "(i " + m.arg_type + ")";
      spec << " procedure " << sig << ";";
      body << " procedure " << sig << " is begin null; end;";
    } else {
      spec << " function " << m.name << "(x " << m.arg_type << ") return "
           << m.restype << ";";
      body << " function " << m.name << "(x " << m.arg_type << ") return "
           << m.restype << " is begin return x; end;";
    }
  }
  // Fixed deterministic helpers make package calls value-checkable instead of
  // only exercising empty "begin null; end;" procedure bodies.
  spec << " gv integer := 7;"
          " function f_add(x integer, y integer) return integer;"
          " function f_mul(x integer, y integer) return integer;"
          " function f_state_get return integer;"
          " procedure p_state_set(i integer);";
  body << " function f_add(x integer, y integer) return integer"
          " is begin return x + y; end;"
          " function f_mul(x integer, y integer) return integer"
          " is begin return x * y; end;"
          " function f_state_get return integer"
          " is begin return gv; end;"
          " procedure p_state_set(i integer)"
          " is begin gv := i; end;";
  spec << " end;";
  body << " end;";
  return spec.str() + " " + body.str();
}

std::string pg_function_ddl(const std::string &ident,
                           const std::string &arg_type,
                           const std::string &restype)
{
  std::ostringstream out;
  out << "create function " << ident << "(" << pg_type_name(arg_type)
      << ") returns " << pg_type_name(restype)
      << " language plpgsql as $$ begin return $1; end $$;";
  return out.str();
}

std::string pg_procedure_ddl(const std::string &ident,
                            const std::string &arg_type)
{
  std::ostringstream out;
  out << "create procedure " << ident << "(" << arg_type
      << ") language plpgsql as $$ begin null; end $$;";
  return out.str();
}

void add_schema_and_table(plan &p, bool oracle, const std::string &h)
{
  created_object schema_obj;
  schema_obj.kind = "schema";
  schema_obj.ident = p.test_schema;
  schema_obj.ddl = "create schema " + p.test_schema;
  schema_obj.drop_sql = "drop schema if exists " + p.test_schema + " cascade";
  p.objects.push_back(schema_obj);

  std::string tbl = "pt" + h + "_tbl";
  created_object table_obj;
  table_obj.kind = "table";
  table_obj.ident = p.test_schema + "." + tbl;
  if (oracle)
    table_obj.ddl = "create table " + table_obj.ident +
      " (id number primary key, v integer not null, "
      "txt varchar2(50) default 'x', n number(10,2) check (n >= 0))";
  else
    table_obj.ddl = "create table " + table_obj.ident +
      " (id integer primary key, v integer not null, "
      "txt varchar(50) default 'x', n numeric check (n >= 0))";
  table_obj.drop_sql = "drop table if exists " + table_obj.ident + " cascade";
  p.objects.push_back(table_obj);

  created_object rows;
  rows.kind = "fixture_dml";
  rows.ident = table_obj.ident;
  rows.ddl = "insert into " + table_obj.ident +
    " (id, v, txt, n) values (1, 10, 'alpha', 1.5), (2, 25, 'beta', 2.5)";
  rows.drop_sql = "";
  p.objects.push_back(rows);

  created_object view_obj;
  view_obj.kind = "view";
  view_obj.ident = p.test_schema + ".pt" + h + "_vw";
  view_obj.ddl = "create view " + view_obj.ident + " as select id, v, txt, n from " +
                 table_obj.ident;
  view_obj.drop_sql = "drop view if exists " + view_obj.ident;
  p.objects.push_back(view_obj);

  created_object seq_obj;
  seq_obj.kind = "sequence";
  seq_obj.ident = p.test_schema + ".pt" + h + "_seq";
  seq_obj.ddl = "create sequence " + seq_obj.ident +
                " start with 1 increment by 1";
  seq_obj.drop_sql = "drop sequence if exists " + seq_obj.ident;
  p.objects.push_back(seq_obj);

  created_object idx_obj;
  idx_obj.kind = "index";
  idx_obj.ident = p.test_schema + ".pt" + h + "_idx";
  idx_obj.ddl = "create index pt" + h + "_idx on " +
                table_obj.ident + " (v)";
  idx_obj.drop_sql = "drop index if exists " + idx_obj.ident;
  p.objects.push_back(idx_obj);
}

struct fixture_type_names {
  bool oracle;
  std::string i4() const { return oracle ? "number(10)" : "integer"; }
  std::string i8() const { return oracle ? "number(19)" : "bigint"; }
  std::string num(int p, int s) const
  {
    return std::string(oracle ? "number(" : "numeric(") +
           std::to_string(p) + "," + std::to_string(s) + ")";
  }
  std::string vc(int n) const
  {
    return std::string(oracle ? "varchar2(" : "varchar(") +
           std::to_string(n) + ")";
  }
  std::string ch(int n) const
  {
    return "char(" + std::to_string(n) + ")";
  }
};

void add_table_fixture(plan &p, const std::string &table_name,
                       const std::string &ddl,
                       const std::string &rows_ddl)
{
  created_object table_obj;
  table_obj.kind = "table";
  table_obj.ident = p.test_schema + "." + table_name;
  table_obj.ddl = ddl;
  table_obj.drop_sql = "drop table if exists " + table_obj.ident + " cascade";
  p.objects.push_back(table_obj);

  if (!rows_ddl.empty()) {
    created_object rows;
    rows.kind = "fixture_dml";
    rows.ident = table_obj.ident;
    rows.ddl = rows_ddl;
    p.objects.push_back(rows);
  }
}

/// Add a small TPC-C style schema (warehouse/district/customer/item/stock/
/// orders/new_order/order_line/history) with PK/FK constraints and deterministic
/// seed rows.  The fixture is intentionally small but relational enough for
/// joins, aggregates, set operations and modifying statements.
void add_tpcc_fixtures(plan &p, bool oracle, const std::string &h,
                       bool open_gauss = false)
{
  fixture_type_names tn{oracle};
  const std::string s = p.test_schema + ".";
  const std::string base = "pt" + h + "_";
  auto date_lit = [open_gauss](const char *d) {
    // openGauss A-compatibility mode expects timestamp-style input for DATE
    // casts; use an explicit timestamp-to-date conversion for its fixtures.
    return open_gauss ? std::string("cast(cast('") + d +
                            "' as timestamp) as date)"
                      : std::string("date '") + d + "'";
  };

  const std::string warehouse = s + base + "warehouse";
  add_table_fixture(p, base + "warehouse",
    "create table " + warehouse + " ("
    "w_id " + tn.i4() + " primary key check (w_id > 0), "
    "w_ytd " + tn.num(12, 2) + " not null default 0 check (w_ytd >= 0), "
    "w_tax " + tn.num(4, 4) + " not null default 0 check (w_tax >= 0), "
    "w_name " + tn.vc(20) + " not null)",
    "insert into " + warehouse + " (w_id, w_ytd, w_tax, w_name) values "
    "(1, 300000.00, 0.0500, 'warehouse one'), "
    "(2, 100000.00, 0.0400, 'warehouse two')");

  const std::string district = s + base + "district";
  add_table_fixture(p, base + "district",
    "create table " + district + " ("
    "d_id " + tn.i4() + " not null check (d_id > 0), "
    "d_w_id " + tn.i4() + " not null check (d_w_id > 0), "
    "d_ytd " + tn.num(12, 2) + " not null default 0 check (d_ytd >= 0), "
    "d_tax " + tn.num(4, 4) + " not null default 0 check (d_tax >= 0), "
    "d_name " + tn.vc(20) + " not null, "
    "primary key (d_w_id, d_id), "
    "foreign key (d_w_id) references " + warehouse + " (w_id))",
    "insert into " + district +
    " (d_id, d_w_id, d_ytd, d_tax, d_name) values "
    "(1, 1, 30000.00, 0.0100, 'district one'), "
    "(2, 1, 25000.00, 0.0100, 'district two'), "
    "(1, 2, 15000.00, 0.0200, 'district three'), "
    "(2, 2, 12000.00, 0.0200, 'district four')");

  const std::string customer = s + base + "customer";
  add_table_fixture(p, base + "customer",
    "create table " + customer + " ("
    "c_id " + tn.i4() + " not null check (c_id > 0), "
    "c_d_id " + tn.i4() + " not null check (c_d_id > 0), "
    "c_w_id " + tn.i4() + " not null check (c_w_id > 0), "
    "c_first " + tn.vc(16) + " not null, "
    "c_last " + tn.vc(16) + " not null, "
    "c_credit " + tn.ch(2) + " not null, "
    "c_balance " + tn.num(12, 2) + " not null default 0, "
    "primary key (c_w_id, c_d_id, c_id), "
    "foreign key (c_w_id, c_d_id) references " + district +
    " (d_w_id, d_id))",
    "insert into " + customer +
    " (c_id, c_d_id, c_w_id, c_first, c_last, c_credit, c_balance) values "
    "(1, 1, 1, 'John', 'Smith', 'GC', 100.00), "
    "(2, 1, 1, 'Jane', 'Doe', 'BC', 50.00), "
    "(1, 2, 1, 'Alice', 'Lee', 'GC', 75.00), "
    "(2, 2, 1, 'Bob', 'Ray', 'GC', 0.00), "
    "(1, 1, 2, 'Carol', 'Kim', 'GC', 25.00), "
    "(2, 2, 2, 'Dave', 'Ng', 'BC', 10.00)");

  const std::string item = s + base + "item";
  add_table_fixture(p, base + "item",
    "create table " + item + " ("
    "i_id " + tn.i4() + " primary key check (i_id > 0), "
    "i_name " + tn.vc(24) + " not null, "
    "i_price " + tn.num(5, 2) + " not null check (i_price >= 0), "
    "i_data " + tn.vc(50) + ")",
    "insert into " + item + " (i_id, i_name, i_price, i_data) values "
    "(1, 'item one', 12.50, 'data one'), "
    "(2, 'item two', 8.75, 'data two'), "
    "(3, 'item three', 3.25, 'data three'), "
    "(4, 'item four', 22.00, 'data four')");

  const std::string stock = s + base + "stock";
  add_table_fixture(p, base + "stock",
    "create table " + stock + " ("
    "s_i_id " + tn.i4() + " not null check (s_i_id > 0), "
    "s_w_id " + tn.i4() + " not null check (s_w_id > 0), "
    "s_quantity " + tn.i4() + " not null check (s_quantity >= 0), "
    "s_dist_01 " + tn.ch(24) + " not null, "
    "s_data " + tn.vc(50) + ", "
    "primary key (s_w_id, s_i_id), "
    "foreign key (s_i_id) references " + item + " (i_id), "
    "foreign key (s_w_id) references " + warehouse + " (w_id))",
    "insert into " + stock +
    " (s_i_id, s_w_id, s_quantity, s_dist_01, s_data) values "
    "(1, 1, 50, 'dist one', 'stock one'), "
    "(2, 1, 30, 'dist two', 'stock two'), "
    "(3, 1, 15, 'dist three', 'stock three'), "
    "(1, 2, 20, 'dist four', 'stock four'), "
    "(4, 2, 5, 'dist five', 'stock five')");

  const std::string orders = s + base + "orders";
  add_table_fixture(p, base + "orders",
    "create table " + orders + " ("
    "o_id " + tn.i4() + " not null check (o_id > 0), "
    "o_d_id " + tn.i4() + " not null check (o_d_id > 0), "
    "o_w_id " + tn.i4() + " not null check (o_w_id > 0), "
    "o_c_id " + tn.i4() + " not null check (o_c_id > 0), "
    "o_entry_d date not null, "
    "o_ol_cnt " + tn.i4() + " not null check (o_ol_cnt >= 0), "
    "primary key (o_w_id, o_d_id, o_id), "
    "foreign key (o_w_id, o_d_id, o_c_id) references " + customer +
    " (c_w_id, c_d_id, c_id))",
    "insert into " + orders +
    " (o_id, o_d_id, o_w_id, o_c_id, o_entry_d, o_ol_cnt) values "
    "(1, 1, 1, 1, " + date_lit("2024-01-15") + ", 2), "
    "(2, 1, 1, 2, " + date_lit("2024-01-16") + ", 1), "
    "(1, 2, 1, 1, " + date_lit("2024-01-17") + ", 3), "
    "(2, 2, 2, 2, " + date_lit("2024-01-18") + ", 1)");

  const std::string new_order = s + base + "new_order";
  add_table_fixture(p, base + "new_order",
    "create table " + new_order + " ("
    "no_o_id " + tn.i4() + " not null check (no_o_id > 0), "
    "no_d_id " + tn.i4() + " not null check (no_d_id > 0), "
    "no_w_id " + tn.i4() + " not null check (no_w_id > 0), "
    "primary key (no_w_id, no_d_id, no_o_id), "
    "foreign key (no_w_id, no_d_id, no_o_id) references " + orders +
    " (o_w_id, o_d_id, o_id))",
    "insert into " + new_order + " (no_o_id, no_d_id, no_w_id) values "
    "(1, 1, 1), (2, 1, 1),(1, 2, 1)");

  const std::string order_line = s + base + "order_line";
  add_table_fixture(p, base + "order_line",
    "create table " + order_line + " ("
    "ol_o_id " + tn.i4() + " not null check (ol_o_id > 0), "
    "ol_d_id " + tn.i4() + " not null check (ol_d_id > 0), "
    "ol_w_id " + tn.i4() + " not null check (ol_w_id > 0), "
    "ol_number " + tn.i4() + " not null check (ol_number > 0), "
    "ol_i_id " + tn.i4() + " not null check (ol_i_id > 0), "
    "ol_quantity " + tn.i4() + " not null check (ol_quantity > 0), "
    "ol_amount " + tn.num(6, 2) + " not null check (ol_amount >= 0), "
    "primary key (ol_w_id, ol_d_id, ol_o_id, ol_number), "
    "foreign key (ol_w_id, ol_d_id, ol_o_id) references " + orders +
    " (o_w_id, o_d_id, o_id), "
    "foreign key (ol_i_id) references " + item + " (i_id))",
    "insert into " + order_line +
    " (ol_o_id, ol_d_id, ol_w_id, ol_number, ol_i_id, ol_quantity, ol_amount) values "
    "(1, 1, 1, 1, 1, 5, 62.50), "
    "(1, 1, 1, 2, 2, 2, 17.50), "
    "(2, 1, 1, 1, 3, 4, 13.00), "
    "(1, 2, 1, 1, 1, 1, 12.50)");

  const std::string history = s + base + "history";
  add_table_fixture(p, base + "history",
    "create table " + history + " ("
    "h_c_id " + tn.i4() + " not null check (h_c_id > 0), "
    "h_c_d_id " + tn.i4() + " not null check (h_c_d_id > 0), "
    "h_c_w_id " + tn.i4() + " not null check (h_c_w_id > 0), "
    "h_d_id " + tn.i4() + " not null check (h_d_id > 0), "
    "h_w_id " + tn.i4() + " not null check (h_w_id > 0), "
    "h_date date not null, "
    "h_amount " + tn.num(6, 2) + " not null check (h_amount >= 0), "
    "h_data " + tn.vc(24) + ", "
    "primary key (h_c_id, h_c_d_id, h_c_w_id, h_date))",
    "insert into " + history +
    " (h_c_id, h_c_d_id, h_c_w_id, h_d_id, h_w_id, h_date, h_amount, h_data) values "
    "(1, 1, 1, 1, 1, " + date_lit("2024-01-15") + ", 12.50, 'payment'), "
    "(2, 1, 1, 1, 1, " + date_lit("2024-01-16") + ", 8.75, 'payment')");
}

bool fixture_type_allowed(const std::string &base, bool oracle)
{
  static const std::set<std::string> common = {
    "int2", "int4", "int8", "numeric", "float4", "float8",
    "varchar", "bpchar", "text", "date", "timestamp", "time"
  };
  if (common.count(base))
    return true;
  if (oracle)
    return false;
  // PostgreSQL-specific scalar types with well-defined value domains.
  static const std::set<std::string> pg_only = {
    "bool", "timetz", "interval", "uuid", "json", "bytea",
    "bit", "varbit", "inet", "cidr", "macaddr", "macaddr8"
  };
  return pg_only.count(base) != 0;
}

struct random_col {
  std::string name;
  std::string decl;
  type_value::spec spec;
  bool nullable = true;
};

std::string fixture_decl_for_type(const std::string &base, bool oracle,
                                  std::mt19937_64 &rng,
                                  type_value::spec &spec)
{
  type_value::builtin_spec(base, spec);
  auto pick = [&](int lo, int hi) -> int {
    std::uniform_int_distribution<int> d(lo, hi);
    return d(rng);
  };
  if (base == "int2")
    return oracle ? "number(5)" : "smallint";
  if (base == "int4")
    return oracle ? "number(10)" : "integer";
  if (base == "int8")
    return oracle ? "number(19)" : "bigint";
  if (base == "numeric") {
    int p = pick(5, 12);
    int s = pick(0, std::min(4, p - 2));
    spec.precision = p;
    spec.scale = s;
    return std::string(oracle ? "number(" : "numeric(") +
           std::to_string(p) + "," + std::to_string(s) + ")";
  }
  if (base == "float4")
    return oracle ? "binary_float" : "real";
  if (base == "float8")
    return oracle ? "binary_double" : "double precision";
  if (base == "varchar") {
    int len = pick(8, 64);
    spec.length = len;
    return std::string(oracle ? "varchar2(" : "varchar(") +
           std::to_string(len) + ")";
  }
  if (base == "bpchar") {
    int len = pick(2, 16);
    spec.length = len;
    return "char(" + std::to_string(len) + ")";
  }
  if (base == "text")
    return oracle ? "clob" : "text";
  if (base == "date")
    return "date";
  if (base == "timestamp")
    return "timestamp";
  if (base == "time")
    return "time";
  if (base == "timetz")
    return "timetz";
  if (base == "bool")
    return "boolean";
  if (base == "interval")
    return "interval";
  if (base == "uuid")
    return "uuid";
  if (base == "json")
    return "json";
  if (base == "bytea")
    return "bytea";
  if (base == "bit") {
    int len = pick(1, 16);
    spec.length = len;
    return "bit(" + std::to_string(len) + ")";
  }
  if (base == "varbit") {
    int len = pick(4, 32);
    spec.length = len;
    return "bit varying(" + std::to_string(len) + ")";
  }
  if (base == "inet" || base == "cidr" || base == "macaddr" ||
      base == "macaddr8")
    return base;
  spec.kind = type_value::family::unknown;
  return "text";
}

void add_random_table_fixtures(plan &p, bool oracle,
                               const catalog_snapshot *catalog,
                               const std::string &h,
                               std::mt19937_64 &rng,
                               bool open_gauss = false)
{
  vector<catalog_type> candidates;
  set<string> seen;
  if (catalog) {
    for (const auto &ct : catalog->types) {
      string base = ct.base.empty()
          ? type_value::canonical_name(ct.ddl_name) : ct.base;
      if (!fixture_type_allowed(base, oracle) || seen.count(base))
        continue;
      seen.insert(base);
      catalog_type copy = ct;
      copy.base = base;
      if (copy.spec.kind == type_value::family::unknown) {
        type_value::spec built;
        if (!type_value::builtin_spec(base, built))
          continue;
        copy.spec = built;
      }
      candidates.push_back(copy);
    }
  }
  if (candidates.empty()) {
    static const char *fallback[] = {
      "int4", "int8", "numeric", "varchar", "bpchar", "date", "timestamp"
    };
    for (const char *b : fallback) {
      if (!fixture_type_allowed(b, oracle))
        continue;
      catalog_type ct;
      ct.ddl_name = b;
      ct.base = b;
      type_value::builtin_spec(b, ct.spec);
      candidates.push_back(ct);
    }
  }
  if (candidates.empty())
    return;
  sort(candidates.begin(), candidates.end(),
       [](const catalog_type &a, const catalog_type &b) {
         return a.base < b.base;
       });

  auto pick = [&](int lo, int hi) -> int {
    std::uniform_int_distribution<int> d(lo, hi);
    return d(rng);
  };

  int table_count = 2 + pick(0, 1);
  vector<string> table_names;
  int parent_rows = 0;
  string s = p.test_schema + ".";
  string base_prefix = "pt" + h + "_rt";

  for (int ti = 0; ti < table_count; ++ti) {
    string table_name = base_prefix + std::to_string(ti + 1);
    string ident = s + table_name;

    vector<random_col> cols;
    random_col id_col;
    id_col.name = "id";
    id_col.decl = oracle ? "number(10)" : "integer";
    type_value::builtin_spec("int4", id_col.spec);
    id_col.nullable = false;
    cols.push_back(id_col);

    int ncols = pick(3, 5);
    for (int ci = 0; ci < ncols; ++ci) {
      const catalog_type &ct = candidates[static_cast<size_t>(pick(
          0, static_cast<int>(candidates.size()) - 1))];
      random_col col;
      col.name = "c" + std::to_string(ci + 1);
      col.decl = fixture_decl_for_type(ct.base, oracle, rng, col.spec);
      if (col.spec.kind == type_value::family::unknown &&
          col.spec.labels.empty())
        continue;
      col.nullable = pick(0, 3) != 0;
      cols.push_back(col);
    }

    vector<string> col_ddls;
    vector<string> col_names;
    for (const auto &c : cols) {
      col_ddls.push_back(c.name + " " + c.decl +
                         (c.nullable ? "" : " not null"));
      col_names.push_back(c.name);
    }
    string child_fk_ddl;
    string child_fk_col;
    if (ti > 0 && !table_names.empty()) {
      child_fk_col = "parent_id";
      string parent_ident = s + table_names.front();
      child_fk_ddl = ", " + child_fk_col + " " +
          (oracle ? "number(10)" : "integer") +
          " check (" + child_fk_col + " > 0), foreign key (" +
          child_fk_col + ") references " + parent_ident + " (id)";
      col_names.push_back(child_fk_col);
    }

    std::ostringstream ddl;
    ddl << "create table " << ident << " (";
    for (size_t i = 0; i < col_ddls.size(); ++i) {
      if (i)
        ddl << ", ";
      ddl << col_ddls[i];
    }
    ddl << ", primary key (id), check (id > 0)" << child_fk_ddl << ")";

    int rows = pick(5, 8);
    if (ti == 0)
      parent_rows = rows;
    std::ostringstream dml;
    dml << "insert into " << ident << " (";
    for (size_t i = 0; i < col_names.size(); ++i) {
      if (i)
        dml << ", ";
      dml << col_names[i];
    }
    dml << ") values ";
    for (int ri = 1; ri <= rows; ++ri) {
      if (ri > 1)
        dml << ", ";
      dml << "(" << ri;
      for (size_t ci = 1; ci < cols.size(); ++ci) {
        const random_col &c = cols[ci];
        if (c.nullable && pick(0, 3) == 0) {
          dml << ", null";
          continue;
        }
        type_value::mode m = pick(0, 2) == 0
            ? type_value::mode::boundary : type_value::mode::normal;
        string lit = type_value::literal(c.spec, rng, m);
        if (lit.empty()) {
          dml << ", null";
          continue;
        }
        // Oracle treats '' as NULL, which violates NOT NULL columns; use a
        // non-empty boundary value there instead.
        if (oracle && !c.nullable && lit == "''")
          lit = "'x'";
        string base = type_value::canonical_name(c.decl);
        bool needs_cast = (base == "date" || base == "timestamp" ||
                           base == "timestamptz" || base == "time" ||
                           base == "timetz" || base == "interval");
        if (needs_cast) {
          if (open_gauss && base == "date")
            dml << ", cast(cast(" << lit << " as timestamp) as " << c.decl
                << ")";
          else
            dml << ", cast(" << lit << " as " << c.decl << ")";
        } else {
          dml << ", " << lit;
        }
      }
      if (!child_fk_col.empty()) {
        int limit = std::max(1, parent_rows);
        int fk = pick(1, limit);
        if (pick(0, 4) == 0)
          dml << ", null";
        else
          dml << ", " << fk;
      }
      dml << ")";
    }

    add_table_fixture(p, table_name, ddl.str(), dml.str());
    table_names.push_back(table_name);
  }
}

void add_large_fixture(plan &p, const std::string &h)
{
  fixture_type_names tn{false};
  const std::string table_name = "pt" + h + "_big";
  const std::string ident = p.test_schema + "." + table_name;
  std::string ddl =
      "create table " + ident + " ("
      "id integer primary key, k integer not null, payload text, "
      "amount " + tn.num(12, 2) + " not null)";
  std::string rows =
      "insert into " + ident + " (id, k, payload, amount) "
      "select g, g % 100, 'big row ' || g || ' ' || repeat('x', g % 40), "
      "((g % 1000)::numeric / 10) from generate_series(1, 2000) g";
  add_table_fixture(p, table_name, ddl, rows);
}

} // namespace

bool valid_test_schema(const std::string &name)
{
  // Use the conservative PG identifier limit, and do not allow silent case
  // folding of an unquoted override. The database must accept CREATE itself.
  if (name.rfind("sqlsmith_pt_", 0) != 0 || name.size() > 63 ||
      name.size() == std::string("sqlsmith_pt_").size())
    return false;
  for (unsigned char c : name)
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'))
      return false;
  return true;
}

plan build_plan(std::uint64_t seed, bool oracle_mode,
                const std::string &test_schema,
                const catalog_snapshot *catalog,
                bool open_gauss_mode)
{
  plan p;
  p.oracle_mode = oracle_mode;
  p.open_gauss_mode = open_gauss_mode;
  const std::string h = hex_seed(seed);
  p.test_schema = test_schema.empty() ? "sqlsmith_pt_" + h : test_schema;
  if (!valid_test_schema(p.test_schema))
    throw std::invalid_argument("invalid test schema identifier");

  std::mt19937_64 rng(seed);
  std::uniform_int_distribution<int> fn_count(1, 2);

  const std::vector<planned_member> fn_menu = {
    {"f_int", "integer", "integer", false},
    {"f_txt", "varchar", "varchar", false},
    {"f_num", "number", "number", false}
  };

  std::vector<planned_member> members;
  int nfn = fn_count(rng);
  std::vector<size_t> order(fn_menu.size());
  std::iota(order.begin(), order.end(), 0);
  std::shuffle(order.begin(), order.end(), rng);
  for (int i = 0; i < nfn && i < static_cast<int>(order.size()); ++i)
    members.push_back(fn_menu[order[i]]);
  members.push_back({"p_noarg", "", "", true});
  members.push_back({"p_int", "integer", "", true});
  members.push_back({"p_txt", "varchar2", "", true});

  add_schema_and_table(p, oracle_mode, h);
  std::string table_ident = p.objects[1].ident;
  std::string prefix = "pt" + h;

  if (oracle_mode) {
    created_object fn;
    fn.kind = "function";
    fn.ident = p.test_schema + "." + prefix + "_sf";
    fn.ddl = "create or replace function " + fn.ident +
             "(x integer) return integer as begin return x; end;";
    fn.drop_sql = "drop function if exists " + fn.ident;
    p.objects.push_back(fn);

    created_object proc;
    proc.kind = "procedure";
    proc.ident = p.test_schema + "." + prefix + "_sp";
    proc.ddl = "create or replace procedure " + proc.ident +
               "(x integer) as begin null; end;";
    proc.drop_sql = "drop procedure if exists " + proc.ident;
    p.objects.push_back(proc);
  } else if (open_gauss_mode) {
    std::string fn_ident = p.test_schema + "." + prefix + "_sf";
    created_object fn;
    fn.kind = "function";
    fn.ident = fn_ident;
    fn.ddl = "create function " + fn_ident +
             "(integer) returns integer language plpgsql as "
             "$$ begin return $1; end $$";
    fn.drop_sql = "drop function if exists " + fn_ident + "(integer)";
    p.objects.push_back(fn);

    std::string proc_ident = p.test_schema + "." + prefix + "_sp";
    created_object proc;
    proc.kind = "procedure";
    proc.ident = proc_ident;
    proc.ddl = "create procedure " + proc_ident +
               "(x integer) as begin null; end;";
    proc.drop_sql = "drop procedure if exists " + proc_ident + "(integer)";
    p.objects.push_back(proc);

    std::string trgf = p.test_schema + "." + prefix + "_trgf";
    created_object tf;
    tf.kind = "trigger_function";
    tf.ident = trgf;
    tf.ddl = "create function " + trgf +
             "() returns trigger language plpgsql as $$ "
             "begin new.v := new.v + 1; return new; end $$";
    tf.drop_sql = "drop function if exists " + trgf + "()";
    p.objects.push_back(tf);

    created_object trg;
    trg.kind = "trigger";
    trg.ident = p.test_schema + "." + prefix + "_trg";
    trg.ddl = "create trigger " + prefix + "_trg before insert on " +
              table_ident + " for each row execute procedure " + trgf + "()";
    trg.drop_sql = "drop trigger if exists " + prefix + "_trg on " + table_ident;
    p.objects.push_back(trg);
  } else {
    std::string fn_ident = p.test_schema + "." + prefix + "_sf";
    created_object fn;
    fn.kind = "function";
    fn.ident = fn_ident;
    fn.ddl = pg_function_ddl(fn_ident, "integer", "integer");
    fn.drop_sql = "drop function if exists " + fn_ident;
    p.objects.push_back(fn);

    std::string proc_ident = p.test_schema + "." + prefix + "_sp";
    created_object proc;
    proc.kind = "procedure";
    proc.ident = proc_ident;
    proc.ddl = pg_procedure_ddl(proc_ident, "integer");
    proc.drop_sql = "drop procedure if exists " + proc_ident;
    p.objects.push_back(proc);
  }

  if (oracle_mode) {
    std::string pkg = prefix + "_pkg";
    created_object obj;
    obj.kind = "package";
    obj.ident = p.test_schema + "." + pkg;
    obj.ddl = oracle_package_ddl(p.test_schema, pkg, members);
    obj.drop_sql = "drop package if exists " + obj.ident;
    p.objects.push_back(obj);

    created_object typ;
    typ.kind = "type";
    typ.ident = p.test_schema + "." + prefix + "_obj";
    typ.ddl = "create or replace type " + typ.ident +
              " as object (v integer);"
              " create or replace type body " + typ.ident +
              " as member function f return integer is begin return v; end; end;";
    typ.drop_sql = "drop type if exists " + typ.ident;
    p.objects.push_back(typ);
  } else if (!open_gauss_mode) {
    std::string trgf = p.test_schema + "." + prefix + "_trgf";
    created_object tf;
    tf.kind = "trigger_function";
    tf.ident = trgf;
    tf.ddl = "create function " + trgf +
             "() returns trigger language plpgsql as $$ "
             "begin new.v := new.v + 1; return new; end $$;";
    tf.drop_sql = "drop function if exists " + trgf;
    p.objects.push_back(tf);

    created_object trg;
    trg.kind = "trigger";
    trg.ident = p.test_schema + "." + prefix + "_trg";
    trg.ddl = "create trigger " + prefix + "_trg before insert on " +
              table_ident + " for each row execute function " + trgf + "()";
    trg.drop_sql = "drop trigger if exists " + prefix + "_trg on " + table_ident;
    p.objects.push_back(trg);
  }

  // Design phase pre_test: relational base fixtures (TPC-C style) and
  // catalog-driven random CREATE/INSERT tables.  These are appended after the
  // fixed contract objects above so existing scenario identifiers stay stable.
  add_tpcc_fixtures(p, oracle_mode, h, open_gauss_mode);
  std::mt19937_64 fixture_rng(seed ^ 0x9e3779b97f4a7c15ULL);
  add_random_table_fixtures(p, oracle_mode, catalog, h, fixture_rng,
                            open_gauss_mode);
  if (!oracle_mode)
    add_large_fixture(p, h);

  return p;
}

std::vector<std::string> cleanup_sql(const plan &p)
{
  std::vector<std::string> drops;
  for (const auto &obj : p.objects)
    if (obj.kind != "schema")
      drops.push_back(obj.drop_sql);
  drops.push_back("drop schema if exists " + p.test_schema + " cascade");
  return drops;
}

bool requested(int argc, char *argv[])
{
  for (int i = 1; i < argc; ++i) {
    std::string opt = argv[i];
    if (opt.rfind("--pre-test", 0) == 0)
      return true;
  }
  return false;
}

std::string option_value(int argc, char *argv[])
{
  for (int i = 1; i < argc; ++i) {
    std::string opt = argv[i];
    if (opt.rfind("--pre-test", 0) == 0 && opt.size() > 10 && opt[10] == '=')
      return opt.substr(11);
  }
  return "";
}

result run(std::uint64_t seed, bool oracle_mode,
           const std::string &test_schema,
           const std::function<void(const std::string &stmt)> &execute,
           const std::function<void(const std::string &nsp)> &refresh,
           const catalog_snapshot *catalog,
           bool open_gauss_mode)
{
  result res;
  res.seed = seed;
  plan p = build_plan(seed, oracle_mode, test_schema, catalog,
                      open_gauss_mode);
  res.test_schema = p.test_schema;

  // CREATE without IF NOT EXISTS is the ownership proof. A failed CREATE
  // (duplicate name, permissions, or lost connection) must never trigger
  // subsequent writes or a schema DROP.
  if (p.objects.empty() || p.objects.front().kind != "schema")
    throw std::logic_error("pre_test plan lacks its initial schema");
  const auto &schema_obj = p.objects.front();
  try {
    execute(schema_obj.ddl);
  } catch (const std::exception &e) {
    res.failures.push_back("DDL: " + schema_obj.ddl + " :: " + e.what());
    return res;
  }
  res.active = true;
  res.created.push_back(schema_obj);

  for (size_t i = 1; i < p.objects.size(); ++i) {
    const auto &obj = p.objects[i];
    try {
      execute(obj.ddl);
      res.created.push_back(obj);
    } catch (const std::exception &e) {
      res.failures.push_back("DDL: " + obj.ddl + " :: " + e.what());
      return res;
    }
  }

  if (refresh) {
    try {
      refresh(res.test_schema);
    } catch (const std::exception &e) {
      res.failures.push_back("refresh: " + res.test_schema + " :: " + e.what());
    }
  }
  return res;
}

cleanup_report cleanup_checked(
    const result &r,
    const std::function<void(const std::string &stmt)> &execute)
{
  cleanup_report report;
  if (!r.active)
    return report;
  report.attempted = true;
  try {
    execute("drop schema if exists " + r.test_schema + " cascade");
  } catch (const std::exception &e) {
    report.drop_ok = false;
    report.error = e.what();
    /* cleanup is best-effort; the disposable test DB owns leftovers. */
  }
  return report;
}

std::vector<std::string> reset_fixture_sql(const result &r)
{
  std::vector<std::string> deletes;
  std::vector<std::string> inserts;
  std::set<std::string> seen;
  for (auto it = r.created.rbegin(); it != r.created.rend(); ++it) {
    if (it->kind != "fixture_dml")
      continue;
    if (!seen.insert(it->ident).second)
      continue;
    if (!it->ident.empty())
      deletes.push_back("delete from " + it->ident);
  }
  for (const auto &obj : r.created) {
    if (obj.kind == "fixture_dml" && !obj.ddl.empty())
      inserts.push_back(obj.ddl);
  }
  std::vector<std::string> stmts;
  stmts.reserve(deletes.size() + inserts.size());
  stmts.insert(stmts.end(), deletes.begin(), deletes.end());
  stmts.insert(stmts.end(), inserts.begin(), inserts.end());
  return stmts;
}

reset_report reset_fixtures(
    const result &r,
    const std::function<void(const std::string &stmt)> &execute)
{
  reset_report report;
  if (!r.active)
    return report;
  report.attempted = true;
  for (const auto &stmt : reset_fixture_sql(r)) {
    ++report.statements;
    try {
      execute(stmt);
    } catch (const std::exception &e) {
      report.ok = false;
      report.error = e.what();
      break;
    }
  }
  return report;
}

void cleanup(const result &r,
             const std::function<void(const std::string &stmt)> &execute)
{
  (void)cleanup_checked(r, execute);
}

} // namespace live_pretest