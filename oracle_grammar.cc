/// @file
/// @brief Oracle-only statement families, appended by ivory_oracle_generator.

#include "grammar_ext.hh"

#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "expr.hh"
#include "prod.hh"
#include "random.hh"
#include "schema.hh"

using namespace std;

namespace {

int oracle_int(int lo, int hi)
{
  std::uniform_int_distribution<int> dist(lo, hi);
  return dist(smith::rng);
}

string oracle_token()
{
  static const char alphabet[] = "abcdefghijklmnopqrstuvwxyz0123456789";
  string result;
  int len = oracle_int(4, 8);
  for (int i = 0; i < len; ++i)
    result += alphabet[oracle_int(0, static_cast<int>(sizeof(alphabet)) - 2)];
  return result;
}

string oracle_name(scope *s, const char *prefix)
{
  return s->stmt_uid(prefix) + "_" + to_string(oracle_int(0, 999999));
}

string oracle_pick(const vector<string> &choices)
{
  return choices[oracle_int(0, static_cast<int>(choices.size()) - 1)];
}

string oracle_select(const vector<string> &exprs)
{
  ostringstream out;
  out << "select ";
  for (size_t i = 0; i < exprs.size(); ++i) {
    if (i)
      out << ", ";
    out << exprs[i];
  }
  out << " from dual";
  return out.str();
}

string oracle_date_literal()
{
  return oracle_pick({"2024-01-02", "2025-06-15", "2026-12-26", "2023-02-28"});
}

string oracle_timestamp_literal()
{
  return oracle_pick({"2024-01-02 03:04:05", "2025-06-15 11:22:33",
                      "2026-12-26 23:59:58"});
}

struct oracle_package_stmt : prod {
  string text;
  oracle_package_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = oracle_name(s, "sqlsmith_pkg");
    int k = oracle_int(1, 99);
    ostringstream out;
    out << "create ";
    if (d6() > 2)
      out << "or replace ";
    out << "package " << name << " as ";
    switch (d6() % 3) {
    case 0:
      out << "function f return number;";
      break;
    case 1:
      out << "gv integer := " << k << "; function f return integer;";
      break;
    default:
      out << "procedure p(x integer); function f return integer;";
      break;
    }
    out << " end;";
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_package_body_stmt : prod {
  string text;
  oracle_package_body_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = oracle_name(s, "sqlsmith_pkgb");
    int k = oracle_int(1, 99);
    ostringstream out;
    out << "create or replace package " << name
        << " as function f return integer; end;";
    out << " create or replace package body " << name
        << " as function f return integer " << (d6() % 2 ? "as" : "is")
        << " begin return " << k << "; end; end;";
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct alter_package_stmt : prod {
  string text;
  alter_package_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = oracle_name(s, "sqlsmith_pkg_alt");
    ostringstream out;
    out << "create package " << name
        << " as function f return number; end;";
    if (d6() > 2)
      out << " alter package " << name << " noneditionable";
    else
      out << " alter package " << name << " rename to "
          << oracle_name(s, "sqlsmith_pkg_ren");
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_type_body_stmt : prod {
  string text;
  oracle_type_body_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = oracle_name(s, "sqlsmith_objt");
    ostringstream out;
    out << "create ";
    if (d6() > 2)
      out << "or replace ";
    out << "type " << name;
    if (d6() % 2) {
      out << " as object (v integer);"
          << " create ";
      if (d6() > 2)
        out << "or replace ";
      out << "type body " << name
          << " as member function f return integer is begin return v; end; end;";
    } else {
      out << " as object (v integer, member function f(x integer) return integer,"
          << " member procedure p);"
          << " create ";
      if (d6() > 2)
        out << "or replace ";
      out << "type body " << name
          << " as member function f(x integer) return integer is"
          << " begin return v + x; end;"
          << " member procedure p is begin null; end; end;";
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

string oracle_call_arg_literal(sqltype *t)
{
  string n = t ? schema::base_type_name(t->name) : "";
  if (n == "int2" || n == "int4" || n == "int8" || n == "float4" ||
      n == "float8" || n == "numeric" || n == "number" || n == "oid")
    return to_string(oracle_int(0, 99));
  if (n == "bool")
    return d6() % 2 ? "true" : "false";
  if (n == "date")
    return "date '" + oracle_date_literal() + "'";
  if (n == "timestamp")
    return "timestamp '" + oracle_timestamp_literal() + "'";
  if (n == "timestamptz")
    return "timestamptz '" + oracle_timestamp_literal() + " +00'";
  if (n == "bytea" || n == "raw" || n == "blob")
    return "utl_raw.cast_to_raw('abc')";
  if (n == "text" || n == "varchar" || n == "bpchar" || n == "name" ||
      n == "varchar2" || n == "nvarchar2" || n == "char" || n == "clob" ||
      n == "oravarcharbyte" || n == "oravarchar")
    return "'" + oracle_token() + "'";
  return "null";
}

bool oracle_available_always(struct scope *) { return true; }

bool available_package_proc(struct scope *s)
{
  return s && s->schema && !s->schema->package_procedures.empty();
}

struct oracle_package_call_stmt : prod {
  package_proc *pp = 0;
  vector<string> parms;
  oracle_package_call_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    if (s->schema->package_procedures.empty())
      throw runtime_error("no package procedures loaded");
    pp = &random_pick(s->schema->package_procedures);
    for (auto *at : pp->argtypes)
      parms.push_back(oracle_call_arg_literal(at));
  }
  virtual void out(ostream &out) {
    out << "call " << pp->ident() << "(";
    for (size_t i = 0; i < parms.size(); ++i) {
      if (i)
        out << ", ";
      out << "cast(" << parms[i] << " as " << pp->argtypes[i]->name << ")";
    }
    out << ")";
  }
};

struct oracle_plsql_block_stmt : prod {
  string text;
  oracle_plsql_block_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    ostringstream out;
    int a = oracle_int(0, 20), b = oracle_int(1, 13);
    if (d6() > 2) {
      out << "declare v integer := " << a
          << "; begin v := v + " << b
          << "; if v > 3 then v := v - 1; elsif v = 0 then v := 1;"
          << " else v := v + 1; end if;"
          << " exception when others then null; end;";
    } else if (d6() > 2) {
      out << "begin for i in 1.." << (b % 5 + 1)
          << " loop null; end loop; end;";
    } else {
      out << "declare v integer := " << a
          << "; begin while v > 0 loop v := v - 1; end loop; end;";
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_plsql_cursor_stmt : prod {
  string text;
  oracle_plsql_cursor_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int k = oracle_int(1, 99);
    ostringstream cur;
    switch (d6() % 4) {
    case 0:
      cur << "declare cursor c1 is select " << k
          << " as x from dual; begin for r in c1 loop null; end loop; end;";
      break;
    case 1:
      cur << "declare cursor c1 is select " << k
          << " as x from dual union all select " << (k + 12)
          << " as x from dual; begin for r in c1 loop null; end loop; end;";
      break;
    case 2:
      cur << "declare cursor c1(p integer) is select p as x from dual;"
          << " begin for r in c1(" << k << ") loop null; end loop; end;";
      break;
    default:
      cur << "declare c cursor is select " << k
          << " as x from dual; v integer; begin open c; fetch c into v;"
          << " close c; end;";
      break;
    }
    text = cur.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_function_stmt : prod {
  string text;
  oracle_function_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    ostringstream out;
    string name = oracle_name(s, "sqlsmith_ofn");
    int k = oracle_int(0, 99);
    string clause = d6() % 2 ? "as" : "is";
    if (d6() > 2) {
      out << "create ";
      if (d6() > 2)
        out << "or replace ";
      out << "function " << name << " return integer " << clause
          << " begin return " << k << "; end;";
    } else if (d6() > 2) {
      out << "create or replace function " << name
          << "(x integer) return integer " << clause << " begin return x + "
          << k << "; end;";
    } else {
      out << "create or replace function " << name
          << "(x integer, y integer) return integer " << clause
          << " begin return x * y + " << k << "; end;";
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_procedure_stmt : prod {
  string text;
  oracle_procedure_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    ostringstream out;
    string name = oracle_name(s, "sqlsmith_opro");
    out << "create or replace procedure " << name;
    switch (d6() % 3) {
    case 0:
      out << "(x integer)";
      break;
    case 1:
      out << "(x in integer)";
      break;
    default:
      out << "(x integer, y varchar2)";
      break;
    }
    out << (d6() % 2 ? " as" : " is") << " begin null; end;";
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_package_overload_stmt : prod {
  string text;
  oracle_package_overload_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = oracle_name(s, "sqlsmith_pkgo");
    int k = oracle_int(0, 99);
    ostringstream out;
    out << "create or replace package " << name
        << " as function f(x integer) return integer;"
        << " function f(x varchar2) return varchar2;"
        << " procedure p(x integer); end;"
        << " create or replace package body " << name
        << " as function f(x integer) return integer as begin return x + "
        << k << "; end;"
        << " function f(x varchar2) return varchar2 as begin return x; end;"
        << " procedure p(x integer) as begin null; end; end;";
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_select_into_stmt : prod {
  string text;
  oracle_select_into_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    ostringstream out;
    int k = oracle_int(0, 99);
    string tok = oracle_token();
    if (d6() % 2) {
      out << "declare v integer; begin select " << k
          << " into v from dual";
      if (d6() > 2)
        out << " where " << k << " = " << (k + 1);
      out << "; exception when no_data_found then null; end;";
    } else {
      out << "declare a integer; b varchar2(20); begin select " << k
          << ", '" << tok << "' into a, b from dual";
      if (d6() > 2)
        out << " where " << k << " = " << (k + 1);
      out << "; exception when no_data_found then null; end;";
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_dual_select_stmt : prod {
  string text;
  oracle_dual_select_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    ostringstream out;
    int k = oracle_int(0, 99);
    string tok = oracle_token();
    string date = oracle_date_literal();
    string ts = oracle_timestamp_literal();
    switch (d6() % 6) {
    case 0:
      out << "select rownum, sysdate, systimestamp from dual"
          << " where rownum <= " << (k % 5 + 1);
      break;
    case 1:
      out << "select nvl(cast(null as integer), " << k
          << "), decode(" << k << ", 0, 'a', 'b'), to_char(" << k
          << "), to_number('" << k << "') from dual";
      break;
    case 2:
      out << "select cast(" << k << " as number(10,2)),"
          << " cast('" << tok << "' as varchar2(10)) from dual";
      break;
    case 3:
      out << "select rownum from dual where exists"
          << " (select " << k << " from dual)";
      break;
    case 4:
      out << "select nvl2(cast(null as integer), 'a', 'b'),"
          << " regexp_like('abc" << k << "', '[0-9]+'),"
          << " extract(year from date '" << date << "'), vsize('" << tok
          << "') from dual";
      break;
    default:
      out << "select to_date('" << date << "', 'YYYY-MM-DD'),"
          << " to_timestamp('" << ts << "', 'YYYY-MM-DD HH24:MI:SS'),"
          << " from_tz(timestamp '" << ts << "', 'UTC') from dual";
      break;
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_package_block_stmt : prod {
  package_proc *pp = 0;
  vector<string> parms;
  oracle_package_block_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    if (s->schema->package_procedures.empty())
      throw runtime_error("no package procedures loaded");
    pp = &random_pick(s->schema->package_procedures);
    for (auto *at : pp->argtypes)
      parms.push_back(oracle_call_arg_literal(at));
  }
  virtual void out(ostream &out) {
    out << "begin " << pp->ident() << "(";
    for (size_t i = 0; i < parms.size(); ++i) {
      if (i)
        out << ", ";
      out << "cast(" << parms[i] << " as " << pp->argtypes[i]->name << ")";
    }
    out << "); end;";
  }
};

struct oracle_pkg_random_func_stmt : prod {
  string text;
  oracle_pkg_random_func_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int a = oracle_int(1, 500);
    int b = oracle_int(a + 1, a + 500);
    int len = oracle_int(1, 24);
    string opt1 = oracle_pick({"U", "L", "X", "A"});
    string opt2 = oracle_pick({"U", "L", "X", "A"});
    vector<string> exprs;
    switch (d6() % 5) {
    case 0:
      exprs = {"dbms_random.normal()", "dbms_random.random()",
               "dbms_random.value()"};
      break;
    case 1:
      exprs = {"dbms_random.value(" + to_string(a) + ", " + to_string(b) + ")",
               "cast(dbms_random.value(" + to_string(a) + ", " + to_string(b) +
                 ") as number(10,2))"};
      break;
    case 2:
      exprs = {"dbms_random.string('" + opt1 + "', " + to_string(len) + ")",
               "dbms_random.string('" + opt2 + "', " +
                 to_string(oracle_int(1, 24)) + ")"};
      break;
    case 3:
      exprs = {"dbms_random.normal()",
               "dbms_random.string('" + opt1 + "', " + to_string(len) + ")",
               "dbms_random.value(" + to_string(a) + ", " + to_string(b) + ")"};
      break;
    default:
      exprs = {"dbms_random.random()", "dbms_random.value()",
               "dbms_random.value(" + to_string(a) + ", " + to_string(b) + ")"};
      break;
    }
    text = oracle_select(exprs);
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_pkg_diag_func_stmt : prod {
  string text;
  oracle_pkg_diag_func_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string w1 = oracle_pick({"alpha", "beta", "gamma", "sqlsmith", "oracle"});
    string w2 = oracle_pick({"delta", "eps", "zeta", "omega", "theta"});
    string url = oracle_pick({"http://x y/z?a=b&c=d",
                              "https://a b/c?k=v&m=n",
                              "http://example.test/a b?x=1"});
    string esc = oracle_pick({"http://x%20y/z%3Fa%3Db", "a%2Fb",
                              "hello%20world"});
    vector<string> exprs;
    switch (d6() % 4) {
    case 0:
      exprs = {"dbms_utility.format_error_backtrace()",
               "dbms_utility.format_error_stack()",
               "dbms_utility.format_call_stack()"};
      break;
    case 1:
      exprs = {"utl_match.edit_distance('" + w1 + "', '" + w2 + "')",
               "utl_match.edit_distance_similarity('" + w1 + "', '" + w2 + "')",
               "utl_match.jaro_winkler('" + w1 + "', '" + w2 + "')",
               "utl_match.jaro_winkler_similarity('" + w1 + "', '" + w2 + "')"};
      break;
    case 2:
      exprs = {"utl_url.escape('" + url + "', true, 'UTF8')",
               "utl_url.escape('" + url + "', false)",
               "utl_url.unescape('" + esc + "', 'UTF8')",
               "utl_url.unescape('" + esc + "')"};
      break;
    default:
      exprs = {"dbms_utility.format_error_backtrace()",
               "utl_match.edit_distance('" + w1 + "', '" + w2 + "')",
               "utl_match.jaro_winkler('" + w1 + "', '" + w2 + "')",
               "utl_url.escape('" + url + "', true, 'UTF8')",
               "utl_url.unescape('" + esc + "', 'UTF8')"};
      break;
    }
    text = oracle_select(exprs);
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_pkg_raw_func_stmt : prod {
  string text;
  oracle_pkg_raw_func_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string val = oracle_pick({"abc", "sqlsmith", "oracle", "raw_value"});
    vector<string> exprs;
    switch (d6() % 3) {
    case 0:
      exprs = {"utl_raw.cast_to_raw('" + val + "')"};
      break;
    case 1:
      exprs = {"utl_encode.base64_encode(utl_raw.cast_to_raw('" + val + "'))"};
      break;
    default:
      exprs = {"utl_raw.cast_to_raw('" + val + "')",
               "utl_encode.base64_encode(utl_raw.cast_to_raw('" + val + "'))",
               "utl_encode.base64_decode(utl_encode.base64_encode("
               "utl_raw.cast_to_raw('" + val + "')))"};
      break;
    }
    text = oracle_select(exprs);
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_pkg_safe_call_stmt : prod {
  string text;
  oracle_pkg_safe_call_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string tok = oracle_token();
    int k = oracle_int(1, 10000);
    vector<string> calls = {
      "dbms_output.enable(" + to_string(k) + ")",
      "dbms_output.disable()",
      "dbms_output.put_line('" + tok + "')",
      "dbms_output.put('" + tok + "')",
      "dbms_output.new_line()",
      "dbms_random.initialize(" + to_string(k) + ")",
      "dbms_random.seed(cast(" + to_string(k) + " as number))",
      "dbms_random.seed(cast('" + tok + "' as varchar2(12)))",
      "dbms_random.terminate()",
      "dbms_session.set_context('sqlsmith_ns', 'attr_" + tok + "', '" + tok + "')",
      "dbms_session.clear_context('sqlsmith_ns', 'attr_" + tok + "')",
      "dbms_session.clear_all_context('sqlsmith_ns')",
      "dbms_session.reset_package()",
      "dbms_lock.sleep(0)",
      "utl_file.fclose_all()",
      "dbms_scheduler.purge_log(0)",
      "dbms_transaction.read_only()",
      "dbms_transaction.read_write()"
    };
    text = "call " + oracle_pick(calls);
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_pkg_state_block_stmt : prod {
  string text;
  oracle_pkg_state_block_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string tok = oracle_token();
    int hour = oracle_int(0, 23);
    int k = oracle_int(100, 5000);
    ostringstream out;
    switch (d6() % 6) {
    case 0:
      out << "declare line text; st integer; begin dbms_output.enable(" << k
          << "); dbms_output.put_line('" << tok
          << "'); dbms_output.get_line(line, st); dbms_output.disable(); end;";
      break;
    case 1:
      out << "declare l text[]; n integer := 2; begin dbms_output.enable(" << k
          << "); dbms_output.put_line('" << tok
          << "'); dbms_output.put_line('" << tok
          << "_2'); dbms_output.get_lines(l, n); dbms_output.disable(); end;";
      break;
    case 2:
      out << "declare h text; r int; begin dbms_lock.allocate_unique("
          << "'sqlsmith_lock_" << tok << "', h); r := dbms_lock.request(h, 4, 0);"
          << " r := dbms_lock.release(h); end;";
      break;
    case 3:
      out << "declare d timestamptz; begin "
          << "dbms_scheduler.evaluate_calendar_string("
          << "'FREQ=DAILY;BYHOUR=" << hour << "', "
          << "timestamptz '2024-01-01 00:00:00+00', "
          << "timestamptz '2024-01-01 00:00:00+00', d); end;";
      break;
    case 4:
      out << "declare f utl_file.file_type; b boolean; begin b := "
          << "utl_file.is_open(f); utl_file.fclose_all(); end;";
      break;
    default:
      out << "begin dbms_session.set_context('sqlsmith_ns', 'attr_" << tok
          << "', '" << tok << "'); dbms_session.clear_context('sqlsmith_ns',"
          << " 'attr_" << tok << "'); dbms_session.reset_package(); end;";
      break;
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_func_conversion_stmt : prod {
  string text;
  oracle_func_conversion_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int k = oracle_int(0, 9999);
    string date = oracle_date_literal();
    string ts = oracle_timestamp_literal();
    vector<string> exprs;
    switch (d6() % 5) {
    case 0:
      exprs = {"to_char(date '" + date + "', 'YYYY-MM-DD')",
               "to_char(cast(" + to_string(k) + " as number))",
               "to_char(timestamp '" + ts + "', 'YYYY-MM-DD HH24:MI:SS')"};
      break;
    case 1:
      exprs = {"to_number('" + to_string(k) + "')", "to_number('3.14')",
               "to_number(cast(" + to_string(k) + " as number))"};
      break;
    case 2:
      exprs = {"to_date('" + date + "', 'YYYY-MM-DD')",
               "to_date('" + date.substr(0, 4) + date.substr(5, 2) +
                 date.substr(8, 2) + "', 'YYYYMMDD')"};
      break;
    case 3:
      exprs = {"to_timestamp('" + ts + "', 'YYYY-MM-DD HH24:MI:SS')",
               "to_timestamp_tz('" + ts +
                 " +00', 'YYYY-MM-DD HH24:MI:SS TZH:TZM')"};
      break;
    default:
      exprs = {"to_date('" + date + "', 'YYYY-MM-DD')",
               "to_char(to_date('" + date + "', 'YYYY-MM-DD'), 'YYYY')",
               "to_timestamp('" + ts + "', 'YYYY-MM-DD HH24:MI:SS')"};
      break;
    }
    text = oracle_select(exprs);
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_func_datetime_tz_stmt : prod {
  string text;
  oracle_func_datetime_tz_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int k1 = oracle_int(1, 12);
    int k2 = oracle_int(1, 24);
    string date = oracle_date_literal();
    string ts = oracle_timestamp_literal();
    vector<string> exprs;
    switch (d6() % 4) {
    case 0:
      exprs = {"trunc(date '" + date + "')",
               "trunc(timestamp '" + ts + "')",
               "next_day(date '" + date + "', 'MONDAY')",
               "next_day(date '" + date + "', 1)",
               "extract(year from date '" + date + "')",
               "extract(month from date '" + date + "')",
               "extract(day from date '" + date + "')"};
      break;
    case 1:
      exprs = {"new_time(timestamp '" + ts + "', 'PST', 'EST')",
               "from_tz(timestamp '" + ts + "', 'UTC')",
               "timezone('UTC', to_timestamp_tz('" + ts +
                 " +00', 'YYYY-MM-DD HH24:MI:SS TZH:TZM'))"};
      break;
    case 2:
      exprs = {"to_yminterval('1-2')",
               "numtoyminterval(" + to_string(k1) + ", 'YEAR')",
               "to_dsinterval('1 02:03:04')",
               "numtodsinterval(" + to_string(k2) + ", 'DAY')",
               "numtodsinterval(" + to_string(k2) + ", 'HOUR')"};
      break;
    default:
      exprs = {"trunc(date '" + date + "')",
               "next_day(date '" + date + "', 'SUNDAY')",
               "from_tz(timestamp '" + ts + "', 'UTC')",
               "numtoyminterval(" + to_string(k1) + ", 'MONTH')",
               "numtodsinterval(" + to_string(k2) + ", 'MINUTE')"};
      break;
    }
    text = oracle_select(exprs);
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_func_regexp_conditional_stmt : prod {
  string text;
  oracle_func_regexp_conditional_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int k = oracle_int(0, 99);
    string word = oracle_pick({"abc123", "xy9z8", "a1b2c3", "hello42"});
    string tok = oracle_token();
    vector<string> exprs;
    switch (d6() % 3) {
    case 0:
      exprs = {"regexp_like('" + word + "', '[0-9]+')",
               "regexp_like('" + word + "', 'A', 'i')",
               "regexp_substr('" + word + "', '[0-9]+')",
               "regexp_substr('" + word + "', '[0-9]+', 1, 1)",
               "regexp_instr('" + word + "', '[0-9]+')",
               "regexp_instr('" + word + "', '[0-9]+', 1, 1)",
               "regexp_replace('" + word + "', '[0-9]+', 'X')",
               "regexp_replace('" + word + "', '[0-9]+', 'X', 1, 0, 'i')",
               "regexp_count('" + word + "', '[0-9]')",
               "regexp_count('" + word + "', '[0-9]', 1, 'i')"};
      break;
    case 1:
      exprs = {"nvl(cast(null as integer), " + to_string(k) + ")",
               "nvl(cast(" + to_string(k) + " as integer), 7)",
               "nvl2(cast(null as integer), 'a', 'b')",
               "nvl2(cast(" + to_string(k) + " as integer), 'a', 'b')",
               "decode(" + to_string(k) + ", 0, 'a', 1, 'b', 'c')",
               "decode(null, 0, 'a', 'z')",
               "vsize('" + tok + "')"};
      break;
    default:
      exprs = {"regexp_like('" + word + "', '[a-z]+')",
               "regexp_count('" + word + "', '[a-z]')",
               "nvl(cast(null as integer), " + to_string(k) + ")",
               "nvl2(cast(" + to_string(k) + " as integer), '" + tok
                 + "', 'b')",
               "decode(" + to_string(k) + ", 0, 'a', 'b')"};
      break;
    }
    text = oracle_select(exprs);
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_sys_function_matrix_stmt : prod {
  string text;
  oracle_sys_function_matrix_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int k = oracle_int(1, 99);
    string date = oracle_date_literal();
    string ts = oracle_timestamp_literal();
    vector<string> exprs;
    switch (d6() % 4) {
    case 0:
      exprs = {"sys.to_char(date '" + date + "', 'YYYY-MM-DD')",
               "sys.to_char(timestamp '" + ts + "', 'YYYY-MM-DD HH24:MI:SS')",
               "sys.to_number('42')",
               "sys.to_date('" + date + "', 'YYYY-MM-DD')",
               "sys.to_timestamp('" + ts + "', 'YYYY-MM-DD HH24:MI:SS')"};
      break;
    case 1:
      exprs = {"sys.trunc(timestamp '" + ts + "')",
               "sys.next_day(date '" + date + "', 'MONDAY')",
               "sys.new_time(timestamp '" + ts + "', 'PST', 'EST')",
               "sys.from_tz(timestamp '" + ts + "', 'UTC')",
               "sys.timezone('UTC', sys.to_timestamp_tz('" + ts +
                 " +00', 'YYYY-MM-DD HH24:MI:SS TZH:TZM'))"};
      break;
    case 2:
      exprs = {"sys.to_yminterval('1-2')",
               "sys.numtoyminterval(" + to_string(k) + ", 'YEAR')",
               "sys.to_dsinterval('1 02:03:04')",
               "sys.numtodsinterval(" + to_string(k) + ", 'DAY')",
               "sys.vsize('abc')"};
      break;
    default:
      exprs = {"sys.regexp_like('abc123', '[0-9]+')",
               "sys.regexp_substr('abc123', '[0-9]+')",
               "sys.regexp_instr('abc123', '[0-9]+')",
               "sys.regexp_replace('abc123', '[0-9]+', 'X')",
               "sys.regexp_count('a1b2c3', '[0-9]')"};
      break;
    }
    text = oracle_select(exprs);
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_func_sys_extra_stmt : prod {
  string text;
  oracle_func_sys_extra_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int k = oracle_int(1, 99);
    string word = oracle_pick({"abcdef", "xyz123", "sqlsmith", "oracle"});
    string pattern = oracle_pick({"a", "b", "1", "x"});
    string hex = oracle_pick({"616263", "4142", "deadbeef"});
    vector<string> exprs;
    switch (d6() % 4) {
    case 0:
      exprs = {"instrb('" + word + "', '" + pattern + "')",
               "instrb('" + word + "', '" + pattern + "', 2)",
               "instrb('" + word + "', '" + pattern + "', 1, 2)",
               "substrb('" + word + "', 2)",
               "substrb('" + word + "', 2, 3)"};
      break;
    case 1:
      exprs = {"to_binary_double('" + to_string(k) + ".5')",
               "to_binary_double(cast(" + to_string(k) + " as number))",
               "to_binary_float('" + to_string(k) + ".25')",
               "to_binary_float(cast(" + to_string(k) + " as number))",
               "hextoraw('" + hex + "')"};
      break;
    case 2:
      exprs = {"months_between(date '2024-03-01', date '2024-01-01')",
               "months_between(date '2024-01-01', date '2024-03-01')",
               "tz_offset('UTC')", "tz_offset('+08:00')"};
      break;
    default:
      exprs = {"extractvalue(xmltype('<a><b>1</b></a>'), '/a/b')",
               "appendchildxml(xmltype('<a/>'), '/a', xmltype('<b/>'))",
               "deletexml(xmltype('<a><b/></a>'), '/a/b')",
               "updatexml(xmltype('<a><b>1</b></a>'), '/a/b/text()', '2')",
               "insertchildxml(xmltype('<a><b/></a>'), '/a', 'c', xmltype('<c/>'))",
               "insertchildxmlafter(xmltype('<a><b/></a>'), '/a/b', 'c', xmltype('<c/>'))",
               "insertxmlbefore(xmltype('<a><b/></a>'), '/a/b', xmltype('<c/>'))"};
      break;
    }
    text = oracle_select(exprs);
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_pct_type_stmt : prod {
  string text;
  oracle_pct_type_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int k = oracle_int(1, 99);
    ostringstream out;
    switch (d6() % 3) {
    case 0:
      out << "declare v dual.dummy%type; r dual%rowtype; n integer := " << k
          << "; begin select dummy into v from dual; select * into r from dual; end;";
      break;
    case 1:
      out << "declare v pg_catalog.pg_class.oid%type; begin select oid into v"
          << " from pg_catalog.pg_class limit " << (k % 5 + 1)
          << "; exception when no_data_found then null; end;";
      break;
    default:
      out << "declare r dual%rowtype; v dual.dummy%type; begin"
          << " select * into r from dual; v := r.dummy; end;";
      break;
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_record_type_stmt : prod {
  string text;
  oracle_record_type_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int k = oracle_int(1, 99);
    string tok = oracle_token();
    ostringstream out;
    switch (d6() % 3) {
    case 0:
      out << "declare type rt is record (a integer, b text); r rt; begin"
          << " r.a := " << k << "; r.b := '" << tok << "'; end;";
      break;
    case 1:
      out << "declare type rt is record (a integer, b varchar2(20), c date);"
          << " r rt; begin r.a := " << k << "; r.b := '" << tok
          << "'; r.c := date '" << oracle_date_literal() << "'; end;";
      break;
    default:
      out << "declare type rt is record (a integer, b varchar2(20));"
          << " r1 rt; r2 rt; begin r1.a := " << k << "; r1.b := '" << tok
          << "'; r2 := r1; end;";
      break;
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_exception_block_stmt : prod {
  string text;
  oracle_exception_block_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string tok = oracle_token();
    int k = oracle_int(0, 99);
    ostringstream out;
    switch (d6() % 5) {
    case 0:
      out << "declare e exception; begin raise e; exception when e then null; end;";
      break;
    case 1:
      out << "begin raise exception '" << tok
          << "'; exception when others then null; end;";
      break;
    case 2:
      out << "declare e exception; pragma exception_init(e, -20001); begin"
          << " raise e; exception when e then null; end;";
      break;
    case 3:
      out << "begin begin raise exception '" << tok
          << "'; exception when others then raise; end;"
          << " exception when others then null; end;";
      break;
    default:
      out << "declare v integer; begin select " << k
          << " into v from dual where 1 = 2; exception when no_data_found then null; end;";
      break;
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_plsql_control_stmt : prod {
  string text;
  oracle_plsql_control_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int k = oracle_int(0, 9);
    int n = oracle_int(2, 5);
    ostringstream out;
    switch (d6() % 4) {
    case 0:
      out << "declare v integer := " << (k % 3)
          << "; begin case v when 0 then null; when 1 then null;"
          << " when 2 then null; else null; end case; end;";
      break;
    case 1:
      out << "begin for i in reverse 1.." << n << " loop null; end loop; end;";
      break;
    case 2:
      out << "begin begin declare v integer := " << k
          << "; begin v := v + " << n << "; end;"
          << " exception when others then null; end; end;";
      break;
    default:
      out << "declare v integer := " << k
          << "; begin if v < 0 then null; elsif v = 0 then null;"
          << " elsif v < 5 then null; else null; end if; end;";
      break;
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_outer_join_stmt : prod {
  string text;
  oracle_outer_join_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    int k = oracle_int(1, 5);
    ostringstream out;
    switch (d6() % 3) {
    case 0:
      out << "select t1.dummy, t2.dummy from dual t1, dual t2"
          << " where t1.dummy = t2.dummy(+) and rownum <= " << k;
      break;
    case 1:
      out << "select t1.relname, t2.dummy from pg_catalog.pg_class t1, dual t2"
          << " where cast(t1.relkind as text) = t2.dummy(+)"
          << " and rownum <= " << k;
      break;
    default:
      out << "select t1.typname, t2.dummy from pg_catalog.pg_type t1, dual t2"
          << " where cast(t1.typtype as text) = t2.dummy(+)"
          << " and rownum <= " << k;
      break;
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

struct oracle_package_state_stmt : prod {
  string text;
  oracle_package_state_stmt(prod *p, struct scope *s) : prod(p) {
    scope = s;
    string name = oracle_name(s, "sqlsmith_pkg_st");
    int k = oracle_int(1, 99);
    int k2 = oracle_int(1, 99);
    ostringstream out;
    switch (d6() % 3) {
    case 0:
      out << "create or replace package " << name
          << " as gv integer := " << k
          << "; function f return integer; end;"
          << " create or replace package body " << name
          << " as function f return integer is begin return gv; end;"
          << " begin gv := " << k2 << "; end;";
      break;
    case 1:
      out << "create or replace package " << name
          << " as type rt is record (a integer, b varchar2(20));"
          << " function f return integer; end;"
          << " create or replace package body " << name
          << " as function f return integer is r rt; begin r.a := " << k
          << "; r.b := '" << oracle_token() << "'; return r.a; end; end;";
      break;
    default:
      out << "create or replace package " << name
          << " as procedure p_noarg; procedure p_int(i integer);"
          << " procedure p_txt(t varchar2); function f return integer; end;"
          << " create or replace package body " << name
          << " as procedure p_noarg is begin null; end;"
          << " procedure p_int(i integer) is begin null; end;"
          << " procedure p_txt(t varchar2) is begin null; end;"
          << " function f return integer is begin return " << k << "; end; end;";
      break;
    }
    text = out.str();
  }
  virtual void out(ostream &out) { out << text; }
};

} // namespace

vector<statement_family> oracle_statement_families()
{
  return {
    { "oracle_package", "CreatePackageStmt",
      "Oracle CREATE [OR REPLACE] PACKAGE specification",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_package_stmt>((prod *)0, s);
      } },
    { "oracle_package_body", "CreatePackageBodyStmt",
      "Oracle CREATE PACKAGE specification + body",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_package_body_stmt>((prod *)0, s);
      } },
    { "oracle_alter_package", "AlterPackageStmt",
      "Oracle ALTER PACKAGE editionable/rename",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<alter_package_stmt>((prod *)0, s);
      } },
    { "oracle_type_body", "CreateTypeBodyStmt",
      "Oracle CREATE TYPE AS OBJECT + CREATE TYPE BODY",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_type_body_stmt>((prod *)0, s);
      } },
    { "oracle_package_call", "CallStmt",
      "Oracle CALL package.procedure",
      1, true, available_package_proc,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_package_call_stmt>((prod *)0, s);
      } },
    { "oracle_package_block", "DoStmt",
      "Oracle anonymous block calling a package procedure",
      1, true, available_package_proc,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_package_block_stmt>((prod *)0, s);
      } },
    { "oracle_plsql_block", "DoStmt",
      "Oracle anonymous PL/SQL block with declare/if/loop/exception",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_plsql_block_stmt>((prod *)0, s);
      } },
    { "oracle_plsql_cursor", "DoStmt",
      "Oracle anonymous PL/SQL cursor FOR loop / OPEN-FETCH-CLOSE over dual",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_plsql_cursor_stmt>((prod *)0, s);
      } },
    { "oracle_function", "CreateFunctionStmt",
      "Oracle CREATE [OR REPLACE] FUNCTION with RETURN",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_function_stmt>((prod *)0, s);
      } },
    { "oracle_procedure", "CreateFunctionStmt",
      "Oracle CREATE OR REPLACE PROCEDURE with IN/varchar2 args",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_procedure_stmt>((prod *)0, s);
      } },
    { "oracle_package_overload", "CreatePackageStmt",
      "Oracle package with overloaded function/procedure spec and body",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_package_overload_stmt>((prod *)0, s);
      } },
    { "oracle_select_into", "DoStmt",
      "Oracle anonymous block SELECT INTO with NO_DATA_FOUND handler",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_select_into_stmt>((prod *)0, s);
      } },
    { "oracle_dual_select", "SelectStmt",
      "Oracle SELECT from dual with rownum/sysdate/NVL/DECODE/TO_CHAR/NUMBER",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_dual_select_stmt>((prod *)0, s);
      } },
    { "oracle_pkg_random_func", "SelectStmt",
      "Oracle SELECT built-in DBMS_RANDOM functions",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_pkg_random_func_stmt>((prod *)0, s);
      } },
    { "oracle_pkg_diag_func", "SelectStmt",
      "Oracle SELECT DBMS_UTILITY/UTL_MATCH/UTL_URL functions",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_pkg_diag_func_stmt>((prod *)0, s);
      } },
    { "oracle_pkg_raw_func", "SelectStmt",
      "Oracle SELECT UTL_RAW/UTL_ENCODE conversions",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_pkg_raw_func_stmt>((prod *)0, s);
      } },
    { "oracle_pkg_safe_call", "CallStmt",
      "Oracle CALL safe built-in package procedures",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_pkg_safe_call_stmt>((prod *)0, s);
      } },
    { "oracle_pkg_state_block", "DoStmt",
      "Oracle PL/SQL blocks for built-in package OUT params and state",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_pkg_state_block_stmt>((prod *)0, s);
      } },
    { "oracle_func_conversion", "SelectStmt",
      "Oracle TO_CHAR/TO_NUMBER/TO_DATE/TO_TIMESTAMP(_TZ) matrix",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_func_conversion_stmt>((prod *)0, s);
      } },
    { "oracle_func_datetime_tz", "SelectStmt",
      "Oracle TRUNC/NEXT_DAY/NEW_TIME/FROM_TZ/TIMEZONE/interval/extract matrix",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_func_datetime_tz_stmt>((prod *)0, s);
      } },
    { "oracle_func_regexp_conditional", "SelectStmt",
      "Oracle REGEXP_* and NVL/NVL2/DECODE/VSIZE matrix",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_func_regexp_conditional_stmt>((prod *)0, s);
      } },
    { "oracle_sys_function_matrix", "SelectStmt",
      "Oracle schema-qualified sys.* conversion/datetime/regexp function matrix",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_sys_function_matrix_stmt>((prod *)0, s);
      } },
    { "oracle_func_sys_extra", "SelectStmt",
      "Oracle INSTRB/SUBSTRB/months_between/TZ_OFFSET/binary/HEXTORAW/XML matrix",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_func_sys_extra_stmt>((prod *)0, s);
      } },
    { "oracle_pct_type", "DoStmt",
      "Oracle PL/SQL %TYPE and %ROWTYPE declarations",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_pct_type_stmt>((prod *)0, s);
      } },
    { "oracle_record_type", "DoStmt",
      "Oracle PL/SQL local TYPE ... IS RECORD and field assignment",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_record_type_stmt>((prod *)0, s);
      } },
    { "oracle_exception_block", "DoStmt",
      "Oracle PL/SQL RAISE/user exception/PRAGMA EXCEPTION_INIT/NO_DATA_FOUND",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_exception_block_stmt>((prod *)0, s);
      } },
    { "oracle_plsql_control", "DoStmt",
      "Oracle PL/SQL CASE/REVERSE/nested block/ELSIF control flow",
      1, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_plsql_control_stmt>((prod *)0, s);
      } },
    { "oracle_outer_join", "SelectStmt",
      "Oracle (+) outer join syntax over dual and system catalogs",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_outer_join_stmt>((prod *)0, s);
      } },
    { "oracle_package_state", "CreatePackageStmt",
      "Oracle package variables/init block/package record/member procedures",
      2, true, oracle_available_always,
      [](struct scope *s) -> shared_ptr<prod> {
        return make_shared<oracle_package_state_stmt>((prod *)0, s);
      } }
  };
}