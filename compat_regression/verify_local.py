#!/usr/bin/env python3
"""Run one built-in plan in a new local single-user cluster; no network or DSN."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

if __package__:
    from . import run
else:
    import run


def digest(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def execute(plan: run.Plan, bindir: Path, evidence: Path | None) -> dict:
    bindir = bindir.resolve(strict=True)
    initdb, backend = bindir / "initdb", bindir / "postgres"
    if not all(p.is_file() and os.access(p, os.X_OK) for p in (initdb, backend)):
        raise ValueError("--bindir must contain trusted executable initdb and postgres binaries")
    if evidence:
        evidence.mkdir(mode=0o700, exist_ok=False)
    sql = run.emit_sql(plan).encode("utf-8")
    mode = {"postgres": [], "ivory-pg": ["-m", "pg"], "ivory-oracle": ["-m", "oracle"]}[plan.profile]
    name = "postgres" if plan.profile == "postgres" else "ivorysql"
    native = {
        "isolation": "fresh temporary cluster, postgres --single",
        "initdb_sha256": digest(initdb.read_bytes()), "postgres_sha256": digest(backend.read_bytes()),
        "sql_sha256": digest(sql), "initdb_exit": None, "backend_exit": None,
        "receipt_sha256": None, "timed_out": None,
    }
    output = b""
    # Pass no ambient PG* variables, user command strings or connection settings.
    env = {"PATH": os.defpath, "LC_ALL": "C", "TZ": "UTC"}
    with tempfile.TemporaryDirectory(prefix="pgcr-") as private:
        data = Path(private) / "data"
        stage = "initdb"
        try:
            init = subprocess.run(
                [initdb, "-D", data, "--no-locale", "--encoding=UTF8", "--no-sync",
                 "--auth-local=peer", "--auth-host=reject", *mode],
                cwd=private, env=env, input=b"", stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                timeout=90, check=False,
            )
            native["initdb_exit"] = init.returncode
            if init.returncode:
                native["initialization_error"] = init.stdout[-1000:].decode("utf-8", "replace")
            else:
                stage = "backend"
                db = subprocess.run(
                    [backend, "--single", "-D", data, "-c", "statement_timeout=5000",
                     "-c", "log_min_messages=warning", name],
                    cwd=private, env=env, input=sql, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                    timeout=90, check=False,
                )
                native["backend_exit"] = db.returncode
                output = db.stdout
        except subprocess.TimeoutExpired as exc:
            native["timed_out"] = stage
            if stage == "backend":
                output = exc.stdout or b""

    native["receipt_sha256"] = digest(output)
    if len(output) > run.MAX_RECEIPT_BYTES:
        raise ValueError("receipt exceeds the 1 MiB limit")
    report = run.post_test(plan, output.decode("utf-8"))
    report["native"] = native
    if native["initdb_exit"] != 0 or native["backend_exit"] != 0:
        report["assessment"] = "EXECUTION_ERROR"
        # Keep matching receipt counts for diagnosis, but do not advertise a
        # success rate for a run whose native process failed or did not finish.
        report["post_test"]["success_rate"] = None
    if evidence:
        (evidence / "plan.sql").write_bytes(sql)
        (evidence / "receipt.out").write_bytes(output)
        (evidence / "report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    return report


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--profile", choices=run.PROFILES, required=True)
    parser.add_argument("--bindir", required=True, type=Path, help="trusted local installation's bin directory")
    parser.add_argument("--seed", default=0, type=int)
    parser.add_argument("--evidence", type=Path, help="create a new private directory; never overwrite one")
    args = parser.parse_args(argv)
    try:
        report = execute(run.make_plan(args.seed, args.profile), args.bindir, args.evidence)
    except (OSError, ValueError) as exc:
        parser.error(str(exc))
    print(json.dumps(report, indent=2))
    return 0 if report["assessment"] == "PASS" else 2


if __name__ == "__main__":
    sys.exit(main())
