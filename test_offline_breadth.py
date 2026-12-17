"""Independent reference models for new bounded ASTs; no database or tool IO."""
from collections import Counter, defaultdict
import json
import os
from pathlib import Path
import subprocess
import sys
import unittest

EXE = Path(sys.argv.pop(1)).resolve()
ENV = dict(os.environ, PGHOST="/sqlsmith-offline", PGPORT="1", PGCONNECT_TIMEOUT="1")
PROFILES = ("postgres", "ivory-oracle")
NEW_SQL = {"full_outer_join":2,"set_operations":6,"row_number_window":2,"moving_count_window":2}
NEW_PL = {"for_range":6,"bounded_while":None,"for_continue_when":4,"for_exit_when":2}


def call(*args):
    return subprocess.run([EXE,"--offline-select",*args], env=ENV, capture_output=True, timeout=5, check=False)


def report(*args):
    proc = call(*args)
    if proc.returncode or proc.stderr:
        raise AssertionError((proc.returncode,proc.stdout,proc.stderr))
    return json.loads(proc.stdout)


def breadth(d,k,selector,*extra):
    return report("--pipeline","--breadth",f"--profile={d}",f"--kind={k}",selector,*extra)


def sortvalue(a):
    return (a is None, a)


def bags(items,buckets,n):
    left = Counter(row[2] for row in items)
    right = Counter(row[0] for row in buckets)
    expect = []
    for key in sorted(left.keys() | right.keys(),key=sortvalue):
        x,y = left[key],right[key]
        qty = (int(x+y > 0),x+y,int(min(x,y) > 0),min(x,y),int(x > 0 and y == 0),max(x-y,0))[n]
        expect.extend([[key]] * qty)
    return expect


def full_outer(items,buckets,n):
    # Written as the matched Cartesian product, the left anti-set and the
    # right anti-set. Track physical rows even if their key occurs twice.
    def fits(left,right):
        i,_,source_bucket = left
        key,weight = right
        return source_bucket is not None and key is not None and key == source_bucket and (n == 0 or weight >= 7)
    indices = {(i,j) for i,x in enumerate(items) for j,y in enumerate(buckets) if fits(x,y)}
    out = [[items[i][0],buckets[j][0]] for i,j in indices]
    out.extend([x[0],None] for i,x in enumerate(items) if all(i != a for a,_ in indices))
    out.extend([None,y[0]] for j,y in enumerate(buckets) if all(j != b for _,b in indices))
    return sorted(out,key=lambda r:(sortvalue(r[0]),sortvalue(r[1])))


def windows(items,family,n):
    by_id = sorted(items,key=lambda row:row[0])
    if family == "moving_count_window":
        return [[r[0], sum(x[1] is not None for x in by_id[max(0,i-n-1):i+1])]
                for i,r in enumerate(by_id)]
    positions = defaultdict(int)
    out = []
    for i,_,bucket in by_id:
        group_key = bucket if n else "all"
        positions[group_key] += 1
        out.append([i,positions[group_key]])
    return out


class BreadthCli(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.full = {(d,k):breadth(d,k,"--all") for d in PROFILES for k in ("select","procedure")}

    def test_new_trees_and_exact_three_phase_scope(self):
        for d in PROFILES:
            for k in ("select","procedure"):
                expanded = self.full[d,k]
                old = report("--pipeline",f"--profile={d}",f"--kind={k}","--all")
                data = expanded["doing_test"]["cases"]
                self.assertEqual(expanded["suite"],"breadth")
                self.assertEqual(expanded["phase_order"],["pre_test","doing_test","post_test"])
                self.assertEqual(expanded["pre_test"],old["pre_test"])
                post = expanded["post_test"]
                self.assertEqual(post["trials_observed"],196 if k == "select" else 40)
                self.assertEqual(post["variants_generated"],49 if k == "select" else 40)
                self.assertEqual(post["families_generated"],13 if k == "select" else 10)
                self.assertEqual(post["distinct_shapes"],22 if k == "select" else 10)
                self.assertEqual(post["trial_pass_rate"],
                                 {"matched":len(data),"observed":len(data)})
                self.assertEqual(post["parser_validation"],"NOT_RUN")
                self.assertEqual(post["database_validation"],"NOT_RUN")
                self.assertIsNone(post["syntax_production_coverage"])
                self.assertFalse(post["fixed_regression_counted"])
                old_names = {c["family"] for c in old["doing_test"]["cases"]}
                self.assertEqual([c for c in data if c["family"] in old_names],old["doing_test"]["cases"])

    def test_independent_window_set_and_full_join_oracles(self):
        markers = {"full_outer_join":"FULL OUTER JOIN",
                   "moving_count_window":"ROWS BETWEEN","row_number_window":"ROW_NUMBER() OVER ("}
        setop = ("UNION","UNION ALL","INTERSECT","INTERSECT ALL","EXCEPT","EXCEPT ALL")
        for d in PROFILES:
            observed = self.full[d,"select"]
            fixtures = {f["id"]:f for f in observed["pre_test"]["fixtures"]}
            seen = Counter()
            for case in observed["doing_test"]["cases"]:
                fixture = fixtures[case["fixture"]]
                a,b = fixture["sample_items"],fixture["sample_buckets"]
                f,v = case["family"],case["variant"]
                sql = case["sql"]
                if f not in NEW_SQL:
                    continue
                seen[f] += 1
                if f == "set_operations":
                    expected = bags(a,b,v)
                    self.assertIn(" " + setop[v] + " SELECT ",sql)
                    self.assertTrue(sql.endswith("ORDER BY 1 NULLS LAST;"))
                elif f == "full_outer_join":
                    expected = full_outer(a,b,v)
                    self.assertIn(markers[f],sql)
                    self.assertTrue(sql.endswith("ORDER BY i.id NULLS LAST, b.bucket NULLS LAST;"))
                else:
                    expected = windows(a,f,v)
                    self.assertIn(markers[f],sql)
                self.assertEqual(expected,case["model_rows"],(d,fixture["id"],f,v,sql))
                self.assertEqual(expected,case["expected_rows"])
                self.assertNotRegex(sql,r"\b(ALTER|DROP|INSERT|CREATE|COPY|DELETE|UPDATE|CALL|EXECUTE)\b")
            self.assertEqual(dict(seen),{f:n*4 for f,n in NEW_SQL.items()})

    def test_independent_bounded_control_flow(self):
        for d in PROFILES:
            counts = Counter()
            for case in self.full[d,"procedure"]["doing_test"]["cases"]:
                f,v = case["family"],case["variant"]
                if f not in NEW_PL:
                    continue
                counts[f] += 1
                body = case["body"]
                self.assertEqual(case["model_local"],4 if f == "bounded_while" else v+NEW_PL[f])
                self.assertEqual(case["expected_local"],case["model_local"])
                self.assertIn("WHILE v_count < 4 LOOP" if f == "bounded_while" else "FOR idx IN 1..3 LOOP",body)
                if f == "for_continue_when": self.assertIn("CONTINUE WHEN idx = 2;",body)
                if f == "for_exit_when": self.assertIn("EXIT WHEN idx = 2;",body)
                self.assertEqual(body.count("END LOOP;"),1)
                self.assertNotRegex(body,r"\b(ALTER|SELECT|DROP|INSERT|CREATE|COPY|DELETE|UPDATE|CALL|EXECUTE)\b")
            self.assertEqual(dict(counts),{f:4 for f in NEW_PL})

    def test_replay_and_disallowed_configuration(self):
        args = ("--profile=ivory-oracle","--pipeline","--breadth","--kind=select",
                "--fixture=duplicate-null","--seed=4294967295")
        a,b = call(*args),call(*reversed(args))
        self.assertEqual((a.returncode,a.stdout,a.stderr),(b.returncode,b.stdout,b.stderr))
        self.assertEqual(a.returncode,0)
        row, = json.loads(a.stdout)["doing_test"]["cases"]
        self.assertEqual(row["fixture"],"duplicate-null")
        invalid = [
          ("--breadth","--profile=postgres","--all"),
          ("--breadth","--pipeline","--all"),
          ("--breadth","--breadth","--pipeline","--profile=postgres","--all"),
        ]
        for target in ("--target=private-path","--execute","--grammar=private-path","--sql=private-path"):
            invalid.append(("--breadth","--pipeline","--profile=postgres","--all",target))
        for options in invalid:
            result=call(*options)
            self.assertEqual(result.returncode,2)
            self.assertEqual(result.stdout,b"")
            self.assertNotIn(b"private-path",result.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
