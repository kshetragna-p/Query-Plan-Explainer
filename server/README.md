# The server-side PostgreSQL boundary

A small HTTP server whose entire job is to be the one process that is allowed to know
a database credential.

## Why this exists

Milestone 7 drew a trust boundary and argued for it in [`SECURITY.md`](../SECURITY.md):
analysis is pure computation and runs in the browser as WebAssembly; anything that
touches PostgreSQL runs server-side. Milestone 8 is the first milestone with a browser
in it, so the boundary needs an actual process on the server side of itself.

It is deliberately the smallest thing that can hold that position:

```
browser  ──HTTP──▶  server/qpe-server.mjs  ──execFile──▶  build/cli/qpe-pg  ──libpq──▶  PostgreSQL
   │                        │                                    │
   no credential    the only holder of              the read-only gate,
   no libpq         PGPASSWORD, from its            the session settings,
   no socket        own environment                 the schema and statistics
```

## Why it shells out to `qpe-pg` instead of reimplementing anything

Because the alternative is two implementations of the same rules, and the second one is
always the one with the bug. `qpe-pg` already holds the read-only gate, the
`default_transaction_read_only` session setting, the statement timeout, the
`information_schema` catalog read, the `pg_stats` import and the plan comparison — all
of it tested, including against a live server. A Node reimplementation of the SQL
safety check would be a *second* gate that could disagree with the first, and the
disagreement would be discovered in production.

So this server does no SQL analysis of its own. It validates the *shape* of a request,
spawns the binary, and relays one JSON document. Everything it refuses, it refuses for
a reason that has nothing to do with what the SQL means.

The cost of that choice is a process per request, which is fine for a developer tool
and is listed as a Milestone 9/10 concern in the milestone report. It is not fine for a
public deployment, and the README says so.

## What it does itself

| Guard | Why |
|---|---|
| `execFile` with an argv array, never a shell | SQL arrives as `argv[n]`, so there is no string for a shell to re-parse. No quoting rules to get right |
| 64 KB request-body cap | A query is a query, not an upload |
| 20 s subprocess timeout, process killed on expiry | Bounds the damage an expensive-but-legal `SELECT` can do to the server side. `statement_timeout` bounds it on the database side |
| `acknowledgeExecution: true` required for `explain-analyze` / `compare-analyze` | `EXPLAIN ANALYZE` runs the query. The flag makes "the user was told" a property of the request rather than of the UI's good intentions. **This is an intent check, not a security control** — the gate is what makes it safe, and the gate is in C++ |
| `databaseMessage` stripped unless `QPE_DEV_ERRORS=1` | PostgreSQL's own error text can name schemas, functions and internal queries |
| Loopback bind by default (`127.0.0.1`) | Nothing here authenticates a caller, so it must not be reachable from off the machine unless someone deliberately changes `QPE_SERVER_HOST` |
| No credential in any response | The only connection information returned is `ConnectionConfig::describe()`, which prints host, port, database and user — never the password |

## Running it

```bash
eval "$(./scripts/local-postgres.sh env)"    # or: set -a; . ./.env; set +a
node server/qpe-server.mjs                   # http://127.0.0.1:5174
```

Environment:

| Variable | Default | Meaning |
|---|---|---|
| `QPE_SERVER_PORT` | `5174` | Listen port |
| `QPE_SERVER_HOST` | `127.0.0.1` | Listen address. Change this only deliberately |
| `QPE_PG_BINARY` | `build/cli/qpe-pg` | Path to the CLI |
| `QPE_SERVER_TIMEOUT_MS` | `20000` | Subprocess timeout |
| `QPE_DEV_ERRORS` | unset | `1` includes PostgreSQL's own error text in responses |
| `PGHOST`, `PGPORT`, `PGDATABASE`, `PGUSER`, `PGPASSWORD`, `PGSOCKETDIR` | — | Passed through to `qpe-pg` |

## Endpoints

| Method | Path | Body | Notes |
|---|---|---|---|
| `GET` | `/api/health` | — | Never touches the database. Reports whether the binary exists and whether a database is configured |
| `GET` | `/api/database/status` | — | `qpe-pg ping` |
| `GET` | `/api/database/statistics` | — | `qpe-pg stats` |
| `POST` | `/api/database/run` | `{sql}` | `qpe-pg run` |
| `POST` | `/api/database/explain` | `{sql}` | Does **not** execute the query |
| `POST` | `/api/database/explain-analyze` | `{sql, acknowledgeExecution: true}` | **Executes** the query |
| `POST` | `/api/database/compare` | `{sql, analyze?, acknowledgeExecution?}` | `analyze: true` executes |

Every response is `{ok: true, ...}` or `{ok: false, stage, message, error}`. A refused
statement is `ok: false` with `stage: "policy"` and HTTP 200 — it is a normal answer to
a reasonable question ("what would `DROP TABLE` do?"), not a server fault.
