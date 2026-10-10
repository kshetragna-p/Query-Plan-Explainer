# Security model

This is a query-*analysis* tool. People will paste arbitrary SQL into it, point it at
databases that matter, and run it in a browser. That combination has three ways to go
badly wrong — a destructive statement reaching the database, a credential reaching the
browser, and a query pinning the server — and this document says what stops each.

The short version:

```
         BROWSER (untrusted)                 SERVER (trusted)
    ┌───────────────────────────┐      ┌──────────────────────────────┐
    │  React UI (Milestone 8)   │      │  qpe-pg                      │
    │          │                │      │    │                         │
    │  TypeScript wrapper       │      │    ├── SqlPolicy gate        │
    │          │                │      │    ├── read-only session     │
    │  WebAssembly module       │      │    ├── statement timeout     │
    │   • parses                │      │    └── libpq                 │
    │   • plans                 │      │         │                    │
    │   • optimizes             │      └─────────┼────────────────────┘
    │   • estimates             │                ▼
    │                           │           PostgreSQL
    │   NO network              │      (ideally a read-only role)
    │   NO credentials          │
    │   NO database connection  │
    └───────────────────────────┘
```

The browser side has no database access **by construction, not by policy**. There is no
function in the WebAssembly API that takes a host, a port or a password, because the
module has no sockets at all.

---

## 1. Destructive SQL

### Three independent layers

A query-analysis tool must not be able to modify the database it analyses. Someone will
type `DROP TABLE users` just to see what plan it produces.

| Layer | What it is | What it catches |
|---|---|---|
| 1. `SqlPolicy` | Our allowlist gate, in `core/src/db/sql_policy.cpp` | Anything not positively recognised as read-only, before a byte is sent |
| 2. Read-only session | `SET default_transaction_read_only = on` at connect time | Anything that slipped past layer 1 |
| 3. Read-only role | A PostgreSQL role without write privileges | Anything that slipped past layers 1 and 2, including a bug in them |

Three, because the cost of being wrong once is someone's data. Layer 3 is the only one
PostgreSQL itself enforces, so it is the one to rely on.

**It is created by default and tested.** `db/readonly-role.sql` creates the `qpe_ro`
role — CONNECT, USAGE and SELECT, nothing else, no CREATE on the schema so it cannot
make itself a table to write to — and `scripts/local-postgres.sh load` runs it. Connect
as that role with:

```bash
eval "$(./scripts/local-postgres.sh env-readonly)"
```

Two live tests prove it, and the only honest way to write them was to **bypass our own
gate**: `executeInternal` skips `SqlPolicy` and the first statement turns off the
read-only session setting, so whatever refuses the write afterwards is the server
enforcing a privilege.

| Statement, with layers 1 and 2 disabled | PostgreSQL's answer |
|---|---|
| `INSERT INTO users …` | permission denied for table users |
| `UPDATE users SET age = 1 …` | permission denied for table users |
| `DELETE FROM users …` | permission denied for table users |
| `CREATE TABLE …` | permission denied for schema public |
| `DROP TABLE orders` | must be owner of table orders |

`PostgresLive.TheReadOnlyRoleCanReadEverythingTheToolNeeds` is the counterpart: the
whole application — table reads, the `information_schema` catalog, the `pg_stats`
import — works as this role, so recommending it is advice that can actually be
followed.

Until Milestone 9 this layer was recommended and never created. A security layer
nobody has run is a plan, not a layer.

### Why the gate is an allowlist

It **fails closed**: anything it does not positively recognise as read-only is refused.
An allowlist that rejects a valid query is an inconvenience; a denylist that misses one
destructive form is a lost table.

It is not a full SQL parser. We *have* one (Milestone 2), but it only understands our
frozen subset, and the gate has to make a safe decision about strings the parser cannot
read at all.

### What it refuses beyond the obvious

The obvious cases — `INSERT`, `UPDATE`, `DELETE`, `DROP`, `ALTER`, `TRUNCATE`, `CREATE`,
`GRANT`, `REVOKE` — are the easy half. These are the ones a naive gate lets through:

| Attempt | Why it looks safe | Why it is not |
|---|---|---|
| `SELECT 1; DROP TABLE users` | Read-only leading keyword | libpq's simple query protocol runs **every** statement in the string |
| `SELECT * INTO backup FROM users` | A `SELECT` | `INTO` creates a table |
| `WITH d AS (DELETE FROM orders RETURNING *) SELECT * FROM d` | Starts with `WITH` | A data-modifying CTE deletes rows |
| `EXPLAIN DELETE FROM users` | `EXPLAIN` does not execute | `EXPLAIN ANALYZE` does |
| `COPY (SELECT 1) TO PROGRAM 'curl ...'` | A `SELECT` inside | `PROGRAM` runs a shell command on the server |
| `DO $$ BEGIN DROP TABLE users; END $$` | Not obviously DDL | A procedural block runs anything |
| `SELECT 'unterminated` | — | If we cannot tell whether a `;` is inside a string, we must not guess |

### Four bugs this had, and what they teach

The first version of the gate ran its checks over text with comments stripped but **string
literal contents intact**. That produced three false positives and one false negative:

```
SELECT c FROM t WHERE city = 'INTO'            was refused as SELECT ... INTO
SELECT c FROM t WHERE n = 'run PROGRAM now'    was refused as COPY ... TO PROGRAM
SELECT c FROM t WHERE c = 'a;b'                was refused as multiple statements
SELECT $$a; b$$ FROM t                         was refused as multiple statements
SELECT $$unterminated                          was ALLOWED
```

The false positives matter as much as the false negative: a safety feature that rejects
valid queries is a safety feature someone switches off. The last one is the dangerous
direction — the dollar-quote scanner used a character class that included `$`, so it ran
straight past the closing delimiter and never recognised the quote at all.

The fix was one function: `stripCommentsAndBlankLiterals`, which every structural check
now uses. It keeps a literal's delimiters and position while blanking its contents, so a
keyword or separator *inside* a literal is invisible to the checks and the statement's
shape is unchanged. All five cases are regression-tested.

### The gate runs before the wire

`PostgresAdapter::execute` calls `SqlPolicy::check` **first**. There is a test that proves
the ordering by pointing the adapter at a port where nothing listens and asserting that a
`DROP TABLE` is refused with `RejectedByPolicy` rather than `ConnectionFailed`.

### Frontend validation is not the gate

`qpe_check_policy` exists in the WebAssembly API so an editor can warn before the user
presses Run. Its response includes a field saying so:

```json
{ "allowed": false, "advisoryOnly": "This check is for editor feedback. The gate that
  protects the database runs server-side, on the same side of the trust boundary as the
  connection." }
```

Anyone can bypass it by calling the server endpoint directly. That is exactly why it is
not the real check.

---

## 2. Credentials

### Where they live

In the environment, read once by `ConnectionConfig::fromEnvironment()`. Nowhere else.

### Where they must never live

- React or TypeScript source
- the WebAssembly module
- `localStorage`, `sessionStorage`, cookies, or any browser storage
- the Git repository
- a log line, an error message, or a CLI banner

### What enforces it

| Check | Where |
|---|---|
| `ConnectionConfig` has no default password | `database.hpp`, and a test asserts it |
| `describe()` never includes the password | a test supplies `"SuperSecret123!"` and asserts it does not appear |
| `.env` is gitignored | `.gitignore`, and `make check-secrets` fails if it is ever tracked |
| No password assignment in source | `make check-secrets` greps C++ and TypeScript |
| No frontend source mentions a connection | `make check-secrets` greps `ts/` for `libpq`, `PGPASSWORD`, `postgres://` |
| The WebAssembly boundary does not link libpq | `make check-secrets` greps `wasm/` |
| `docker-compose.yml` has no literal password | `${POSTGRES_PASSWORD:?...}` makes Compose refuse to start without one |

`make check-secrets` runs as part of `make verify`.

### The two-binary split

`qpe` analyses SQL. `qpe-pg` talks to the database. Two binaries, not one with a flag:

- `qpe` does not link libpq and has no code path that could open a connection, so there is
  nothing to review on that side. It is also the binary that compiles to WebAssembly.
- `qpe-pg` reads credentials and opens connections, and never runs in a browser.

One binary with a flag would make the separation a convention someone has to remember. As
two targets it is a property of the build.

---

## 3. SQL injection

### Our own queries

The statistics provider and the catalog provider build SQL containing table names, which
are the one piece of caller-supplied text that reaches them. They go through
`quoteSqlLiteral`, which wraps in single quotes and doubles any internal quote:

```
x'; DROP TABLE users; --    becomes    'x''; DROP TABLE users; --'
```

Tested against the obvious attack, with an assertion stronger than a substring match:
every `'` followed by `;` must be part of a doubled quote, and the total quote count must
be even. A lone `';` would mean the literal closed and the rest became executable.

**Parameterised queries would be better**, and are the right fix if this grows. A list of
names cannot be a single parameter without an array type, which is why it is quoting
today — stated here rather than left as an unexamined choice.

### The user's query

It is not escaped, parameterised or rewritten, and it should not be: the whole product is
"show me the plan for *this* SQL". It is instead:

1. classified by the policy gate, and refused unless read-only;
2. sent as a single statement (the gate refuses any string containing a separator);
3. run in a read-only transaction with a statement timeout;
4. ideally run as a role that cannot write.

A query that reads data it should not see is an **authorisation** problem, and
authorisation belongs to the database. Connect as a role that can see only what the user
should see. This tool cannot substitute for that and does not try.

---

## 4. EXPLAIN ANALYZE executes the query

`EXPLAIN` plans. `EXPLAIN ANALYZE` **runs**. That is the whole point of it — actual row
counts and times only exist if the query executed — and it is also a loaded gun in a tool
whose other operations are all free of side effects.

What this project does about it:

- `explainAnalyze()` takes an `acknowledgeExecution` flag and refuses without it. Not
  redundant: every other path in the adapter is guaranteed not to execute anything, and a
  caller reaching this one steps outside that guarantee. The flag puts the decision at the
  call site where a reviewer sees it.
- The policy verdict carries `executesQuery`, so a UI can warn *before* the user commits.
- The CLI prints `*** EXPLAIN ANALYZE EXECUTES THE QUERY. ***` and says why it is still
  safe (the statement passed the read-only gate, so it cannot modify data).
- The statement timeout bounds how long it can run.

What remains: a `SELECT` can be expensive without being destructive. A statement timeout
is the answer, and `QPE_STATEMENT_TIMEOUT_MS` sets it (15 seconds by default, capped at an
hour so a typo cannot remove it).

---

## 5. Denial of service

| Risk | Mitigation |
|---|---|
| A runaway query pinning the server | `statement_timeout`, set at connect time |
| A connection left open in a transaction | `idle_in_transaction_session_timeout` |
| Deeply nested SQL overflowing the parser's stack | **Not mitigated.** See below. |
| Deeply nested JSON overflowing the reader's stack | Depth cap of 256 in `json_parser.cpp` |
| A huge result set exhausting memory | **Not mitigated.** libpq buffers the whole result. |

Two honest gaps:

**The SQL parser has no depth guard.** It is recursive descent, so a pathologically deep
expression (`a AND a AND a AND …` tens of thousands deep) would overflow the stack. Real
databases guard this: PostgreSQL has `max_stack_depth`. Adding one is a small, separate
change, and it is on the Milestone 8 list.

**Results are not streamed.** `PQexec` buffers the entire result set in memory before
returning. For an analysis tool whose `run` command is a convenience this is acceptable,
but a `SELECT *` against a large table will allocate proportionally. `PQsetSingleRowMode`
is the fix.

---

## 6. The browser's trust boundary

The WebAssembly module is the interesting case, because it runs code the user cannot
inspect in an environment the operator does not control.

**It has no network access.** Not restricted — absent. A standalone wasm module's only
imports are the WASI surface, and `wasm/dist/qpe.wasm`'s imports are stubbed to return
`ENOSYS`; the TypeScript wrapper generates those stubs from the module's own import list
and the smoke test asserts the module never needs them. There is no socket API to reach
for.

**It has no credentials**, because it has nothing to use them with.

**It is a pure function.** `qpe_analyze_query` takes a string and returns a string, with
no state between calls. So:

- nothing to leak between two users of the same page;
- nothing to clean up, so no lifetime bug across the language boundary;
- safe to call concurrently from several workers.

**What a malicious page could do**: analyse SQL. That is all the module does. It cannot
read the host page's DOM, make a request, or touch storage.

**What a malicious *query* could do**: consume CPU inside the module. The parser is
recursive (see §5), so a deeply nested expression could overflow the module's 5 MiB stack
and trap. A trap kills the module instance, not the page, and the wrapper turns it into a
JSON error rather than an unhandled exception. Reloading the module recovers.

### What Milestone 8 must get right

The React UI will need to run queries against PostgreSQL, and it must do that through a
server-side endpoint. Specifically:

```
   React  ──fetch──▶  server endpoint  ──▶  qpe-pg / libpq  ──▶  PostgreSQL
                            │
                            └── holds the credentials
                            └── runs SqlPolicy again, server-side
                            └── enforces per-user authorisation
```

**Not**:

```
   React  ──▶  PostgreSQL        (a credential in the browser)
   Browser WASM ──▶ socket       (impossible, and would be wrong if it were not)
```

The endpoint must re-run the policy gate. The browser's check is advisory, and an endpoint
that trusted it would be trusting its own client.

---

## 7. Reporting

This is an educational project, not a deployed service. If you find a way past any of the
above, the interesting thing to do is write the failing test — the `SqlPolicy` suite in
`tests/unit/sql_policy_test.cpp` is written as a list of attacks and is the right place
for one more.
