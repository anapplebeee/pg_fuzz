#!/usr/bin/env python3
"""Static checks for the native C++ statement-family registry."""

import json
import subprocess
import sys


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
        "oracle_type_body", "transaction_savepoint", "declare_cursor",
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
        "alter_type_set", "vacuum",
    ):
        assert required in names, required
    assert all(f["weight"] > 0 for f in families)
    assert all("grammar_rule" in f and f["grammar_rule"] for f in families)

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
    assert "CreatePackageStmt" in ora_supported
    assert "CreatePackageStmt" not in iv_supported
    assert len(pg_supported) > 10, "native registry should cover many statement families"
    # Every family grammar_rule must be a real gram.y production.
    known = {p["name"] for p in productions}
    for f in families:
        assert f["grammar_rule"] in known, f["grammar_rule"]
    print("native grammar coverage OK: families=%d pg=%d/%d ivory=%d/%d oracle=%d/%d" % (
        len(families),
        data["supported_statement_productions"]["postgresql16"],
        data["denominators"]["postgresql16_gram_y_stmt"],
        data["supported_statement_productions"]["ivorysql6"],
        data["denominators"]["ivorysql6_gram_y_stmt"],
        data["supported_statement_productions"]["ivorysql6_oracle"],
        data["denominators"]["ivorysql6_oracle_ora_gram_y_stmt"],
    ))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))