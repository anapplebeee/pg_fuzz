#!/usr/bin/env python3
"""Static checks for the native C++ statement-family registry."""

import json
import subprocess
import sys
from pathlib import Path


def main(argv):
    if len(argv) != 2:
        print("usage: test_native_grammar.py <sqlsmith>", file=sys.stderr)
        return 2
    sqlsmith = argv[1]

    help_proc = subprocess.run([sqlsmith, "--help"], capture_output=True, text=True)
    if "--grammar-coverage" not in help_proc.stderr + help_proc.stdout:
        print("help does not advertise --grammar-coverage", file=sys.stderr)
        return 1

    proc = subprocess.run([sqlsmith, "--grammar-coverage"], capture_output=True, text=True)
    if proc.returncode != 0:
        print("--grammar-coverage failed:", proc.stderr, file=sys.stderr)
        return 1
    data = json.loads(proc.stdout)

    assert data["format"] == "sqlsmith-grammar-coverage-v2", data["format"]
    assert data["denominators"]["postgresql16_gram_y_stmt"] == 124
    assert data["denominators"]["ivorysql6_gram_y_stmt"] == 125
    assert data["denominators"]["ivorysql6_oracle_ora_gram_y_stmt"] == 129
    families = data["families"]
    assert len(families) == data["registered_families"]
    names = {f["name"] for f in families}
    for required in (
        "select_query", "select_grouped", "select_set_ops", "select_cte",
        "insert_values", "insert_select", "update", "delete", "merge",
        "create_table", "create_index", "alter_table", "explain",
        "do", "create_function", "listen", "deallocate", "create_domain",
        "create_policy", "create_matview", "create_statistics", "call",
        "oracle_package", "oracle_package_body", "oracle_alter_package",
        "oracle_type_body", "oracle_package_call", "oracle_package_block",
        "oracle_plsql_block", "oracle_plsql_cursor", "oracle_function",
        "oracle_procedure", "oracle_package_overload",
        "oracle_select_into", "oracle_dual_select",
        "oracle_pkg_random_func", "oracle_pkg_diag_func",
        "oracle_pkg_raw_func", "oracle_pkg_safe_call",
        "oracle_pkg_state_block", "oracle_func_conversion",
        "oracle_func_datetime_tz", "oracle_func_regexp_conditional",
        "oracle_sys_function_matrix", "oracle_func_sys_extra",
        "oracle_pct_type",
        "oracle_record_type", "oracle_exception_block",
        "oracle_plsql_control", "oracle_outer_join",
        "oracle_package_state", "oracle_expr_selfcheck",
        "oracle_structured_query", "oracle_connect_by", "oracle_minus",
        "oracle_create_synonym", "oracle_insert_all", "oracle_bulk_collect",
        "oracle_forall", "oracle_varray", "oracle_nested_table",
        "oracle_execute_immediate", "oracle_goto", "oracle_autonomous_tx",
        "oracle_raise_exception_using", "oracle_predefined_exceptions",
        "oracle_raise_application_error", "oracle_object_constructor",
        "oracle_dbms_transaction_savepoint", "oracle_pivot",
        "oracle_keep_dense_rank", "oracle_xmlagg_getclobval",
        "oracle_utl_raw_cast_varchar2",
        "transaction_savepoint", "declare_cursor",
        "fetch_cursor", "close_portal", "execute_prepared", "rename",
        "alter_domain", "alter_enum", "alter_composite_type",
        "alter_function", "drop_function", "drop_aggregate", "create_rule",
        "alter_policy", "alter_statistics", "alter_owner",
        "alter_object_schema", "alter_default_privileges",
        "create_role", "create_user", "create_group", "alter_role",
        "alter_role_set", "alter_group", "drop_role", "grant_role",
        "revoke_role", "reassign_owned", "alter_collation", "create_cast",
        "drop_cast", "create_opfamily", "alter_opfamily", "drop_opfamily",
        "create_opclass", "drop_opclass", "alter_operator", "remove_oper",
        "create_plang", "create_event_trig", "alter_event_trig",
        "create_publication", "alter_publication", "create_am",
        "alter_object_depends", "alter_tsdictionary", "alter_tsconfiguration",
        "create_conversion", "checkpoint", "load_library", "create_extension",
        "alter_extension", "alter_extension_contents", "create_fdw", "alter_fdw",
        "create_foreign_server", "alter_foreign_server", "create_foreign_table",
        "create_user_mapping", "alter_user_mapping", "drop_user_mapping",
        "drop_owned", "alter_database", "alter_database_set", "alter_tablespace",
        "alter_type_set", "vacuum", "cluster", "alter_subscription", "alter_system", "copy",
        "create_assertion", "create_subscription", "create_tablespace",
        "create_transform", "createdb", "drop_subscription", "drop_tablespace",
        "drop_transform", "dropdb", "import_foreign_schema", "sec_label",
        "repack", "wait",
    ):
        assert required in names, required
    assert all(f["weight"] > 0 for f in families)
    assert all("grammar_rule" in f and f["grammar_rule"] for f in families)
    assert all("syntax_only" in f for f in families)
    family_by_name = {f["name"]: f for f in families}
    syntax_only = {f["name"] for f in families if f["syntax_only"]}
    assert syntax_only == {
        "create_assertion", "create_tablespace", "import_foreign_schema",
        "sec_label",
    }, syntax_only
    assert data["live_emittable_families"] == len(families) - len(syntax_only)

    productions = data["productions"]
    # Recompute supported statement-level production counts from the mapping.
    supported = {p["name"] for p in productions if p["families"]}
    pg_supported = {p["name"] for p in productions if p["postgresql16"] and p["families"]}
    iv_supported = {p["name"] for p in productions if p["ivorysql6"] and p["families"]}
    ora_supported = {p["name"] for p in productions
                     if p["ivorysql6_oracle"] and p["oracle_ok"] and p["families"]}
    assert len(supported) <= len(productions)
    assert data["supported_statement_productions"]["postgresql16"] == len(pg_supported)
    assert data["supported_statement_productions"]["ivorysql6"] == len(iv_supported)
    assert data["supported_statement_productions"]["ivorysql6_oracle"] == len(ora_supported)

    def live_families(p, require_oracle_ok=False):
        return [name for name in p["families"]
                if not family_by_name[name]["syntax_only"]
                and (not require_oracle_ok or family_by_name[name]["oracle_ok"])]

    pg_live = {p["name"] for p in productions
               if p["postgresql16"] and live_families(p)}
    iv_live = {p["name"] for p in productions
               if p["ivorysql6"] and live_families(p)}
    ora_live = {p["name"] for p in productions
                if p["ivorysql6_oracle"] and live_families(p, True)}
    assert data["live_emittable_statement_productions"]["postgresql16"] == len(pg_live)
    assert data["live_emittable_statement_productions"]["ivorysql6"] == len(iv_live)
    assert data["live_emittable_statement_productions"]["ivorysql6_oracle"] == len(ora_live)
    assert len(pg_live) == len(pg_supported) - len(syntax_only)
    assert len(iv_live) == len(iv_supported) - len(syntax_only)
    assert len(ora_live) == len(ora_supported) - len(syntax_only)
    assert "CreatePackageStmt" in ora_supported
    assert "CreatePackageStmt" not in iv_supported
    assert len(pg_supported) > 10, "native registry should cover many statement families"
    assert not [p["name"] for p in productions
                if p["postgresql16"] and not p["families"]], "uncovered PostgreSQL productions"
    assert not [p["name"] for p in productions
                if p["ivorysql6"] and not p["families"]], "uncovered IvorySQL productions"
    assert not [p["name"] for p in productions
                if p["ivorysql6_oracle"]
                and (not p["families"] or not p["oracle_ok"])], \
        "uncovered Oracle-mode productions"
    # Every family grammar_rule must be a real gram.y production.
    known = {p["name"] for p in productions}
    for f in families:
        assert f["grammar_rule"] in known, f["grammar_rule"]

    # Keyword catalogues are declared denominators only: keyword occurrences in
    # generated SQL text are never used to infer grammar coverage.
    keywords = data["keywords"]
    assert keywords["grammar_coverage"] == "NOT_MEASURED", keywords["grammar_coverage"]
    assert "kwlist" in keywords["scope"] and "never" in keywords["scope"], \
        keywords["scope"]
    expected_keywords = {
        "postgresql16": (471, {"unreserved": 315, "col_name": 55,
                               "type_func_name": 23, "reserved": 78}),
        "ivorysql6_pg": (511, {"unreserved": 346, "col_name": 64,
                               "type_func_name": 23, "reserved": 78}),
        "ivorysql6_oracle": (582, {"unreserved": 394, "col_name": 75,
                                   "type_func_name": 25, "reserved": 88}),
    }
    kw_dialects = keywords["dialects"]
    assert set(kw_dialects) == set(expected_keywords), sorted(kw_dialects)
    for dialect, (total, categories) in expected_keywords.items():
        reported = kw_dialects[dialect]
        assert reported["declared_total"] == total, (dialect, reported["declared_total"])
        assert reported["categories"] == categories, (dialect, reported["categories"])
        assert reported["grammar_coverage"] == "NOT_MEASURED", dialect
        assert reported["source"].endswith("kwlist.h"), reported["source"]
        assert sum(reported["categories"].values()) == total, dialect
    expected_deltas = {
        "postgresql16_to_ivorysql6_pg": {"added": 41, "removed": 1, "recategorized": 1},
        "ivorysql6_pg_to_ivorysql6_oracle": {"added": 74, "removed": 3, "recategorized": 1},
        "postgresql16_to_ivorysql6_oracle": {"added": 111, "removed": 0, "recategorized": 2},
    }
    assert keywords["deltas"] == expected_deltas, keywords["deltas"]
    for name, before, after in (
        ("postgresql16_to_ivorysql6_pg", "postgresql16", "ivorysql6_pg"),
        ("ivorysql6_pg_to_ivorysql6_oracle", "ivorysql6_pg", "ivorysql6_oracle"),
        ("postgresql16_to_ivorysql6_oracle", "postgresql16", "ivorysql6_oracle"),
    ):
        delta = expected_deltas[name]
        assert (expected_keywords[before][0] + delta["added"] - delta["removed"]
                == expected_keywords[after][0]), name

    # Regression: Oracle SQL built-ins such as TO_CHAR/REGEXP_SUBSTR cannot be
    # schema-qualified with SYS, while SYS packages (UTL_RAW/UTL_MATCH/UTL_ENCODE)
    # can. Timezone conversions must avoid timestamp year 9999 overflow.
    oracle_src = Path(__file__).with_name("oracle_grammar.cc").read_text(
        encoding="utf-8")
    sys_start = oracle_src.index("struct oracle_sys_function_matrix_stmt")
    sys_end = oracle_src.index("struct oracle_func_sys_extra_stmt", sys_start)
    sys_block = oracle_src[sys_start:sys_end]
    for banned in ("sys.to_char", "sys.to_number", "sys.to_date",
                   "sys.to_timestamp", "sys.trunc", "sys.next_day",
                   "sys.new_time", "sys.from_tz", "sys.regexp_",
                   "sys.to_yminterval", "sys.numtoyminterval",
                   "sys.to_dsinterval", "sys.numtodsinterval"):
        assert banned not in sys_block, banned
    for required in ("sys.utl_raw", "sys.utl_match", "sys.utl_encode"):
        assert required in sys_block, required
    dt_start = oracle_src.index("struct oracle_func_datetime_tz_stmt")
    dt_end = oracle_src.index("struct oracle_func_regexp_conditional_stmt",
                              dt_start)
    dt_block = oracle_src[dt_start:dt_end]
    assert "new_time(timestamp '\" + sfts" in dt_block
    assert "from_tz(timestamp '\" + sfts" in dt_block
    assert "sys_extract_utc(to_timestamp_tz('\" + sfts" in dt_block

    print("native grammar coverage OK: families=%d live=%d pg=%d/%d (live %d) ivory=%d/%d (live %d) oracle=%d/%d (live %d) keywords=%d/%d/%d (coverage NOT_MEASURED)" % (
        len(families),
        data["live_emittable_families"],
        data["supported_statement_productions"]["postgresql16"],
        data["denominators"]["postgresql16_gram_y_stmt"],
        data["live_emittable_statement_productions"]["postgresql16"],
        data["supported_statement_productions"]["ivorysql6"],
        data["denominators"]["ivorysql6_gram_y_stmt"],
        data["live_emittable_statement_productions"]["ivorysql6"],
        data["supported_statement_productions"]["ivorysql6_oracle"],
        data["denominators"]["ivorysql6_oracle_ora_gram_y_stmt"],
        data["live_emittable_statement_productions"]["ivorysql6_oracle"],
        kw_dialects["postgresql16"]["declared_total"],
        kw_dialects["ivorysql6_pg"]["declared_total"],
        kw_dialects["ivorysql6_oracle"]["declared_total"],
    ))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))