"""Reviewed, finite semantic assertions. Only the synthetic integer pair varies."""
from __future__ import annotations

from dataclasses import dataclass
from typing import Any


@dataclass(frozen=True)
class Case:
    case_id: str
    feature: str
    query: str  # one SELECT returning a single jsonb value named "observed"
    expected: list[Any]
    before: tuple[str, ...] = ()  # per-case changes are discarded at a savepoint
    change: str = ""  # optional top-level data-modifying CTE returning rows
    reference: str = "fixture"  # documented semantics, not a second DB observation
    tracking_issue: str | None = None


def setup(a: int, b: int, oracle: bool) -> tuple[str, ...]:
    language = "plisql" if oracle else "plpgsql"
    return (
        "CREATE TEMP TABLE cr_outer (seq integer PRIMARY KEY, k integer);",
        "CREATE TEMP TABLE cr_inner (seq integer PRIMARY KEY, k integer);",
        f"INSERT INTO pg_temp.cr_outer VALUES (1, {a}), (2, {b}), (3, NULL);",
        f"INSERT INTO pg_temp.cr_inner VALUES (1, {a}), (2, {a}), (3, NULL);",
        "CREATE TEMP TABLE cr_part (k integer, label text) PARTITION BY RANGE (k);",
        "CREATE TEMP TABLE cr_part_low PARTITION OF pg_temp.cr_part FOR VALUES FROM (0) TO (10);",
        "CREATE TEMP TABLE cr_part_high PARTITION OF pg_temp.cr_part FOR VALUES FROM (10) TO (20);",
        "CREATE TEMP TABLE cr_part_else PARTITION OF pg_temp.cr_part DEFAULT;",
        "INSERT INTO pg_temp.cr_part VALUES (-1,'below'), (0,'lower'), (9,'before_mid'), "
        "(10,'at_mid'), (19,'before_upper'), (20,'upper');",
        "CREATE TEMP TABLE cr_route (k integer, zone_id integer) PARTITION BY LIST (zone_id);",
        "CREATE TEMP TABLE cr_route_a PARTITION OF pg_temp.cr_route FOR VALUES IN (1) "
        "PARTITION BY RANGE (k);",
        "CREATE TEMP TABLE cr_route_low PARTITION OF pg_temp.cr_route_a "
        "FOR VALUES FROM (0) TO (10);",
        "CREATE TEMP TABLE cr_route_other PARTITION OF pg_temp.cr_route_a DEFAULT;",
        "CREATE TEMP TABLE cr_route_rest PARTITION OF pg_temp.cr_route DEFAULT;",
        "INSERT INTO pg_temp.cr_route VALUES (0,1),(9,1),(10,1),(11,2),(12,NULL);",
        "CREATE TEMP TABLE cr_base (id integer);",
        "CREATE TEMP TABLE cr_child (extra integer) INHERITS (pg_temp.cr_base);",
        f"INSERT INTO pg_temp.cr_base VALUES ({a});",
        f"INSERT INTO pg_temp.cr_child (id,extra) VALUES ({b},42);",
        "CREATE TEMP TABLE cr_event (id integer PRIMARY KEY, v integer);",
        "CREATE TEMP TABLE cr_audit (id integer, v integer);",
        f"CREATE FUNCTION pg_temp.cr_log() RETURNS trigger LANGUAGE {language} AS $cr$ "
        "BEGIN INSERT INTO pg_temp.cr_audit VALUES (NEW.id, NEW.v); RETURN NEW; END; $cr$;",
        "CREATE TRIGGER cr_log_trigger AFTER INSERT ON pg_temp.cr_event "
        "FOR EACH ROW EXECUTE FUNCTION pg_temp.cr_log();",
        f"INSERT INTO pg_temp.cr_event VALUES (1, {a}), (2, {b});",
        "CREATE TEMP TABLE cr_update (id integer PRIMARY KEY, v integer);",
        f"INSERT INTO pg_temp.cr_update VALUES (1, {a}), (2, {b});",
        "CREATE FUNCTION pg_temp.cr_add_two(n integer) RETURNS integer LANGUAGE plpgsql "
        "IMMUTABLE STRICT AS $cr$ BEGIN RETURN n + 2; END; $cr$;",
    )


# Verify the same counts and sums before and after all savepoint-isolated cases.
FIXTURE_SQL = (
    "jsonb_build_array((SELECT count(*) FROM pg_temp.cr_outer),"
    "(SELECT count(*) FROM pg_temp.cr_inner),(SELECT count(*) FROM pg_temp.cr_part),"
    "(SELECT count(*) FROM pg_temp.cr_event),(SELECT count(*) FROM pg_temp.cr_audit),"
    "(SELECT count(*) FROM pg_temp.cr_update),(SELECT count(*) FROM pg_temp.cr_base),"
    "(SELECT count(*) FROM pg_temp.cr_route),(SELECT sum(k) FROM pg_temp.cr_outer),"
    "(SELECT sum(k) FROM pg_temp.cr_inner),(SELECT sum(v) FROM pg_temp.cr_update))"
)


def fixture_expected(a: int, b: int) -> list[int]:
    return [3, 3, 6, 2, 2, 2, 2, 5, a + b, a * 2, a + b]


def relational(a: int, b: int) -> tuple[Case, ...]:
    return (
        Case("correlated_exists", "correlated_subquery",
             "SELECT COALESCE(jsonb_agg(jsonb_build_array(o.seq,o.k) ORDER BY o.seq),'[]'::jsonb) "
             "AS observed FROM pg_temp.cr_outer o WHERE EXISTS "
             "(SELECT 1 FROM pg_temp.cr_inner i WHERE i.k=o.k)", [[1, a]]),
        Case("correlated_not_exists", "correlated_subquery",
             "SELECT jsonb_agg(jsonb_build_array(o.seq,o.k) ORDER BY o.seq) AS observed "
             "FROM pg_temp.cr_outer o WHERE NOT EXISTS "
             "(SELECT 1 FROM pg_temp.cr_inner i WHERE i.k=o.k)", [[2, b], [3, None]]),
        Case("empty_inner_exists", "correlated_subquery",
             "SELECT COALESCE(jsonb_agg(o.seq ORDER BY o.seq),'[]'::jsonb) AS observed "
             "FROM pg_temp.cr_outer o WHERE EXISTS "
             "(SELECT 1 FROM pg_temp.cr_inner i WHERE i.k=o.k AND i.seq<0)", []),
        Case("not_in_null", "null_predicates",
             "SELECT COALESCE(jsonb_agg(o.seq ORDER BY o.seq),'[]'::jsonb) AS observed "
             "FROM pg_temp.cr_outer o WHERE o.k NOT IN (SELECT i.k FROM pg_temp.cr_inner i)", []),
        Case("quantified_empty", "null_predicates",
             "SELECT jsonb_build_array(1=ANY(SELECT k FROM pg_temp.cr_inner WHERE seq<0),"
             "1=ALL(SELECT k FROM pg_temp.cr_inner WHERE seq<0)) AS observed", [False, True]),
        Case("quantified_unknown", "null_predicates",
             f"SELECT jsonb_build_array({b}=ANY(SELECT k FROM pg_temp.cr_inner),"
             f"{a}=ANY(SELECT k FROM pg_temp.cr_inner),{b}=ALL(SELECT k FROM pg_temp.cr_inner)) "
             "AS observed", [None, True, False]),
        Case("null_safe_comparison", "null_predicates",
             "SELECT jsonb_build_array(NULL::integer IS NOT DISTINCT FROM NULL::integer,"
             "0 IS DISTINCT FROM NULL::integer,0=NULL::integer) AS observed", [True, True, None]),
        Case("coalesce_nullif_case", "conditional",
             "SELECT jsonb_build_array(coalesce(NULL,0,4)=0,nullif(0,0),"
             "CASE WHEN NULL::boolean THEN 9 ELSE 3 END) AS observed", [True, None, 3]),
        Case("left_join_duplicate_null", "outer_join",
             "SELECT jsonb_agg(jsonb_build_array(o.seq,i.seq) ORDER BY o.seq,i.seq NULLS LAST) "
             "AS observed FROM pg_temp.cr_outer o LEFT JOIN pg_temp.cr_inner i ON i.k=o.k",
             [[1, 1], [1, 2], [2, None], [3, None]]),
        Case("full_join_unmatched", "outer_join",
             "SELECT jsonb_agg(jsonb_build_array(o.seq,i.seq) ORDER BY o.seq NULLS LAST,i.seq) "
             "AS observed FROM pg_temp.cr_outer o FULL JOIN pg_temp.cr_inner i ON i.k=o.k",
             [[1, 1], [1, 2], [2, None], [3, None], [None, 3]]),
        Case("left_lateral_last", "lateral_join",
             "SELECT jsonb_agg(jsonb_build_array(o.seq,q.seq) ORDER BY o.seq) AS observed "
             "FROM pg_temp.cr_outer o LEFT JOIN LATERAL (SELECT i.seq FROM pg_temp.cr_inner i "
             "WHERE i.k=o.k ORDER BY i.seq DESC FETCH FIRST 1 ROW ONLY) q ON TRUE",
             [[1, 2], [2, None], [3, None]]),
        Case("nested_exists_count", "correlated_subquery",
             "SELECT jsonb_agg(o.seq ORDER BY o.seq) AS observed FROM pg_temp.cr_outer o "
             "WHERE EXISTS (SELECT 1 FROM pg_temp.cr_inner i WHERE i.k=o.k AND "
             "(SELECT count(*) FROM pg_temp.cr_inner x WHERE x.k=i.k AND x.seq>i.seq)=1)", [1]),
        Case("scalar_empty", "correlated_subquery",
             "SELECT jsonb_agg(jsonb_build_array(o.seq,(SELECT i.seq FROM pg_temp.cr_inner i "
             "WHERE i.k=o.k AND i.seq=1)) ORDER BY o.seq) AS observed FROM pg_temp.cr_outer o",
             [[1, 1], [2, None], [3, None]]),
        Case("recursive_sequence", "recursive_cte",
             "WITH RECURSIVE nums(n) AS (VALUES (1) UNION ALL SELECT n+1 FROM nums WHERE n<4) "
             "SELECT jsonb_agg(n ORDER BY n) AS observed FROM nums", [1, 2, 3, 4]),
        Case("cte_group_having", "grouping",
             "WITH freq AS (SELECT k, count(*) AS cnt FROM pg_temp.cr_inner "
             "GROUP BY k HAVING count(*)>1) SELECT jsonb_agg(jsonb_build_array(k,cnt) ORDER BY k) "
             "AS observed FROM freq", [[a, 2]]),
        Case("grouping_sets_null", "grouping",
             "SELECT jsonb_agg(jsonb_build_array(k,g,cnt) ORDER BY g,k NULLS LAST) AS observed "
             "FROM (SELECT k,grouping(k) AS g,count(*) AS cnt FROM pg_temp.cr_inner "
             "GROUP BY GROUPING SETS ((k),())) q", [[a, 0, 2], [None, 0, 1], [None, 1, 3]]),
        Case("aggregate_filter", "grouping",
             "SELECT jsonb_build_array(count(*),count(k),count(DISTINCT k),"
             "count(*) FILTER (WHERE k IS NULL),sum(k) FILTER (WHERE seq<0)) "
             "AS observed FROM pg_temp.cr_inner", [3, 2, 1, 1, None]),
        Case("dense_rank_peers", "window",
             "SELECT jsonb_agg(jsonb_build_array(seq,r,d) ORDER BY seq) AS observed FROM "
             "(SELECT seq,rank() OVER (ORDER BY k NULLS LAST) AS r,"
             "dense_rank() OVER (ORDER BY k NULLS LAST) AS d FROM pg_temp.cr_inner) q",
             [[1, 1, 1], [2, 1, 1], [3, 3, 2]]),
        Case("running_total_lag", "window",
             "SELECT jsonb_agg(jsonb_build_array(seq,prev,total) ORDER BY seq) AS observed FROM "
             "(SELECT seq,lag(k) OVER (ORDER BY seq) AS prev,sum(k) OVER (ORDER BY seq "
             "ROWS BETWEEN UNBOUNDED PRECEDING AND CURRENT ROW) AS total FROM pg_temp.cr_outer) q",
             [[1, None, a], [2, a, a + b], [3, b, a + b]]),
        Case("union_distinct_null", "set_operations",
             "SELECT jsonb_agg(k ORDER BY k NULLS LAST) AS observed FROM "
             "(SELECT k FROM pg_temp.cr_outer UNION SELECT k FROM pg_temp.cr_inner) q",
             [a, b, None]),
        Case("except_all_duplicates", "set_operations",
             "SELECT jsonb_agg(k ORDER BY k) AS observed FROM "
             "(SELECT k FROM pg_temp.cr_inner EXCEPT ALL SELECT k FROM pg_temp.cr_outer) q", [a]),
        Case("intersect_null", "set_operations",
             "SELECT jsonb_agg(k ORDER BY k NULLS LAST) AS observed FROM "
             "(SELECT k FROM pg_temp.cr_outer INTERSECT SELECT k FROM pg_temp.cr_inner) q", [a, None]),
        Case("json_null_missing", "json",
             "SELECT jsonb_build_array(doc ? 'absent',doc ? 'v',doc->'v' IS NULL,"
             "doc->>'v' IS NULL,doc->'absent' IS NULL) AS observed "
             "FROM (SELECT jsonb_build_object('v',NULL) AS doc) q", [False, True, False, True, True]),
        Case("json_array_position", "json",
             "SELECT jsonb_build_array(doc->0,doc->1,doc->2,doc->3) AS observed "
             f"FROM (SELECT jsonb_build_array({a},NULL,{b}) AS doc) q", [a, None, b, None]),
        Case("date_leap_rollover", "calendar",
             "SELECT jsonb_build_array(to_char(DATE '2024-02-28'+1,'YYYY-MM-DD'),"
             "to_char(DATE '2023-02-28'+1,'YYYY-MM-DD')) AS observed",
             ["2024-02-29", "2023-03-01"]),
    )


def storage(a: int, b: int) -> tuple[Case, ...]:
    return (
        Case("range_partition_boundaries", "partition_routing",
             "SELECT jsonb_agg(jsonb_build_array(k,p) ORDER BY k) AS observed FROM "
             "(SELECT k,'lower' AS p FROM pg_temp.cr_part_low UNION ALL "
             "SELECT k,'upper' FROM pg_temp.cr_part_high UNION ALL "
             "SELECT k,'default' FROM pg_temp.cr_part_else) assigned",
             [[-1, "default"], [0, "lower"], [9, "lower"], [10, "upper"],
              [19, "upper"], [20, "default"]]),
        Case("partition_move", "partition_routing",
             "SELECT jsonb_build_array((SELECT count(*) FROM pg_temp.cr_part_low),"
             "(SELECT count(*) FROM pg_temp.cr_part_high WHERE k=10),"
             "(SELECT count(*) FROM pg_temp.cr_part)) AS observed", [1, 2, 6],
             before=("UPDATE pg_temp.cr_part SET k=10 WHERE k=9;",)),
        Case("list_range_subpartition", "partition_routing",
             "SELECT jsonb_agg(jsonb_build_array(k,p) ORDER BY k) AS observed FROM "
             "(SELECT k,'low' AS p FROM pg_temp.cr_route_low UNION ALL "
             "SELECT k,'other' FROM pg_temp.cr_route_other UNION ALL "
             "SELECT k,'rest' FROM pg_temp.cr_route_rest) q",
             [[0, "low"], [9, "low"], [10, "other"], [11, "rest"], [12, "rest"]]),
        Case("inheritance_only", "inheritance",
             "SELECT jsonb_build_array((SELECT sum(id) FROM ONLY pg_temp.cr_base),"
             "(SELECT sum(id) FROM pg_temp.cr_base),"
             "(SELECT extra FROM pg_temp.cr_child)) AS observed", [a, a + b, 42]),
        Case("inheritance_update", "inheritance",
             "SELECT jsonb_build_array((SELECT id FROM ONLY pg_temp.cr_base),"
             "(SELECT id FROM pg_temp.cr_child)) AS observed", [a + 10, b],
             before=("UPDATE ONLY pg_temp.cr_base SET id=id+10;",)),
        Case("strict_function", "plpgsql_function",
             "SELECT jsonb_build_array(pg_temp.cr_add_two(NULL),pg_temp.cr_add_two(0),"
             f"pg_temp.cr_add_two({a})) AS observed", [None, 2, a + 2]),
        Case("trigger_audit", "row_trigger",
             "SELECT jsonb_agg(jsonb_build_array(id,v) ORDER BY id) AS observed "
             "FROM pg_temp.cr_audit", [[1, a], [2, b]]),
        Case("trigger_null_insert", "row_trigger",
             "SELECT jsonb_build_array(count(*),count(v),max(id)) AS observed FROM pg_temp.cr_audit",
             [3, 2, 3], before=("INSERT INTO pg_temp.cr_event VALUES (3,NULL);",)),
        Case("trigger_insert_only", "row_trigger",
             "SELECT jsonb_build_array((SELECT v FROM pg_temp.cr_event WHERE id=2),"
             "(SELECT v FROM pg_temp.cr_audit WHERE id=2),(SELECT count(*) FROM pg_temp.cr_audit)) "
             "AS observed", [0, b, 2], before=("UPDATE pg_temp.cr_event SET v=0 WHERE id=2;",)),
        Case("update_returning", "fixed_dml_update",
             "SELECT jsonb_agg(jsonb_build_array(id,v) ORDER BY id) AS observed FROM changed",
             [[1, a + 1]], change="UPDATE pg_temp.cr_update SET v=v+1 WHERE id=1 RETURNING id,v"),
        Case("update_no_match", "fixed_dml_update",
             "SELECT COALESCE(jsonb_agg(id ORDER BY id),'[]'::jsonb) AS observed FROM changed",
             [], change="UPDATE pg_temp.cr_update SET v=v+1 WHERE id=99 RETURNING id,v"),
        Case("insert_returning", "fixed_dml_insert",
             "SELECT jsonb_agg(jsonb_build_array(id,v) ORDER BY id) AS observed FROM changed",
             [[3, 0], [4, None]],
             change="INSERT INTO pg_temp.cr_update VALUES (4,NULL),(3,0) RETURNING id,v"),
        Case("delete_returning", "fixed_dml_delete",
             "SELECT jsonb_agg(jsonb_build_array(id,v) ORDER BY id) AS observed FROM changed",
             [[2, b]], change="DELETE FROM pg_temp.cr_update WHERE id=2 RETURNING id,v"),
        Case("cte_old_new_snapshot", "fixed_dml_update",
             "SELECT jsonb_build_array((SELECT v FROM pg_temp.cr_update WHERE id=1),"
             "(SELECT v FROM changed)) AS observed", [a, 0],
             change="UPDATE pg_temp.cr_update SET v=0 WHERE id=1 RETURNING v"),
    )


def postgres_cases(a: int, b: int) -> tuple[Case, ...]:
    return (
        Case("pg_empty_text", "postgres_string",
             "SELECT jsonb_build_array(''::text IS NULL,length(''::text),'A'::text||NULL::text) "
             "AS observed", [False, 0, None], reference="postgres"),
        Case("pg_substring_bounds", "postgres_string",
             "SELECT jsonb_build_array(substr('ABC',0,2),substr('ABC',-2,2),substr('ABC',1,0)) "
             "AS observed", ["A", "", ""], reference="postgres"),
        Case("pg_array_ordinality", "postgres_array",
             "SELECT jsonb_agg(jsonb_build_array(ord,v) ORDER BY ord) AS observed "
             f"FROM unnest(ARRAY[{a},NULL,{b}]) WITH ORDINALITY AS q(v,ord)",
             [[1, a], [2, None], [3, b]], reference="postgres"),
        Case("pg_upsert", "postgres_conflict",
             "SELECT jsonb_agg(jsonb_build_array(id,v) ORDER BY id) AS observed FROM changed",
             [[1, 0], [3, b]],
             change=f"INSERT INTO pg_temp.cr_update VALUES (1,0),(3,{b}) "
             "ON CONFLICT (id) DO UPDATE SET v=excluded.v RETURNING id,v", reference="postgres"),
        Case("pg_conflict_ignore", "postgres_conflict",
             "SELECT jsonb_build_array(count(*)) AS observed FROM changed", [0],
             change="INSERT INTO pg_temp.cr_update VALUES (1,0) ON CONFLICT DO NOTHING RETURNING id",
             reference="postgres"),
        Case("pg_procedure_call", "plpgsql_procedure",
             "SELECT jsonb_agg(v ORDER BY id) AS observed FROM pg_temp.cr_update", [0, b],
             before=("CREATE PROCEDURE pg_temp.cr_write(n integer) LANGUAGE plpgsql AS $cr$ "
                     "BEGIN UPDATE pg_temp.cr_update SET v=n WHERE id=1; END; $cr$;",
                     "CALL pg_temp.cr_write(0);"), reference="postgres"),
        Case("pg_anonymous_loop", "plpgsql_block",
             "SELECT jsonb_agg(v ORDER BY id) AS observed FROM pg_temp.cr_update", [a, 6],
             before=("DO $cr$ DECLARE total integer := 0; BEGIN "
                     "FOR i IN 1..3 LOOP total:=total+i; END LOOP; "
                     "UPDATE pg_temp.cr_update SET v=total WHERE id=2; END; $cr$;",),
             reference="postgres"),
        Case("pg_cursor_sum", "plpgsql_cursor",
             "SELECT jsonb_agg(v ORDER BY id) AS observed FROM pg_temp.cr_update", [a + b, b],
             before=("DO $cr$ DECLARE c CURSOR FOR SELECT k FROM pg_temp.cr_outer "
                     "WHERE k IS NOT NULL ORDER BY seq; total integer:=0; BEGIN "
                     "FOR r IN c LOOP total:=total+r.k; END LOOP; "
                     "UPDATE pg_temp.cr_update SET v=total WHERE id=1; END; $cr$;",),
             reference="postgres"),
    )


def oracle_cases(a: int, b: int) -> tuple[Case, ...]:
    # Values below reference documented Oracle SQL semantics. The surrounding
    # JSON projection and integer transport casts are not Oracle SQL.
    return (
        # JSONB serializes IvorySQL NUMBER as text. Check that representation
        # explicitly, independently of the common COALESCE value comparison.
        Case("ora_number_transport", "ivory_number_json",
             "SELECT jsonb_build_array(pg_typeof(coalesce(NULL,0,4))::text,"
             "coalesce(NULL,0,4),coalesce(NULL,0,4)=0) AS observed FROM dual",
             ["number", "0", True], reference="ivorysql:transport"),
        # Issue 3789 is a regression watch, NOT an exception to the expected
        # result. Distinct IDs and an explicit final order avoid ambiguous ties.
        Case("ora_topn_rownum", "oracle_top_n",
             "SELECT jsonb_agg(seq ORDER BY seq DESC) AS observed FROM "
             "(SELECT seq FROM (SELECT seq FROM pg_temp.cr_outer ORDER BY seq DESC) ordered_rows "
             "WHERE ROWNUM <= 2 ORDER BY seq DESC) q", [3, 2], reference="oracle:ROWNUM-Pseudocolumn",
             tracking_issue="https://github.com/IvorySQL/IvorySQL/issues/3789"),
        Case("ora_topn_fetch", "oracle_top_n",
             "SELECT jsonb_agg(seq ORDER BY seq DESC) AS observed FROM "
             "(SELECT seq FROM pg_temp.cr_outer ORDER BY seq DESC FETCH FIRST 2 ROWS ONLY) q",
             [3, 2], reference="oracle:SELECT"),
        Case("ora_topn_row_number", "oracle_top_n",
             "SELECT jsonb_agg(seq ORDER BY seq DESC) AS observed FROM "
             "(SELECT seq,row_number() OVER (ORDER BY seq DESC) AS rn FROM pg_temp.cr_outer) q "
             "WHERE rn<=2", [3, 2], reference="oracle:ROW_NUMBER"),
        Case("ora_empty_text", "oracle_string",
             "SELECT jsonb_build_array('' IS NULL,length(''),'A'||NULL) AS observed FROM dual",
             [True, None, "A"], reference="oracle:Nulls"),
        Case("ora_substr_bounds", "oracle_string",
             "SELECT jsonb_build_array(substr('ABC',0,2),substr('ABC',-2,2),substr('ABC',1,0)) "
             "AS observed FROM dual", ["AB", "BC", None], reference="oracle:SUBSTR"),
        Case("ora_instr_occurrence", "oracle_string",
             "SELECT jsonb_build_array(instr('abracadabra','a',2,3),instr('abc','x')) "
             "AS observed FROM dual", [8, 0], reference="oracle:INSTR"),
        Case("ora_nvl", "oracle_null",
             f"SELECT jsonb_build_array(nvl(NULL,0)::int,nvl({a},0)::int) AS observed FROM dual",
             [0, a], reference="oracle:NVL"),
        Case("ora_nvl_two", "oracle_null",
             "SELECT jsonb_build_array(nvl2(NULL,1,2)::int,nvl2('A',1,2)::int) AS observed FROM dual",
             [2, 1], reference="oracle:NVL2"),
        Case("ora_decode_null_default", "oracle_null",
             "SELECT jsonb_build_array(decode(NULL,NULL,7,0)::int,decode(2,1,9,2,8,0)::int,"
             "decode(3,1,9,2,8)::int,decode(3,1,9,2,8,0)::int) AS observed FROM dual",
             [7, 8, None, 0], reference="oracle:DECODE"),
        Case("ora_lnnvl", "oracle_null",
             "SELECT jsonb_build_array(lnnvl(1=1),lnnvl(2=1),lnnvl(NULL=1)) AS observed FROM dual",
             [False, True, True], reference="oracle:LNNVL"),
        Case("ora_add_months", "oracle_calendar",
             "SELECT jsonb_build_array(to_char(add_months(DATE '2024-01-31',1),'YYYY-MM-DD'),"
             "to_char(add_months(DATE '2024-02-29',1),'YYYY-MM-DD')) AS observed FROM dual",
             ["2024-02-29", "2024-03-31"], reference="oracle:ADD_MONTHS"),
        Case("ora_last_day", "oracle_calendar",
             "SELECT jsonb_build_array(to_char(last_day(DATE '2023-02-01'),'YYYY-MM-DD'),"
             "to_char(last_day(DATE '2024-02-01'),'YYYY-MM-DD')) AS observed FROM dual",
             ["2023-02-28", "2024-02-29"], reference="oracle:LAST_DAY"),
        Case("ora_months_between", "oracle_calendar",
             "SELECT jsonb_build_array(months_between(DATE '2024-02-29',DATE '2024-01-31')=1,"
             "months_between(DATE '2024-01-01',DATE '2024-03-01')=-2) AS observed FROM dual",
             [True, True], reference="oracle:MONTHS_BETWEEN"),
        Case("ora_date_format", "oracle_calendar",
             "SELECT jsonb_build_array(to_char(to_date('20240710','YYYYMMDD')+1,'YYYY-MM-DD')) "
             "AS observed FROM dual", ["2024-07-11"], reference="oracle:TO_DATE"),
        Case("ora_trunc_month", "oracle_calendar",
             "SELECT jsonb_build_array(to_char(trunc(DATE '2024-02-29','MM'),'YYYY-MM-DD')) "
             "AS observed FROM dual", ["2024-02-01"], reference="oracle:TRUNC-date"),
        Case("ora_number", "oracle_conversion",
             "SELECT jsonb_build_array(to_number('00172')=172,to_number('0')=0,"
             "to_number(NULL::varchar2) IS NULL) AS observed FROM dual",
             [True, True, True], reference="oracle:TO_NUMBER"),
        Case("ora_function_null", "plisql_function",
             f"SELECT jsonb_build_array(pg_temp.cr_math({a})::int,pg_temp.cr_math(NULL)::int,"
             "pg_temp.cr_math(0)::int) AS observed FROM dual", [a + 2, None, 2],
             before=("CREATE FUNCTION pg_temp.cr_math(n IN NUMBER) RETURN NUMBER IS "
                     "BEGIN RETURN n+2; END;",), reference="ivorysql:plisql"),
        Case("ora_procedure_call", "plisql_procedure",
             "SELECT jsonb_agg(v ORDER BY id) AS observed FROM pg_temp.cr_update", [0, b],
             before=("CREATE PROCEDURE pg_temp.cr_write(n IN NUMBER) IS "
                     "BEGIN UPDATE pg_temp.cr_update SET v=n WHERE id=1; END;",
                     "BEGIN pg_temp.cr_write(0); END;"), reference="ivorysql:plisql"),
        Case("ora_anonymous_loop", "plisql_block",
             "SELECT jsonb_agg(v ORDER BY id) AS observed FROM pg_temp.cr_update", [a, 6],
             before=("DECLARE total NUMBER:=0; BEGIN FOR i IN 1..3 LOOP total:=total+i; END LOOP; "
                     "UPDATE pg_temp.cr_update SET v=total WHERE id=2; END;",),
             reference="ivorysql:plisql"),
        Case("ora_nested_function", "plisql_block",
             "SELECT jsonb_agg(v ORDER BY id) AS observed FROM pg_temp.cr_update", [a, 11],
             before=("DECLARE FUNCTION f(x NUMBER) RETURN NUMBER IS BEGIN RETURN x+3; END; "
                     "BEGIN UPDATE pg_temp.cr_update SET v=f(8) WHERE id=2; END;",),
             reference="ivorysql:plisql"),
        Case("ora_cursor_sum", "plisql_cursor",
             "SELECT jsonb_agg(v ORDER BY id) AS observed FROM pg_temp.cr_update", [a + b, b],
             before=("DECLARE CURSOR c IS SELECT k FROM pg_temp.cr_outer WHERE k IS NOT NULL "
                     "ORDER BY seq; total NUMBER:=0; BEGIN FOR r IN c LOOP total:=total+r.k; "
                     "END LOOP; UPDATE pg_temp.cr_update SET v=total WHERE id=1; END;",),
             reference="ivorysql:plisql"),
    )
