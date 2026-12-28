# Redis backend (phase 1)

`pg_fuzz` can fuzz a live Redis-compatible server through a standalone, dependency-free RESP2 backend. The backend is intentionally separate from the SQL generator hierarchy: it reuses the existing `run_report` evidence/report writer, `skip_filter` rules, deterministic `--seed` model, CLI lifecycle flags and exit-code contract, while replacing SQL parsing/catalog/model layers with Redis equivalents.

## Scope of phase 1

Supported:

- Standalone Redis and Valkey servers over plain RESP2 TCP connections.
- Optional password/username authentication (`AUTH`) and logical database selection (`SELECT`) from the target URI.
- Live metadata discovery from `INFO server` and `COMMAND INFO` for the implemented command set.
- Safe core data-structure commands only (41 commands across 7 families), deterministic `pre_test` fixtures, prefix-scoped cleanup, and an in-memory result model that verifies every normal reply and expected error class.
- Reusing `--seed`, `--max-queries`, `--max-seconds`, `--evidence-dir`, `--report`, `--statement-timeout-ms`, `--pre-test`, `--skip-file`, `--verbose`, `--dump-all-queries` and `--fail-on-unexpected`.

Explicitly not supported in phase 1:

- TLS (`rediss://` is rejected with a clear error).
- Redis Cluster, Sentinel or replica topologies (`INFO server` must report `redis_mode:standalone`).
- Transactions (`MULTI`/`EXEC`), Lua (`EVAL`/`FCALL`), blocking commands, pub/sub, streams, TTL/expiry commands, `DUMP`/`RESTORE`, modules, and administrative/configuration commands.
- SQL-only options (`--parser`, `--dry-run`, `--result-check`, `--concurrent-sessions`, `--rng-state`, `--grammar-coverage`, etc.) are rejected before any Redis command is sent.

## Invocation

```sh
# Minimal live run against a local standalone Redis instance.
./build/sqlsmith \
  --generator=redis \
  --target=redis://127.0.0.1:6379/0 \
  --max-queries=5000 --seed=12345 \
  --redis-key-prefix=pgfuzz_demo \
  --evidence-dir=/tmp/pgfuzz-redis-evidence \
  --report=/tmp/pgfuzz-redis-report.json

# Password + non-default database (URI is redacted in reports/evidence).
./build/sqlsmith \
  --target=redis://:secret@127.0.0.1:6379/3 \
  --max-queries=1000 --statement-timeout-ms=1000
```

Target URI syntax: `redis://[[username]:password@]host:port[/db]` (IPv6 hosts use brackets). Default port is `6379`, default database is `0`. `--generator=redis` or a `redis://` target selects the backend; a conflicting SQL generator/target combination is rejected. `rediss://` is rejected.

Options:

| Option | Behaviour |
| --- | --- |
| `--generator=redis` | Selects the Redis backend (optional when `--target=redis://...`). |
| `--target=redis://...` | Required; password is redacted in manifests, reports and evidence. |
| `--redis-key-prefix=STR` | Key namespace prefix (1–96 chars from letters, digits, `_`, `-`, `.`, `:`). Default `sqlsmith_redis_<seed>_<pid>`. Use a dedicated ephemeral prefix; cleanup deletes every key matching `<prefix>:*`. Pass an explicit prefix when replaying a recorded seed for identical key names. |
| `--pre-test[=0\|1\|false\|off]` | Enabled by default; creates five fixture keys (`f:string`, `f:list`, `f:hash`, `f:set`, `f:zset`). `--pre-test=0` starts with an empty keyspace and skips fixture evidence. |
| `--statement-timeout-ms=N` | Socket connect/read/write and per-command timeout in ms (default 2000, range 1–3600000). |
| `--max-queries=N`, `--max-seconds=N` | Bounds for generated commands; no limit when omitted. |
| `--seed=N` | Deterministic `std::mt19937_64` seed for command selection and argument generation. |
| `--skip-file=FILE` | Supports `command <name>` (also `cmd` / `redis_command`) rules; skips matching implemented commands. SQL `target`/`package.member`/`feature` rules are ignored by the Redis backend. |
| `--evidence-dir=DIR`, `--report=PATH` | Standard run evidence directory and JSON report. |
| `--fail-on-unexpected` | Exit non-zero when unexpected errors, timeouts or result mismatches are recorded. |
| `--verbose`, `--dump-all-queries` | Progress summary to stderr and per-command printing. |
| `--safe-only` | Accepted and recorded; the phase-1 command set is safe-only by default, so it does not change generation. |

## Implemented command set

Commands are validated against live `COMMAND INFO` arity and key metadata before execution; commands unavailable on the connected server are omitted from generation. Commands are grouped into report families:

| Family | Commands |
| --- | --- |
| `redis.protocol` | `PING`, `ECHO` |
| `redis.key` | `DEL`, `EXISTS`, `TYPE`, `RENAME`, `RENAMENX` |
| `redis.string` | `SET`, `GET`, `STRLEN`, `APPEND`, `INCR`, `DECR`, `INCRBY`, `DECRBY` |
| `redis.list` | `LPUSH`, `RPUSH`, `LPOP`, `RPOP`, `LLEN`, `LINDEX`, `LRANGE`, `LSET`, `LREM` |
| `redis.hash` | `HSET`, `HGET`, `HDEL`, `HEXISTS`, `HLEN`, `HSTRLEN` |
| `redis.set` | `SADD`, `SREM`, `SISMEMBER`, `SCARD` |
| `redis.zset` | `ZADD`, `ZREM`, `ZCARD`, `ZSCORE`, `ZRANK`, `ZREVRANK`, `ZRANGE` |

`SET` only emits `NX`/`XX` modifiers. `ZADD` only emits integer scores and does not emit `NX`/`XX`/`GT`/`LT`. `LPOP`/`RPOP` do not emit the optional count argument. Dangerous/administrative commands (`FLUSHALL`, `FLUSHDB`, `SHUTDOWN`, `SAVE`, `BGSAVE`, `CONFIG`, `DEBUG`, `MODULE`, `CLUSTER`, `REPLICAOF`, `SLAVEOF`, `MIGRATE`, `EVAL`, `SCRIPT`, `MONITOR`, `CLIENT`, `KEYS`, etc.) are never generated.

## Metadata discovery

1. Connect, optionally `AUTH`, optionally `SELECT`, then `PING` (expects `PONG`).
2. `INFO server`: parse `redis_version` / `valkey_version`, `server_name`, and `redis_mode`; require `redis_mode=standalone` (defaulting to standalone when the field is absent).
3. `COMMAND INFO <implemented names>`: parse command arity, first-key/last-key/step metadata and flags; reject malformed entries. Generation only uses commands present in this live catalog. Each generated command is revalidated locally against arity and key positions before it is sent.

## Generator and model

- **Key pool (25 keys):** five fixture keys `<prefix>:f:{string,list,hash,set,zset}` and twenty dynamic keys `<prefix>:k:0..19`. The generator biases selection toward keys of the matching type or existing keys, while still exercising missing keys and wrong-type operations. `RENAME`/`RENAMENX` use distinct source/destination keys.
- **Values:** printable strings, arbitrary binary bytes including NUL/CR/LF, empty strings, small integers, int64 boundary strings (`9223372036854775807`, `-9223372036854775808`), and structured binary payloads. `INCRBY`/`DECRBY` include small increments and rare int64 boundary increments. List push, hash field, set member and sorted-set member generation reuses existing elements or duplicate arguments to exercise update/no-op/multi-remove paths.
- **Fixtures:** when `pre_test` is enabled, the model is initialized by executing and verifying the five deterministic fixture commands (`SET`, `RPUSH`, `HSET`, `SADD`, `ZADD`). Failures abort with exit code 2 and still run prefix cleanup.
- **Result checking:** before each command, a copy of the model predicts the reply and next state. The live copy becomes authoritative only when the server reply matches the prediction exactly (integer, bulk/simple string, array, nil) or matches the predicted error class token (`WRONGTYPE`, `ERR`, ...). Error wording beyond the first token is intentionally compared by class for cross-version compatibility; unexpected error classes are result mismatches.
- **Model semantics:** standalone implementation of all 41 commands with binary-safe strings/lists/hashes/sets and integer-scored sorted sets (score order, lexicographic tie order, rank/reverse rank, inclusive negative ranges). Integer parsing mirrors Redis `string2ll` (`0` or optional `-` followed by non-zero digit sequence; leading zeroes, `+` and `-0` rejected). `DECRBY` checks `LLONG_MIN` before key lookup and returns `ERR decrement would overflow` exactly as Redis does; `INCRBY LLONG_MIN` remains valid when the mathematical result fits. Empty collections delete their key. `RENAME`/`RENAMENX` handle same-key and overwrite cases.
- **State resets:** on a result mismatch, the runner records the mismatch, deletes all keys matching `<prefix>:*`, replays fixtures (if enabled) and resets the model before continuing. On a timeout, connection loss or RESP protocol error, the runner reconnects (up to three attempts) and performs the same keyspace + fixture + model reset, because the failed command may have executed on the server. Reset counters are reported separately for mismatch and transport failures.

## Lifecycle, cleanup and safety

1. Connect and load live catalog; validate skip-filtered commands.
2. Create evidence run directory and report context.
3. Execute and verify `pre_test` fixtures (unless disabled).
4. Run the random command loop, checking every response against the model.
5. In `post_test` (and on pre-test failure/abort paths), scan the keyspace with `SCAN cursor MATCH <prefix>:* COUNT 500`, delete returned keys in batches of 200 with `DEL`, then rescan to verify zero residual keys. `FLUSHDB`/`FLUSHALL` are never used. Cleanup failure fails the run (exit code 1) and is recorded in `post_test_cleanup.json` and the report.

All operations use a single sequential connection. The backend never sends commands outside the prefix except read-only connection setup (`AUTH`, `SELECT`, `PING`), metadata queries (`INFO server`, `COMMAND INFO`) and prefix cleanup (`SCAN`, `DEL`).

## Evidence and report fields

Standard `sqlsmith-run-report-v1` fields are populated with `dialect="redis"`, `target` sanitized, `database.name="db<N>"`, `server_version`, `generator_version="<vendor>_<version>"`, `compatible_mode="resp2"` and per-family counts (`redis.protocol`, `redis.key`, `redis.string`, `redis.list`, `redis.hash`, `redis.set`, `redis.zset`).

Additional `redis` object in `summary.json` and the single-file report:

- `protocol`, `server_vendor`, `server_version`, `server_mode`, `key_prefix`
- `implemented_commands`, `available_commands`, `catalog_commands_loaded`, `unavailable_commands`, `skipped_commands`
- `fixture_commands`, `fixture_ok`
- `state_resets_after_mismatch`, `state_resets_after_transport`, `state_resets_total`, `reconnects`
- `cleanup_attempted`, `cleanup_ok`, `cleanup_removed_keys`, `cleanup_residual_keys`, `cleanup_error`
- `run_error`
- `command_stats`: per-command `generated`, `ok`, `expected_errors`, `mismatches`, `timeouts`, `transport_errors`

Evidence files:

- `queries.jsonl`: one record per generated command. `sql` contains the readable command plus `# RESP2 request hex: <exact encoded bytes>` so binary arguments are reproducible. `check_kind` is `model_exact` or `model_error`.
- `errors.jsonl`: deduplicated error fingerprints (`REDIS_ERR|...`, `REDIS_WRONGTYPE|...`, `REDIS_RESULT_MISMATCH|...`, transport/timeout codes).
- `pre_test_fixtures.redis`: header (`# Redis pre_test fixtures (key_prefix=...)`) and executed fixture commands (when `pre_test` is enabled).
- `post_test_cleanup.json`: cleanup policy (`scan_match_prefix_del`), prefix, removed/residual counts, error.
- `repro/error-<index>.sql` and `.rngstate`: failing command and replay pointer `{"generator":"redis","seed":<seed>,"query_index":<index>}`. Replay with the same `--seed` (and the original `--redis-key-prefix` for identical key names); the PRNG is not serialized as an opaque state.
- `rng_state.initial`: initial JSON pointer `{"generator":"redis","seed":<seed>}`.

## Verification snapshot (2026-12-28)

Verified on a Linux build with Redis 7.2.5 standalone (`127.0.0.1:56379`):

- Remote full build and `ctest --output-on-failure`: 12/12 tests passed, including `redis_unit` (RESP2 codec/URI/catalog/model/generator/skip rules) and `redis_cli` static checks.
- Live CLI suite with `SQLSMITH_REDIS_TARGET=redis://127.0.0.1:56379/0`: random query/cleanup run, skip-file `command set` filtering, `--pre-test=0`, and a transport-fault proxy test that injects a timeout and asserts reconnect + state reset counters; all passed with zero residual keys.
- Live random runs: 10,000 queries (`seed=20261228`) plus five 10,000-query runs (`seeds=11,22,33,44,55`) — 60,000 generated commands, 41/41 implemented commands executed, 0 result mismatches, 0 unexpected errors, 0 timeouts, all pre-test fixtures succeeded, all cleanups removed residual keys to zero and left `DBSIZE=0` on the dedicated instance.
- A 10,000-query run also surfaced a genuine model gap (`DECRBY key -9223372036854775808`: Redis returns `ERR decrement would overflow` before type/value checks even when the mathematical result fits); the model now mirrors this and has a regression unit test. Earlier AUTH + `SELECT` database smoke run confirmed password redaction in the report (`redis://:***@...`) and clean cleanup in database 3.

## Phase 2 candidates

- More data types/commands (expiry, `MGET`/`MSET`, `SET` options, list/hash/set/zset range/multi variants, `SCAN`/`TYPE` iteration, streams, HyperLogLog, bitmaps, geo).
- Transaction/Lua/blocking scenarios with explicit state assumptions, pipelining, and RESP3 negotiation.
- Cluster/Valkey differential runs with MOVED/ASK redirect handling and per-slot key prefixes.
- Stronger error-reason matching behind an opt-in strict mode, full PRNG state serialization for `--rng-state` replay, and a dedicated Redis coverage report (command-argument shape and branch coverage).