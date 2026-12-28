#!/usr/bin/env python3
"""Static checks for the native C++ statement-family registry."""

import json
import subprocess
import sys
from pathlib import Path

SRC = Path(__file__).resolve().parent.parent / "src"

OFFICIAL_FAMILIES = (
    "oracle_official_set_operators", "oracle_official_cte_recursive",
    "oracle_official_hierarchical", "oracle_official_grouping_sets",
    "oracle_official_analytic_functions", "oracle_official_fetch_offset",
    "oracle_official_json_functions", "oracle_official_xmltable",
    "oracle_official_model_clause", "oracle_official_create_table",
    "oracle_official_create_view", "oracle_official_create_sequence",
    "oracle_official_datatypes", "oracle_official_merge_dml",
)


def main(argv):
    if len(argv) != 2:
        print("usage: test_native_grammar.py <sqlsmith>", file=sys.stderr)
        return 2
    sqlsmith = argv[1]

    help_proc = subprocess.run([sqlsmith, "--help"], capture_output=True, text=True)
    help_text = help_proc.stderr + help_proc.stdout
    for flag in ("--grammar-coverage", "--generator=NAME",
                 "--skip-ivory-unsupported"):
        if flag not in help_text:
            print("help does not advertise " + flag, file=sys.stderr)
            return 1

    proc = subprocess.run([sqlsmith, "--grammar-coverage"], capture_output=True, text=True)
    if proc.returncode != 0:
        print("--grammar-coverage failed:", proc.stderr, file=sys.stderr)
        return 1
    data = json.loads(proc.stdout)

    assert data["format"] == "sqlsmith-grammar-coverage-v3", data["format"]
    semantics = data["coverage_semantics"]
    assert semantics["kind"] == "static_registry_manifest", semantics
    assert semantics["runtime_measured"] is False, semantics
    assert "coverage_report.py" in semantics["explanation"], semantics
    assert data["denominators"]["postgresql16_gram_y_stmt"] == 124
    assert data["denominators"]["opengauss_gram_y_stmt"] == 197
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
        "oracle_builtin_function_matrix", "oracle_datatype_declarations",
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
        "repack", "wait", "pg_builtin_function", "select_typed_literal",
        "select_array_constructor", "do_plpgsql_lifecycle",
        "create_dependency_lifecycle", "oracle_lob_raw_type_lifecycle",
        "oracle_plsql_reverse_loop",
    ) + OFFICIAL_FAMILIES:
        assert required in names, required
    assert all(f["weight"] > 0 for f in families)
    assert all("grammar_rule" in f and f["grammar_rule"] for f in families)
    assert all(isinstance(f["generators"], list) and f["generators"]
               for f in families)
    assert all(set(f["generators"]) <=
               {"pg", "opengauss", "ivorysql_oracle", "oracle"}
               for f in families)
    family_by_name = {f["name"]: f for f in families}
    syntax_only = {f["name"] for f in families if f["syntax_only"]}
    og_syntax_only = {
        "og_variable_multiset", "og_create_event", "og_alter_event",
        "og_drop_event", "og_show_event", "og_get_diag", "og_delimiter",
        "og_drop_assertion", "og_create_node", "og_alter_node",
        "og_drop_node", "og_create_node_group", "og_alter_node_group",
        "og_drop_node_group", "og_alter_coordinator", "og_barrier",
        "og_clean_conn", "og_exec_direct", "og_shutdown",
        "og_alter_global_config", "og_drop_global_config", "og_create_key",
        "og_create_model", "og_drop_model",
        "og_create_weak_password_dictionary",
        "og_drop_weak_password_dictionary", "og_snapshot",
        "og_timecapsule", "og_purge",
    }
    assert syntax_only == {
        "create_assertion", "create_tablespace", "import_foreign_schema",
        "sec_label",
    } | og_syntax_only, syntax_only
    assert data["live_emittable_families"] == len(families) - len(syntax_only)

    generators = data["generators"]
    assert set(generators) == {"pg", "opengauss", "ivorysql_oracle", "oracle"}, \
        sorted(generators)
    pg = generators["pg"]
    og = generators["opengauss"]
    iv = generators["ivorysql_oracle"]
    ora = generators["oracle"]
    assert pg["denominator_key"] == "postgresql16_gram_y_stmt"
    assert og["denominator_key"] == "opengauss_gram_y_stmt"
    assert iv["denominator_key"] == "ivorysql6_oracle_ora_gram_y_stmt"
    assert pg["statement_production_denominator"] == 124
    assert og["statement_production_denominator"] == 197
    assert iv["statement_production_denominator"] == 129
    assert pg["supported_statement_productions"] == 124
    assert pg["live_emittable_statement_productions"] == 120
    assert og["registered_families"] == 217
    assert og["live_emittable_families"] == 185
    assert og["default_scheduled_families"] == 185
    assert og["supported_statement_productions"] == 197
    assert og["live_emittable_statement_productions"] == 165
    assert iv["supported_statement_productions"] == 129
    assert iv["live_emittable_statement_productions"] == 125
    assert pg["registered_families"] == 146
    assert pg["live_emittable_families"] == 142
    assert pg["default_scheduled_families"] == 142
    assert iv["registered_families"] == 204
    assert iv["live_emittable_families"] == 200
    assert iv["default_scheduled_families"] == 174
    assert iv["matrix_unsupported_families"] == 21
    assert iv["legacy_self_check_disabled_families"] == 5
    assert ora["registered_families"] == 74
    assert ora["live_emittable_families"] == 74
    assert og["runtime_coverage"] == "NOT_MEASURED"
    assert pg["runtime_coverage"] == "NOT_MEASURED"
    assert iv["runtime_coverage"] == "NOT_MEASURED"
    assert ora["statement_production_coverage"] == \
        "NOT_MEASURED_NO_IN_TREE_ORACLE_GRAMMAR"
    assert ora["official_syntax_additions"] == len(OFFICIAL_FAMILIES)

    gen_names = {
        g: {f["name"] for f in families if g in f["generators"]}
        for g in ("pg", "opengauss", "ivorysql_oracle", "oracle")
    }
    assert len(gen_names["pg"]) == pg["registered_families"]
    assert len(gen_names["opengauss"]) == og["registered_families"]
    assert len(gen_names["ivorysql_oracle"]) == iv["registered_families"]
    assert len(gen_names["oracle"]) == ora["registered_families"]
    assert pg["live_emittable_families"] == len(gen_names["pg"] - syntax_only)
    assert og["live_emittable_families"] == len(gen_names["opengauss"] - syntax_only)
    assert iv["live_emittable_families"] == len(
        gen_names["ivorysql_oracle"] - syntax_only)
    assert ora["live_emittable_families"] == len(gen_names["oracle"] - syntax_only)
    opengauss_filtered = {
        "alter_collation", "alter_object_depends", "alter_operator",
        "alter_statistics", "alter_tablespace", "alter_type_set",
        "create_policy", "alter_policy", "rls_policy_lifecycle",
        "create_statistics", "create_transform", "drop_transform",
        "import_foreign_schema", "partitioned_table_lifecycle", "call",
    }
    assert gen_names["pg"] - gen_names["opengauss"] == opengauss_filtered
    # PostgreSQL-only families (partitioned tables/RLS lifecycle scenarios)
    # are intentionally absent from the Oracle-compatible registry.
    pg_only = {"partitioned_table_lifecycle", "rls_policy_lifecycle",
               "pg_builtin_function", "do_plpgsql_lifecycle"}
    assert gen_names["pg"] - gen_names["ivorysql_oracle"] <= pg_only
    assert gen_names["pg"] - pg_only <= gen_names["ivorysql_oracle"]
    # The two Ivory-only families are exactly the ora_gram.y REPACK/WAIT extras.
    assert gen_names["ivorysql_oracle"] - gen_names["pg"] - \
        gen_names["oracle"] == {"repack", "wait"}
    og_only = {name for name in gen_names["opengauss"] if name.startswith("og_")}
    assert len(og_only) == 86
    assert og_only <= gen_names["opengauss"]
    assert not (og_only & gen_names["pg"])
    assert gen_names["opengauss"] - gen_names["pg"] == og_only
    for name in OFFICIAL_FAMILIES:
        f = family_by_name[name]
        assert f["generators"] == ["oracle"], (name, f["generators"])
        assert f["oracle_skip_ivory_unsupported"] is False, name
    for name in (
        "oracle_create_synonym", "oracle_insert_all", "oracle_bulk_collect",
        "oracle_forall", "oracle_varray", "oracle_nested_table",
        "oracle_execute_immediate", "oracle_goto",
        "oracle_raise_exception_using", "oracle_raise_application_error",
        "oracle_object_constructor", "oracle_dbms_transaction_savepoint",
        "oracle_connect_by", "oracle_minus", "oracle_pivot",
        "oracle_keep_dense_rank", "oracle_xmlagg_getclobval",
        "oracle_utl_raw_cast_varchar2", "oracle_sys_function_matrix",
    ):
        f = family_by_name[name]
        assert "oracle" in f["generators"], name
        assert "ivorysql_oracle" in f["generators"], name
        assert f["oracle_skip_ivory_unsupported"] is False, name
    skip_names = {f["name"] for f in families
                  if f.get("oracle_skip_ivory_unsupported")}
    assert len(skip_names) == ora["skip_ivory_unsupported_families"]
    assert skip_names <= gen_names["oracle"]
    assert skip_names <= gen_names["ivorysql_oracle"]
    assert gen_names["oracle"] - gen_names["ivorysql_oracle"] == \
        set(OFFICIAL_FAMILIES)

    productions = data["productions"]
    assert all("generators" in p for p in productions)
    opengauss_rule_override = {
        "create_assertion": "CreateAssertStmt",
        "create_dependency_lifecycle": "CreateStmt",
    }
    for p in productions:
        assert "opengauss" in p
        expected_gens = []
        for g in ("pg", "opengauss", "ivorysql_oracle", "oracle"):
            for name in p["families"]:
                f = family_by_name[name]
                if g not in f["generators"]:
                    continue
                rule = (opengauss_rule_override.get(name, f["grammar_rule"])
                        if g == "opengauss" else f["grammar_rule"])
                if rule == p["name"]:
                    expected_gens.append(g)
                    break
        assert p["generators"] == expected_gens, (
            p["name"], p["generators"], expected_gens)

    def prod_names(grammar_flag, gen, live=False):
        out = set()
        for p in productions:
            if not p[grammar_flag] or gen not in p["generators"]:
                continue
            names_for_rule = [family_by_name[name] for name in p["families"]
                              if gen in family_by_name[name]["generators"]]
            if live and not [f for f in names_for_rule if not f["syntax_only"]]:
                continue
            out.add(p["name"])
        return out

    pg_supported = prod_names("postgresql16", "pg")
    og_supported = prod_names("opengauss", "opengauss")
    iv_supported = prod_names("ivorysql6_oracle", "ivorysql_oracle")
    pg_live = prod_names("postgresql16", "pg", live=True)
    og_live = prod_names("opengauss", "opengauss", live=True)
    iv_live = prod_names("ivorysql6_oracle", "ivorysql_oracle", live=True)
    assert len(pg_supported) == pg["supported_statement_productions"]
    assert len(og_supported) == og["supported_statement_productions"]
    assert len(iv_supported) == iv["supported_statement_productions"]
    assert len(pg_live) == pg["live_emittable_statement_productions"]
    assert len(og_live) == og["live_emittable_statement_productions"]
    assert len(iv_live) == iv["live_emittable_statement_productions"]
    assert len(pg_supported) == 124
    assert len(og_supported) == 197
    assert len(og_live) == 165
    for rule in (
        "CreatePackageStmt", "CreatePackageBodyStmt", "RemovePackageStmt",
        "CreateProcedureStmt", "AlterProcedureStmt", "CompileStmt",
        "CallFuncStmt", "AnonyBlockStmt", "AlterUserSetStmt",
        "DropGroupStmt", "CreateAuditPolicyStmt", "CreateMaskingPolicyStmt",
        "CreateRlsPolicyStmt", "CreateSynonymStmt", "VerifyStmt",
        "CreateContQueryStmt", "CreateStreamStmt", "ShrinkStmt",
    ):
        assert rule in og_supported, rule
    assert len(iv_supported) == 129
    assert "CreateStmt" in og_supported
    assert "CreateAssertStmt" in og_supported
    assert "CreateAsStmt" in og_supported
    assert "CreatePolicyStmt" not in og_supported
    assert "CreateAssertionStmt" not in og_supported
    assert not [p["name"] for p in productions
                if p["postgresql16"] and "pg" not in p["generators"]], \
        "uncovered PostgreSQL productions by pg generator"
    assert not [p["name"] for p in productions
                if p["ivorysql6_oracle"]
                and "ivorysql_oracle" not in p["generators"]], \
        "uncovered Oracle-mode productions by ivorysql_oracle generator"
    assert "CreatePackageStmt" in iv_supported
    assert "CreatePackageStmt" not in pg_supported
    assert len(pg_supported) > 10, "native registry should cover many statement families"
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
        assert reported["declared_total"] == total, (
            dialect, reported["declared_total"])
        assert reported["categories"] == categories, (
            dialect, reported["categories"])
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
    oracle_src = (SRC / "oracle_grammar.cc").read_text(
        encoding="utf-8")
    # Regression: alias every projected expression so derived-table wrappers
    # never emit duplicate column names rejected by Oracle (ORA-00918).
    sel_start = oracle_src.index("string oracle_select(")
    sel_end = oracle_src.index("string oracle_vary_select(", sel_start)
    sel_block = oracle_src[sel_start:sel_end]
    assert 'gt::text(" as c" + std::to_string(i))' in sel_block
    assert "gt::choice(" in sel_block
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

    # Regression: LPAD/RPAD and TO_BLOB expectations must match Oracle
    # character/byte semantics instead of the old incorrect fixed strings.
    assert 'lpad(\'中\', 3, \'文\')", "文文中"' in oracle_src
    assert 'rpad(\'中\', 3, \'文\')", "中文文"' in oracle_src
    assert 'length(to_blob(\'abc\'))", "3"' in oracle_src
    assert 'length(to_blob(\'616263\'))", "6"' in oracle_src

    # Regression: datatype declarations are split into isolated random
    # scenarios; do not reintroduce the bundled block or invalid ROWID select.
    decl_start = oracle_src.index("struct oracle_datatype_declarations_stmt")
    decl_end = oracle_src.index("// Built-in catalog target production",
                                decl_start)
    decl_block = oracle_src[decl_start:decl_end]
    assert "select rowid into s from dual" not in decl_block
    assert "vector<gt::node_ptr> blocks;" in decl_block
    assert "gt::choice(std::move(blocks))" in decl_block
    for required in ("rowid", "urowid", "pls_integer",
                     "simple_integer", "nvarchar2"):
        assert required in decl_block, required

    # Regression: structured queries must retain complex random step families.
    sq_start = oracle_src.index(
        "string oracle_structured_query_text(bool ivory_oracle")
    sq_end = oracle_src.index("struct oracle_structured_query_stmt", sq_start)
    sq_block = oracle_src[sq_start:sq_end]
    for required in (
        "case 12:", "case 13:", "case 14:", "case 15:", "case 16:",
        '"dense_rank", "rank", "row_number"',
        "partition by mod(g, 2)",
        "rows between unbounded preceding and current row",
        " left join (", "group by ", "rows with ties",
        "not exists (select 1 from (", " between ",
        "return cmp_full(a, b) < 0;",
        'ivory_oracle ? " except " : " minus "',
        "oracle_structured_query_text(ivory_oracle)",
    ):
        assert required in sq_block or required in oracle_src, required
    assert "std::sort(sorted.begin(), sorted.end(), cmp_full);" not in sq_block
    assert "std::sort(uniq.begin(), uniq.end(), cmp_full);" not in sq_block
    # Structured query rows use Oracle NUMBER semantics so abs()/x+y do not
    # overflow int4 on INT_MIN boundary values.
    inline_start = oracle_src.index("string oracle_qrows_inline_sql")
    inline_end = oracle_src.index("long long oracle_row_col", inline_start)
    inline_block = oracle_src[inline_start:inline_end]
    assert "as number) x, cast(" in inline_block
    assert "as number) y, " in inline_block
    # Regexp position arguments must stay in the valid range; pre_test
    # conversions must not reference encodings missing from the server build.
    assert "fn.find(\"regexp_\") == 0 && oracle_bc_type_is_integer(ty)" in oracle_src
    ext_src = (SRC / "grammar_ext.cc").read_text(
        encoding="utf-8")
    assert "MULE_INTERNAL" not in ext_src

    # Regression: Oracle statement families must stay grammar-tree random
    # productions instead of reverting to literal string-concatenation skeletons.
    tree_header = (SRC / "grammar_tree.hh").read_text(
        encoding="utf-8")
    for symbol in ("text(", "seq(", "choice(", "optional(", "repeat(",
                   "identifier(", "quoted_text(", "int_literal("):
        assert symbol in tree_header, symbol
    for family_struct in (
        "oracle_minus_stmt", "oracle_connect_by_stmt", "oracle_pivot_stmt",
        "oracle_keep_dense_rank_stmt", "oracle_xmlagg_getclobval_stmt",
        "oracle_utl_raw_cast_varchar2_stmt", "oracle_create_synonym_stmt",
        "oracle_insert_all_stmt", "oracle_outer_join_stmt",
        "oracle_bulk_collect_stmt", "oracle_forall_stmt",
        "oracle_varray_stmt", "oracle_nested_table_stmt",
        "oracle_execute_immediate_stmt", "oracle_goto_stmt",
        "oracle_autonomous_tx_stmt", "oracle_object_constructor_stmt",
        "oracle_package_state_stmt", "oracle_datatype_declarations_stmt",
    ):
        start = oracle_src.index("struct " + family_struct)
        next_struct = oracle_src.find("\nstruct ", start + 1)
        block = oracle_src[start:next_struct if next_struct != -1 else None]
        assert "gt::" in block, family_struct

    # Regression: generator hierarchy stays meta_generator -> pg_generator
    # -> versioned PG generators (higher inherits lower) and
    # meta_generator -> oracle_official_generator.
    meta_h = (SRC / "meta_generator.hh").read_text(
        encoding="utf-8")
    dialect_h = (SRC / "dialect.hh").read_text(
        encoding="utf-8")
    ivory_h = (SRC / "ivory_oracle.hh").read_text(
        encoding="utf-8")
    oracle_h = (SRC / "oracle_official.hh").read_text(
        encoding="utf-8")
    opengauss_h = (SRC / "opengauss.hh").read_text(
        encoding="utf-8")
    assert "struct meta_generator {" in meta_h
    assert "virtual generator_kind kind() const = 0;" in meta_h
    assert "struct pg_generator : meta_generator {" in dialect_h
    assert "struct opengauss_generator : pg_generator {" in opengauss_h
    assert "render_column_name(const std::string &name) const override;" in opengauss_h
    assert "struct opengauss_generator" not in dialect_h
    opengauss_src = (SRC / "opengauss_grammar.cc").read_text(encoding="utf-8")
    assert "gt::" in opengauss_src
    for og_tree in (
        "og_create_package_tree", "og_call_tree", "og_verify_tree",
        "og_create_audit_policy_tree", "og_create_masking_policy_tree",
        "og_create_rls_policy_tree", "og_alter_user_set_tree",
    ):
        assert "gt::node_ptr " + og_tree in opengauss_src, og_tree
    assert "struct pg16_generator : pg_generator {" in dialect_h
    assert "struct pg17_generator : pg16_generator {" in dialect_h
    assert "struct pg18_generator : pg17_generator {" in dialect_h
    assert "struct pg19_generator : pg18_generator {" in dialect_h
    assert "struct ivory6_oracle_generator : pg19_generator {" in ivory_h
    assert "struct ivory_oracle_generator" not in ivory_h
    assert "struct oracle_official_generator : meta_generator {" in oracle_h
    assert "struct oracle_official_generator : pg_generator" not in oracle_h
    postgres_cc = (SRC / "postgres.cc").read_text(encoding="utf-8")
    assert 'w.exec("select version()")' in postgres_cc
    assert "parse_server_version(version, parsed_version)" in postgres_cc
    assert "SHOW server_version_num" not in postgres_cc
    assert "make_generator(selected_kind, parsed_version)" in postgres_cc

    # Regression: DDL CREATE families in test_doing generate their disposable
    # target table/columns directly instead of selecting catalog base tables.
    ext_src = (SRC / "grammar_ext.cc").read_text(
        encoding="utf-8")
    for ddl_struct in (
        "create_index_stmt", "create_policy_stmt", "create_stats_stmt",
        "create_trigger_stmt", "reindex_stmt", "create_rule_stmt",
        "alter_policy_stmt", "alter_statistics_stmt",
    ):
        start = ext_src.index("struct " + ddl_struct)
        next_struct = ext_src.find("\nstruct ", start + 1)
        block = ext_src[start:next_struct if next_struct != -1 else None]
        assert "make_random_ddl_table(" in block, ddl_struct
        assert "pick_user_base_table(" not in block, ddl_struct
        assert "base_tables" not in block, ddl_struct
    drop_start = ext_src.index("drop_stmt::drop_stmt(")
    drop_end = ext_src.index("\nstruct ", drop_start)
    drop_block = ext_src[drop_start:drop_end]
    assert "pick_user_base_table(" not in drop_block

    # Regression: static Oracle-compatibility families must consult the live
    # catalog (pg_proc / sys.pg_package.pkgsrc) instead of emitting hardcoded
    # package members, built-ins, or types that IvorySQL does not install.
    assert "oracle_set_active_scope(s);" in ext_src
    ext_hh = (SRC / "grammar_ext.hh").read_text(
        encoding="utf-8")
    assert "oracle_set_active_scope" in ext_hh
    for helper in (
        "bool oracle_live_catalog_active(",
        "bool oracle_pkg_member_available(",
        "bool oracle_builtin_function_available(",
        "bool oracle_type_available(",
        "bool oracle_sql_references_unavailable_function(",
        "bool oracle_available_raise_application_error(",
    ):
        assert helper in oracle_src, helper

    # Regression: schema_to_xml*() must resolve its schema argument from
    # pg_namespace instead of accepting arbitrary values of type name (such as
    # a pg_extension.extname), which produced: schema "gb?_?" does not exist.
    expr_src = (SRC / "expr.cc").read_text(
        encoding="utf-8")
    assert "select nspname from pg_catalog.pg_namespace" in expr_src
    assert "takes_schema_name_first(proc, i)" in expr_src
    for schema_fn in ("schema_to_xml", "schema_to_xmlschema",
                      "schema_to_xml_and_xmlschema"):
        assert '"' + schema_fn + '"' in expr_src, schema_fn
    sys_start = oracle_src.index("struct oracle_sys_function_matrix_stmt")
    sys_end = oracle_src.index("struct oracle_func_sys_extra_stmt", sys_start)
    sys_block = oracle_src[sys_start:sys_end]
    assert "oracle_pkg_member_available(s, \"utl_raw\"" in sys_block
    assert "oracle_pkg_member_available(s, \"utl_encode\"" in sys_block
    b64_start = oracle_src.index("string oracle_base64_hex(")
    b64_end = oracle_src.index("return oracle_ascii_hex(wrapped);",
                               b64_start)
    b64_block = oracle_src[b64_start:b64_end]
    # Oracle 21c verified: CRLF only between 64-char lines, no trailing newline.
    assert 'wrapped += "\\r\\n";' in b64_block
    assert "wrapped.push_back('\\n')" not in b64_block

    # Regression: openGauss catalog gating and dialect policies verified on
    # real openGauss 507 A-mode runs.
    assert "attnum > 0" in postgres_cc
    assert postgres_cc.count("attnum > 0") >= 2
    assert "exclude_system_schema_table" in postgres_cc
    assert "exclude_catalog_type" in postgres_cc
    assert "virtual bool role_requires_password() const" in meta_h
    assert "virtual bool exclude_system_schema_table(" in meta_h
    assert "virtual bool exclude_catalog_type(" in meta_h
    assert "role_requires_password() const override" in opengauss_h
    assert "trigger_uses_execute_procedure() const override" in opengauss_h
    assert "allow_fetch_with_ties() const override" in opengauss_h
    assert "allow_lateral_subquery() const override" in opengauss_h
    assert "allow_fetch_with_ties()" in (SRC / "grammar.cc").read_text(encoding="utf-8")
    assert "allow_lateral_subquery()" in (SRC / "grammar.cc").read_text(encoding="utf-8")
    assert "allow_matview_with_no_data() const override" in opengauss_h
    assert "allow_full_alter_sequence_options() const override" in opengauss_h
    opengauss_cc = (SRC / "opengauss.cc").read_text(encoding="utf-8")
    for system_schema in ("snapshot", "dbe_", "pkg_", "db4ai", "pg_toast"):
        assert system_schema in opengauss_cc, system_schema
    for unsupported_type in ("uint1", "uint4", "year", "line"):
        assert unsupported_type in opengauss_cc, unsupported_type
    assert "role_requires_password()" in ext_src
    assert "trigger_uses_execute_procedure()" in ext_src
    assert '" execute procedure "' in ext_src
    assert "allow_fetch_with_ties()" in ext_src
    assert "allow_matview_with_no_data()" in ext_src
    assert "allow_full_alter_sequence_options()" in ext_src
    assert "strong_password_literal()" in ext_src
    cluster_start = ext_src.index('{ "cluster",')
    cluster_end = ext_src.index('{ "alter_subscription",', cluster_start)
    assert "sqlsmith-statement-boundary" in ext_src[cluster_start:cluster_end]

    print("native grammar coverage OK: families=%d live=%d "
          "pg=%d/%d (live %d, families %d) "
          "opengauss=%d/%d (live %d, families %d) "
          "ivorysql_oracle=%d/%d (live %d, families %d) "
          "oracle=official_families %d (additions %d, skip_ivory %d) "
          "keywords=%d/%d/%d (coverage NOT_MEASURED)" % (
              len(families),
              data["live_emittable_families"],
              pg["supported_statement_productions"],
              pg["statement_production_denominator"],
              pg["live_emittable_statement_productions"],
              pg["registered_families"],
              og["supported_statement_productions"],
              og["statement_production_denominator"],
              og["live_emittable_statement_productions"],
              og["registered_families"],
              iv["supported_statement_productions"],
              iv["statement_production_denominator"],
              iv["live_emittable_statement_productions"],
              iv["registered_families"],
              ora["registered_families"],
              ora["official_syntax_additions"],
              ora["skip_ivory_unsupported_families"],
              kw_dialects["postgresql16"]["declared_total"],
              kw_dialects["ivorysql6_pg"]["declared_total"],
              kw_dialects["ivorysql6_oracle"]["declared_total"],
          ))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))