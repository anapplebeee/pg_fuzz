/// @file
/// @brief Directed high-risk scenario/lifecycle productions.

#include "scenario_prods.hh"

#include <random>
#include <sstream>
#include <string>
#include <vector>

#include "prod.hh"
#include "random.hh"
#include "relmodel.hh"
#include "schema.hh"
#include "result_verify.hh"

using namespace std;

namespace scenario_prods {
namespace {

int rnd_int(int lo, int hi)
{
  if (lo >= hi)
    return lo;
  std::uniform_int_distribution<int> dist(lo, hi);
  return dist(smith::rng);
}

bool rnd_chance(int num, int den)
{
  return rnd_int(1, den) <= num;
}

string token(int min_len = 4, int max_len = 8)
{
  static const char alphabet[] = "abcdefghijklmnopqrstuvwxyz0123456789";
  int len = rnd_int(min_len, max_len);
  string out;
  for (int i = 0; i < len; ++i)
    out += alphabet[rnd_int(0, static_cast<int>(sizeof(alphabet)) - 2)];
  return out;
}

string unique_name(const char *prefix)
{
  return string(prefix) + "_" + token(6, 10);
}

bool oracle_syntax(struct scope *s)
{
  return s && s->schema && s->schema->generator &&
         s->schema->generator->oracle_mode();
}

struct text_result_prod : prod {
  string text;
  bool checked = false;
  string kind = "execution_only";

  text_result_prod(prod *p, struct scope *s, string sql, bool result_checked,
                   string check_kind) : prod(p), text(std::move(sql)),
                                        checked(result_checked),
                                        kind(std::move(check_kind)) {
    scope = s;
  }
  bool result_checked() const override { return checked; }
  string check_kind() const override { return kind; }
  void out(ostream &out) override { out << text; }
};

string dual_suffix(struct scope *s)
{
  return oracle_syntax(s) ? " from dual" : "";
}

// Only ordinary run-owned tables with comparable integer columns qualify.
// No arbitrary existing user relation, volatile call, LIMIT, or DML enters
// this bounded initial metamorphic oracle.
struct count_column {
  table *rel;
  column *col;
};

vector<count_column> count_columns(struct scope *s)
{
  vector<count_column> out;
  if (!s || !s->schema || s->schema->active_test_schema.empty())
    return out;
  for (auto &t : s->schema->tables) {
    if (!t.is_base_table || t.schema != s->schema->active_test_schema)
      continue;
    for (auto &c : t.columns()) {
      if (!c.type || c.type->pseudo)
        continue;
      const string name = schema::base_type_name(c.type->name);
      if (name == "int2" || name == "int4" || name == "int8")
        out.push_back({&t, &c});
    }
  }
  return out;
}

struct count_result_prod : text_result_prod {
  count_result_prod(struct scope *s, string sql, string check_kind)
      : text_result_prod(nullptr, s, std::move(sql), true,
                         std::move(check_kind)) {}
  result_contract_kind result_contract() const override {
    return result_contract_kind::equivalent_counts;
  }
};

shared_ptr<prod> make_count_oracle(struct scope *s, result_verify::count_oracle kind)
{
  auto available = count_columns(s);
  if (available.empty())
    throw std::runtime_error("count oracle requires a run-owned integer column");
  auto picked = available[rnd_int(0, static_cast<int>(available.size()) - 1)];
  string col = s->schema->generator->render_column_name(picked.col->name);
  static const char *ops[] = {" = ", " <> ", " < ", " <= ", " > ", " >= "};
  string cmp = col + ops[rnd_int(0,5)] + to_string(rnd_int(-100,100));
  string predicate;
  switch (rnd_int(0,5)) {
    case 0: predicate = col + " is null"; break;
    case 1: predicate = col + " is not null"; break;
    case 2: predicate = "not (" + cmp + ")"; break;
    case 3: predicate = "(" + cmp + ") or " + col + " is null"; break;
    default: predicate = cmp; break;
  }
  return make_shared<count_result_prod>(s,
      result_verify::count_oracle_sql(picked.rel->ident(), predicate,
                                      oracle_syntax(s), kind),
      kind == result_verify::count_oracle::norec
          ? "norec_count_pair" : "tlp_count_pair");
}

} // namespace

bool count_oracle_available(struct scope *s)
{
  return !count_columns(s).empty();
}

shared_ptr<prod> make_select_norec_count(struct scope *s)
{
  return make_count_oracle(s, result_verify::count_oracle::norec);
}

shared_ptr<prod> make_select_tlp_count(struct scope *s)
{
  return make_count_oracle(s, result_verify::count_oracle::tlp);
}

shared_ptr<prod> make_select_typed_literal(struct scope *s)
{
  int which = rnd_int(0, 4);
  string lit;
  if (which == 0)
    lit = "date '2024-01-" + string("0") + to_string(rnd_int(1, 9)) + "'";
  else if (which == 1)
    lit = "timestamp '2024-01-" + string("0") + to_string(rnd_int(1, 9)) +
          " " + string("0") + to_string(rnd_int(0, 9)) + ":04:05'";
  else if (which == 2)
    lit = "timestamptz '2024-01-" + string("0") + to_string(rnd_int(1, 9)) +
          " 03:04:05+00'";
  else if (which == 3)
    lit = "time '1" + to_string(rnd_int(0, 9)) + ":" +
          string("0") + to_string(rnd_int(0, 9)) + ":00'";
  else
    lit = "timetz '1" + to_string(rnd_int(0, 9)) + ":" +
          string("0") + to_string(rnd_int(0, 9)) + ":00+00'";
  string sql = "select case when " + lit + " = " + lit +
               " then 1 else 0 end" + dual_suffix(s);
  return make_shared<text_result_prod>((prod *)0, s, sql, true,
                                       "deterministic");
}

shared_ptr<prod> make_select_array_constructor(struct scope *s)
{
  int which = rnd_int(0, 2);
  string body;
  if (which == 0) {
    int n = rnd_int(1, 4);
    string arr;
    for (int i = 0; i < n; ++i) {
      if (i)
        arr += ", ";
      arr += to_string(rnd_int(-100, 100));
    }
    body = "array_length(array[" + arr + "], 1) = " + to_string(n);
  } else if (which == 1) {
    int n = rnd_int(2, 4);
    string q;
    for (int i = 0; i < n; ++i) {
      if (i)
        q += " union all ";
      q += "select " + to_string(rnd_int(-100, 100));
    }
    body = "array_length(array(" + q + "), 1) = " + to_string(n);
  } else {
    int r = rnd_int(1, 3);
    int c = rnd_int(2, 4);
    string row;
    for (int j = 0; j < c; ++j) {
      if (j)
        row += ", ";
      row += to_string(rnd_int(-9, 9));
    }
    string arr;
    for (int i = 0; i < r; ++i) {
      if (i)
        arr += ", ";
      arr += "array[" + row + "]";
    }
    body = "cardinality(array[" + arr + "]) = " + to_string(r * c);
  }
  string sql = "select case when " + body + " then 1 else 0 end" +
               dual_suffix(s);
  return make_shared<text_result_prod>((prod *)0, s, sql, true,
                                       "deterministic");
}

shared_ptr<prod> make_do_plpgsql_lifecycle(struct scope *s)
{
  int k = rnd_int(-1000, 1000);
  int kind = rnd_int(0, 3);
  string trap;
  string cond;
  if (kind == 0) {
    trap = "perform 1 / 0";
    cond = "division_by_zero";
  } else if (kind == 1) {
    trap = "perform cast('not_an_int' as integer)";
    cond = "invalid_text_representation";
  } else if (kind == 2) {
    trap = "raise exception using errcode = '23505'";
    cond = "unique_violation";
  } else {
    trap = "raise numeric_value_out_of_range";
    cond = "numeric_value_out_of_range";
  }
  ostringstream sql;
  sql << "DO $sqlsmith$ DECLARE v integer; t text; BEGIN "
      << "EXECUTE 'select " << k << "' INTO v; "
      << "IF v <> " << k << " THEN RAISE EXCEPTION 'mismatch'; END IF; "
      << "IF t IS NOT NULL THEN RAISE EXCEPTION 'unexpected text'; END IF; "
      << "BEGIN " << trap << "; EXCEPTION WHEN " << cond
      << " THEN NULL; END; "
      << "END $sqlsmith$;";
  return make_shared<text_result_prod>((prod *)0, s, sql.str(), false,
                                       "execution_only");
}

shared_ptr<prod> make_create_dependency_lifecycle(struct scope *s)
{
  string t = unique_name("pf_life_t");
  string i = unique_name("pf_life_i");
  string v = unique_name("pf_life_v");
  int n = rnd_int(1, 3);
  int first_id = rnd_int(1, 100);
  ostringstream sql;
  sql << "create table " << t
      << " (id integer not null, payload text, n numeric); "
      << "create index " << i << " on " << t << " (id); "
      << "create view " << v << " as select id, payload from " << t
      << " where id >= 0; ";
  sql << "insert into " << t << " (id, payload, n) values ";
  for (int row = 0; row < n; ++row) {
    if (row)
      sql << ", ";
    sql << "(" << first_id + row << ", '" << token(2, 8) << "', "
        << rnd_int(0, 99) << ".5)";
  }
  sql << "; ";
  if (rnd_chance(1, 2))
    sql << "alter table " << t << " add column extra integer; ";
  sql << "update " << t << " set payload = '" << token(2, 8)
      << "' where id = " << first_id << "; ";
  sql << "select case when count(*) = " << n << " then 1 else 0 end from "
      << v << "; ";
  sql << "drop view " << v << "; drop table " << t << " cascade;";
  return make_shared<text_result_prod>((prod *)0, s, sql.str(), false,
                                       "execution_only");
}

shared_ptr<prod> make_oracle_lob_raw_type_lifecycle(struct scope *s)
{
  int raw_bytes = rnd_int(1, 4);
  string hex;
  for (int i = 0; i < raw_bytes; ++i) {
    static const char digits[] = "0123456789ABCDEF";
    hex += digits[rnd_int(0, 15)];
    hex += digits[rnd_int(0, 15)];
  }
  string text = token(1, 8);
  string day = to_string(rnd_int(1, 9));
  bool null_blob = rnd_chance(1, 2);
  ostringstream sql;
  sql << "declare v_raw raw(8); v_long long raw; v_blob blob; "
      << "v_nclob nclob; v_ltz timestamp with local time zone; "
      << "exc exception; begin "
      << "begin "
      << "v_raw := cast('" << hex << "' as raw(8)); "
      << "v_long := cast('" << hex << "' as long raw); "
      << "v_blob := " << (null_blob ? "cast(null as blob)"
                                    : "cast('" + text + "' as blob)") << "; "
      << "v_nclob := cast('" << text << "' as nclob); "
      << "v_ltz := cast('2024-01-0" << day
      << " 00:00:00' as timestamp with local time zone); "
      << "if v_raw is null or v_long is null or v_nclob is null or "
      << "v_ltz is null then raise exc; end if; "
      << "exception when others then raise; end; "
      << "end; select 1 from dual;";
  return make_shared<text_result_prod>((prod *)0, s, sql.str(), true,
                                       "binary_exact");
}

} // namespace scenario_prods