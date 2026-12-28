#!/usr/bin/env python3
"""CLI and optional live checks for the Redis backend.

Static checks always run (no Redis server needed). Set SQLSMITH_REDIS_TARGET
to redis://127.0.0.1:6379/0 to also exercise a real Redis/Valkey instance.
"""

import json
import os
import re
import socket
import subprocess
import sys
import tempfile
import threading
import unittest
from pathlib import Path
from urllib.parse import urlparse

BINARY = Path(sys.argv.pop(1)).resolve()
REDIS_TARGET = os.environ.get("SQLSMITH_REDIS_TARGET")


def run(*args, timeout=90):
    return subprocess.run([str(BINARY), *args], capture_output=True, text=True,
                          timeout=timeout, check=False)


class StaticChecks(unittest.TestCase):
    def test_help_advertises_redis(self):
        proc = run("--help")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        text = proc.stdout + proc.stderr
        self.assertIn("--target=redis://", text)
        self.assertIn("--generator=NAME", text)
        self.assertIn("redis", text)
        self.assertIn("--redis-key-prefix=STR", text)
        self.assertIn("command", text)

    def test_missing_target_rejected(self):
        proc = run("--generator=redis", "--max-queries=1")
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("requires --target=redis://", proc.stderr)

    def test_generator_conflict_rejected(self):
        proc = run("--generator=pg", "--target=redis://127.0.0.1:6379/0")
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("requires --generator=redis", proc.stderr)

    def test_tls_uri_rejected(self):
        proc = run("--generator=redis", "--target=rediss://127.0.0.1:6379")
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("TLS", proc.stderr)

    def test_sql_only_options_rejected(self):
        for extra, needle in (
            ("--parser=only", "not supported"),
            ("--dry-run", "not supported"),
            ("--result-check=off", "not supported"),
            ("--concurrent-sessions=1", "not supported"),
        ):
            proc = run("--generator=redis",
                       "--target=redis://127.0.0.1:6379/0", extra)
            self.assertNotEqual(proc.returncode, 0, extra)
            self.assertIn(needle, proc.stderr, extra)

    def test_invalid_numeric_and_prefix_rejected(self):
        proc = run("--generator=redis", "--target=redis://127.0.0.1:6379/0",
                   "--statement-timeout-ms=0")
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("statement-timeout-ms", proc.stderr)
        proc = run("--generator=redis", "--target=redis://127.0.0.1:6379/0",
                   "--max-queries=-1")
        self.assertNotEqual(proc.returncode, 0)
        proc = run("--generator=redis", "--target=redis://127.0.0.1:6379/0",
                   "--redis-key-prefix=bad*glob")
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("redis-key-prefix", proc.stderr)

    def test_invalid_skip_file_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "bad.list"
            path.write_text("command bad.name\n", encoding="utf-8")
            proc = run("--generator=redis",
                       "--target=redis://127.0.0.1:6379/0",
                       f"--skip-file={path}")
            self.assertNotEqual(proc.returncode, 0)
            self.assertIn("invalid --skip-file", proc.stderr)


class _ResetProxy:
    """Forward RESP traffic to Redis and blackhole one request once."""

    def __init__(self, backend_host, backend_port, inject_at):
        self.backend = (backend_host, backend_port)
        self.inject_at = inject_at
        self.requests = 0
        self.injected = False
        self.lock = threading.Lock()
        self.listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(8)
        self.port = self.listener.getsockname()[1]
        self.closed = False
        self.thread = threading.Thread(target=self._accept_loop, daemon=True)
        self.thread.start()

    def close(self):
        self.closed = True
        try:
            self.listener.close()
        except OSError:
            pass

    def _accept_loop(self):
        while not self.closed:
            try:
                client, _ = self.listener.accept()
            except OSError:
                return
            threading.Thread(target=self._handle, args=(client,),
                             daemon=True).start()

    @staticmethod
    def _read_request(f):
        line = f.readline()
        if not line:
            return None
        raw = line
        if not line.startswith(b"*"):
            return raw
        count = int(line[1:-2])
        for _ in range(count):
            header = f.readline()
            if not header:
                return None
            raw += header
            if header.startswith(b"$"):
                size = int(header[1:-2])
                if size < 0:
                    continue
                data = f.read(size + 2)
                if len(data) != size + 2:
                    return None
                raw += data
        return raw

    def _handle(self, client):
        try:
            backend = socket.create_connection(self.backend, timeout=5)
        except OSError:
            client.close()
            return

        def to_client():
            try:
                while True:
                    data = backend.recv(4096)
                    if not data:
                        break
                    client.sendall(data)
            except OSError:
                pass
            finally:
                try:
                    client.shutdown(socket.SHUT_WR)
                except OSError:
                    pass

        threading.Thread(target=to_client, daemon=True).start()
        f = client.makefile("rb")
        try:
            while True:
                raw = self._read_request(f)
                if raw is None:
                    break
                drop = False
                with self.lock:
                    self.requests += 1
                    if not self.injected and self.requests == self.inject_at:
                        self.injected = True
                        drop = True
                if drop:
                    # Keep the socket open without replying so the client
                    # times out, then reconnects and resets its state.
                    while f.read(4096):
                        pass
                    break
                backend.sendall(raw)
        except OSError:
            pass
        finally:
            try:
                f.close()
            except OSError:
                pass
            try:
                client.close()
            except OSError:
                pass
            try:
                backend.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            try:
                backend.close()
            except OSError:
                pass


def resp_command(sock, args):
    payload = b"*%d\r\n" % len(args)
    for arg in args:
        data = arg.encode() if isinstance(arg, str) else arg
        payload += b"$%d\r\n%s\r\n" % (len(data), data)
    sock.sendall(payload)


def resp_read(f):
    line = f.readline()
    if not line:
        raise RuntimeError("eof")
    prefix, body = line[:1], line[1:-2]
    if prefix == b"+":
        return body.decode()
    if prefix == b"-":
        raise RuntimeError(body.decode())
    if prefix == b":":
        return int(body)
    if prefix == b"$":
        n = int(body)
        if n == -1:
            return None
        data = f.read(n)
        f.read(2)
        return data.decode()
    if prefix == b"*":
        n = int(body)
        if n == -1:
            return None
        return [resp_read(f) for _ in range(n)]
    raise RuntimeError(f"unsupported RESP prefix {prefix!r}")


def redis_scan_prefix(target, prefix):
    host_port, _, db = target[len("redis://"):].partition("/")
    host, _, port = host_port.partition(":")
    with socket.create_connection((host, int(port or 6379)), timeout=5) as s:
        f = s.makefile("rb")
        if db and int(db):
            resp_command(s, ["SELECT", db])
            resp_read(f)
        cursor = "0"
        found = []
        while True:
            resp_command(s, ["SCAN", cursor, "MATCH", prefix + ":*", "COUNT", "1000"])
            reply = resp_read(f)
            cursor, keys = reply
            found.extend(keys)
            if cursor == "0":
                break
        return found


class LiveChecks(unittest.TestCase):
    @unittest.skipUnless(REDIS_TARGET, "SQLSMITH_REDIS_TARGET is not set")
    def test_live_random_queries_and_cleanup(self):
        with tempfile.TemporaryDirectory() as tmp:
            prefix = f"pgfuzz_cli_{os.getpid()}"
            evidence = Path(tmp) / "evidence"
            report = Path(tmp) / "report.json"
            proc = run("--generator=redis", f"--target={REDIS_TARGET}",
                       "--max-queries=400", "--seed=12345",
                       f"--redis-key-prefix={prefix}",
                       f"--evidence-dir={evidence}",
                       f"--report={report}")
            self.assertEqual(proc.returncode, 0, proc.stderr)
            self.assertTrue(report.exists())
            data = json.loads(report.read_text(encoding="utf-8"))
            self.assertEqual(data["dialect"], "redis")
            self.assertEqual(data["counts"]["generated"], 400)
            self.assertEqual(data["counts"]["unexpected_errors"], 0)
            self.assertEqual(data["counts"]["result_mismatches"], 0)
            self.assertEqual(data["counts"]["timeouts"], 0)
            self.assertGreater(data["counts"]["result_checked"], 100)
            self.assertGreater(data["redis"]["available_commands"], 30)
            self.assertEqual(data["redis"]["unavailable_commands"], [])
            self.assertTrue(data["redis"]["fixture_ok"])
            self.assertTrue(data["redis"]["cleanup_ok"])
            self.assertGreater(data["redis"]["cleanup_removed_keys"], 0)
            self.assertEqual(redis_scan_prefix(REDIS_TARGET, prefix), [])
            run_dir = Path(data["evidence"]["run_dir"])
            for name in ("queries.jsonl", "errors.jsonl", "summary.json",
                         "manifest.json", "pre_test_fixtures.redis",
                         "post_test_cleanup.json", "repro"):
                self.assertTrue((run_dir / name).exists(), name)

    @unittest.skipUnless(REDIS_TARGET, "SQLSMITH_REDIS_TARGET is not set")
    def test_live_skip_command_rule(self):
        with tempfile.TemporaryDirectory() as tmp:
            skip_file = Path(tmp) / "skip.list"
            skip_file.write_text("# skip SET command\ncommand set\n", encoding="utf-8")
            report = Path(tmp) / "report.json"
            prefix = f"pgfuzz_cli_skip_{os.getpid()}"
            proc = run("--generator=redis", f"--target={REDIS_TARGET}",
                       "--max-queries=100", "--seed=7",
                       f"--redis-key-prefix={prefix}",
                       f"--skip-file={skip_file}",
                       f"--report={report}")
            self.assertEqual(proc.returncode, 0, proc.stderr)
            data = json.loads(report.read_text(encoding="utf-8"))
            self.assertIn("SET", data["redis"]["skipped_commands"])
            self.assertNotIn("SET", data["redis"]["command_stats"])
            self.assertEqual(data["counts"]["unexpected_errors"], 0)
            self.assertEqual(data["counts"]["result_mismatches"], 0)
            self.assertEqual(redis_scan_prefix(REDIS_TARGET, prefix), [])

    @unittest.skipUnless(REDIS_TARGET, "SQLSMITH_REDIS_TARGET is not set")
    def test_live_default_prefix_is_unique_and_cleaned(self):
        with tempfile.TemporaryDirectory() as tmp:
            report = Path(tmp) / "report.json"
            proc = run("--generator=redis", f"--target={REDIS_TARGET}",
                       "--max-queries=40", "--seed=99",
                       f"--report={report}")
            self.assertEqual(proc.returncode, 0, proc.stderr)
            data = json.loads(report.read_text(encoding="utf-8"))
            prefix = data["redis"]["key_prefix"]
            self.assertRegex(prefix, r"^sqlsmith_redis_99_\d+$")
            self.assertTrue(data["redis"]["cleanup_ok"])
            self.assertEqual(redis_scan_prefix(REDIS_TARGET, prefix), [])

    @unittest.skipUnless(REDIS_TARGET, "SQLSMITH_REDIS_TARGET is not set")
    def test_live_pre_test_disabled(self):
        parsed = urlparse(REDIS_TARGET)
        if parsed.username or parsed.password:
            self.skipTest("proxy test uses unauthenticated target")
        with tempfile.TemporaryDirectory() as tmp:
            evidence = Path(tmp) / "evidence"
            report = Path(tmp) / "report.json"
            prefix = f"pgfuzz_cli_nopre_{os.getpid()}"
            proc = run("--generator=redis", f"--target={REDIS_TARGET}",
                       "--max-queries=150", "--seed=99", "--pre-test=0",
                       f"--redis-key-prefix={prefix}",
                       f"--evidence-dir={evidence}",
                       f"--report={report}")
            self.assertEqual(proc.returncode, 0, proc.stderr)
            data = json.loads(report.read_text(encoding="utf-8"))
            self.assertEqual(data["redis"]["fixture_commands"], 0)
            self.assertEqual(data["counts"]["result_mismatches"], 0)
            self.assertEqual(data["counts"]["unexpected_errors"], 0)
            self.assertTrue(data["redis"]["cleanup_ok"])
            run_dir = Path(data["evidence"]["run_dir"])
            self.assertFalse((run_dir / "pre_test_fixtures.redis").exists())
            self.assertEqual(redis_scan_prefix(REDIS_TARGET, prefix), [])

    @unittest.skipUnless(REDIS_TARGET, "SQLSMITH_REDIS_TARGET is not set")
    def test_live_timeout_reconnects_and_resets_state(self):
        parsed = urlparse(REDIS_TARGET)
        if parsed.scheme != "redis" or parsed.username or parsed.password:
            self.skipTest("proxy test requires unauthenticated redis:// target")
        host = parsed.hostname or "127.0.0.1"
        port = parsed.port or 6379
        proxy = _ResetProxy(host, port, inject_at=12)
        try:
            with tempfile.TemporaryDirectory() as tmp:
                evidence = Path(tmp) / "evidence"
                report = Path(tmp) / "report.json"
                prefix = f"pgfuzz_cli_reset_{os.getpid()}"
                target = f"redis://127.0.0.1:{proxy.port}/0"
                proc = run("--generator=redis", f"--target={target}",
                           "--max-queries=120", "--seed=4242",
                           "--statement-timeout-ms=250",
                           f"--redis-key-prefix={prefix}",
                           f"--evidence-dir={evidence}",
                           f"--report={report}", timeout=60)
                self.assertEqual(proc.returncode, 0, proc.stderr)
                data = json.loads(report.read_text(encoding="utf-8"))
                self.assertTrue(proxy.injected)
                self.assertGreaterEqual(data["counts"]["timeouts"], 1)
                self.assertEqual(data["counts"]["result_mismatches"], 0)
                self.assertEqual(data["counts"]["unexpected_errors"], 0)
                self.assertGreaterEqual(data["redis"]["reconnects"], 1)
                self.assertGreaterEqual(
                    data["redis"]["state_resets_after_transport"], 1)
                self.assertTrue(data["redis"]["fixture_ok"])
                self.assertTrue(data["redis"]["cleanup_ok"])
                self.assertEqual(redis_scan_prefix(REDIS_TARGET, prefix), [])
        finally:
            proxy.close()


if __name__ == "__main__":
    unittest.main()