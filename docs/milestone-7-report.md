# Milestone 7 — Completion Record: PostgreSQL Integration & WebAssembly Bridge

**Scope delivered:** a real PostgreSQL backend (schema, seed data, connection
adapter), a read-only safety gate enforced in the engine, `EXPLAIN` and
`EXPLAIN ANALYZE` plan parsing, statistics imported from `pg_stats`, the catalog
read from `information_schema`, a structured comparison of our plan against
PostgreSQL's, and the same C++ core compiled to WebAssembly behind a C ABI with a
typed TypeScript wrapper.

**Scope explicitly not delivered:** the React UI. Milestone 8 builds that. There is
no React source in this repository, and the WebAssembly boundary is finished and
smoke-tested without one.

**Three statements up front, because they are the ones that matter:**

1. **PostgreSQL did not replace our optimizer.** Parsing, binding, relational
   algebra, rule-based optimization, join ordering, cardinality estimation, cost
   estimation and physical planning are all unchanged work done by our C++ code.
   PostgreSQL is an execution backend and a source of two things our engine cannot
   produce by itself: real statistics and actual row counts.

2. **Our cost numbers and PostgreSQL's are never combined.** Not in a ratio, not in
   a difference, not in a "speedup". §10 explains the type that makes writing such
   an expression a compile error rather than a code-review question.

3. **Nothing in the browser can reach a database.** The WebAssembly module has no
   function that accepts a host, a port or a credential. The trust boundary and the
   reasoning behind where it is drawn are in [`SECURITY.md`](../SECURITY.md).

---

## 1. Files

### Added

| File | Lines | Purpose |
|---|---|---|
| `core/src/db/database.hpp` | 196 | `DatabaseAdapter` interface, `DbOutcome<T>`, `ConnectionConfig`, `QueryResult` |
| `core/src/db/database.cpp` | 131 | Config from environment, `describe()` without the password, row access |
| `core/src/db/sql_policy.hpp` | 117 | The read-only gate's interface and its rationale |
| `core/src/db/sql_policy.cpp` | 388 | Comment/literal scanner, classification, the refusal rules |
| `core/src/db/fake_adapter.hpp` | 88 | Scripted adapter for tests, applying the *same* policy |
| `core/src/db/fake_adapter.cpp` | 121 | Call recording, including whether the backend was reached |
| `core/src/db/postgres_adapter.hpp` | 80 | The libpq-backed adapter's interface |
| `core/src/db/postgres_adapter.cpp` | 400 | The only translation unit including `libpq-fe.h`; stub when built without it |
| `core/src/db/postgres_plan.hpp` | 134 | `PostgresPlanNode` — every field `std::optional` |
| `core/src/db/postgres_plan.cpp` | 263 | `EXPLAIN (FORMAT JSON)` parsing, including per-loop row arithmetic |
| `core/src/db/postgres_statistics.hpp` | 174 | Statistics import, `StatisticOrigin`, `StatisticsImportReport` |
| `core/src/db/postgres_statistics.cpp` | 468 | `pg_class` / `pg_stats` → our `DatabaseStatistics`, with three conversions |
| `core/src/db/postgres_catalog.hpp` | 74 | Reading the real schema, and the bug that made it necessary |
| `core/src/db/postgres_catalog.cpp` | 164 | `information_schema` query + PostgreSQL-type → `DataType` mapping |
| `core/src/compare/plan_comparison.hpp` | 170 | `Measurement`, `PlanComparer`, the comparison report |
| `core/src/compare/plan_comparison.cpp` | 554 | Scan pairing, join summary, rendering, the never-combine rules |
| `core/src/api/analyze.hpp` | 82 | `analyzeQueryToJson` — the single entry point the frontend calls |
| `core/src/api/analyze.cpp` | 297 | Lex → bind → plan → optimize → physical → JSON, with structured errors |
| `core/src/common/parse_number.hpp` | 84 | `strtod`/`strtoll` wrappers, so `core/` needs no exceptions |
| `wasm/qpe_api.h` | 113 | The C ABI, and why it is a C ABI |
| `wasm/qpe_api.cpp` | 154 | Five exported functions, no state between calls |
| `wasm/CMakeLists.txt` | — | `qpe_wasm_api` static library (linked into the tests) + the wasm target |
| `cli/pgtool.cpp` | 385 | `qpe-pg`: ping, run, explain, explain-analyze, stats, compare, compare-analyze |
| `ts/src/contract.ts` | 422 | The published interface, as a discriminated union. No `any` |
| `ts/src/queryEngine.ts` | 365 | `QueryEngine.load()`, `analyzeQuery`, `checkPolicy`, WASI stubs |
| `ts/smoke-test.mjs` | 356 | 51 assertions against the real `.wasm` under Node |
| `ts/tsconfig.json`, `ts/package.json` | 48 | `strict` + `noUncheckedIndexedAccess` |
| `db/schema.sql` | 111 | 4 tables, PKs, FKs, CHECK constraints, 8 indexes |
| `db/seed.sql` | 159 | 50k users, 2k products, 200k orders, 500k order items — deterministic |
| `scripts/build-wasm.sh` | 150 | Toolchain detection, Emscripten or wasi-sdk, writes `build-info.json` |
| `scripts/local-postgres.sh` | 176 | `initdb`/start/load/reset/env/psql/status/destroy, no Docker needed |
| `docker-compose.yml` | 90 | The documented path. No credential in the file |
| `.env.example` | 50 | Variable names and a comment saying never to commit `.env` |
| `Makefile` | 213 | Every developer command, including `check-secrets` |
| `SECURITY.md` | 304 | Trust boundaries, the gate, credentials, DoS, reporting |
| `tests/unit/sql_policy_test.cpp` | 339 | 33 tests |
| `tests/unit/database_test.cpp` | 756 | 52 tests |
| `tests/unit/comparison_test.cpp` | 465 | 20 tests |
| `tests/unit/wasm_api_test.cpp` | 444 | 26 tests |
| `tests/unit/postgres_live_test.cpp` | 618 | 24 tests, against a real server |

### Modified

| File | Change |
|---|---|
| `core/src/catalog/schema.cpp` | Added `products.category` and the `order_items` table. **Additive only** — existing column indices unchanged, so no earlier test moved |
| `core/src/json/json_parser.cpp` | `kMaxDepth` 64 → 256 (§12) |
| `core/src/json/serialize_optimizer.cpp` | Emit `validationErrors`. Its absence made `fellBack` unactionable |
| `core/CMakeLists.txt` | `db/`, `compare/`, `api/` sources; optional libpq discovery |
| `cli/CMakeLists.txt` | The second binary, `qpe-pg` |
| `tests/CMakeLists.txt` | Five new test files; link `qpe_wasm_api` |
| `CMakeLists.txt` | `QPE_WITH_POSTGRES`, `QPE_WASM_BUILD` options |
| `.gitignore` | `.env`, `wasm/dist/`, `ts/node_modules/`, build dirs |
| `README.md` | Four new chapters; status, diagram, CLI and layout updated |

Nothing in `core/src/sql/`, `ast/`, `binder/`, `algebra/`, `plan/`, `opt/`, `stats/`,
`cost/` or `physical/` was modified. That is the measurable form of "preserve the
architecture from Milestones 1–6": the optimizer could not have been bent toward
PostgreSQL without touching one of those directories.

---

## 2. Where PostgreSQL sits, and what it is not

```
   Our C++ engine                           (knows nothing about PostgreSQL)
          │
          ├── Catalog        ◀── PostgresCatalogProvider ──┐
          ├── Statistics     ◀── PostgresStatisticsProvider┤
          │                                               │
          └── physical plan ──▶ PlanComparer ◀── PostgresPlanNode
                                                           │
                                                   DatabaseAdapter
                                                   ├── SqlPolicy (gate)
                                                   └── PostgresAdapter (libpq)
                                                           │
                                                     PostgreSQL server
```

Three properties of that drawing are the design:

* **The arrows into the engine carry data, not control.** A `Catalog` and a
  `DatabaseStatistics` are exactly the same types the engine has consumed since
  Milestones 3 and 6. The engine cannot tell whether they came from a fixture or
  from a server, which is why 658 of the 680 tests pass with no database at all.
* **The arrow out of the engine is a finished plan.** `PlanComparer` reads our
  physical plan and PostgreSQL's parsed plan. Neither planner can see the other
  while planning, so there is no feedback path by which PostgreSQL's decision
  could leak into ours.
* **`core/src/db/` is a leaf.** Nothing in `opt/`, `cost/` or `physical/` includes
  anything from `db/`. Grep is the proof, and it is a one-line check:
  `grep -rl 'db/' core/src/{opt,cost,physical,plan,binder}` returns nothing.

---

## 3. The adapter interface and the error model

```cpp
enum class DatabaseStatus { Ok, QueryFailed, ConnectionFailed, RejectedByPolicy, InternalError };

struct DatabaseError {
    DatabaseStatus status;
    std::string    message;          // ours, safe to show a user
    std::string    databaseMessage;  // PostgreSQL's, for a developer
    std::string    sqlState;         // e.g. "42P01"
    std::string    hint;
};

template <typename T> struct DbOutcome { DatabaseError error; std::optional<T> value; };
```

**Why two message fields rather than one.** The spec says not to expose raw database
exceptions to the frontend. A `PQerrorMessage` string can contain the server version,
a schema name, a function body, or the text of an internal query — none of which a
browser needs and some of which is information disclosure. So `message` is ours
("The query failed. PostgreSQL rejected it.") and `databaseMessage` is PostgreSQL's,
and the API layer (§13) copies only the first into its response unless a developer
flag asks otherwise.

**Why `DbOutcome<T>` and not exceptions.** Architecture Decision 3, from Milestone 2:
no exceptions. It was taken for a reason that only became visible here — wasi-sdk's
`libc++abi` has no exception support at all, so a single `try` in `core/` breaks the
WebAssembly build (§12). `DbOutcome` is the same shape as the `Result<T>` the rest of
the engine uses, with a richer error.

`QueryResult` is a vector of rows of `Value{ isNull, text }`. Text, deliberately:
libpq hands back text by default, our estimator wants doubles, and `parse_number.hpp`
does that conversion in one audited place where a malformed value becomes
`std::nullopt` rather than a `0` that looks like a measurement.

---

## 4. The read-only safety layer

The requirement: permit only `SELECT`; refuse INSERT, UPDATE, DELETE, DROP, ALTER,
TRUNCATE, CREATE, GRANT, REVOKE; produce exactly

```
Only read-only SELECT queries are currently supported.
```

and perform the check in the engine, not only in the frontend.

### Why it is an allowlist, not a denylist

The gate works on the statement's leading keyword after stripping comments, and
anything it does not positively recognise as read-only is **refused**. A denylist of
destructive keywords is wrong in a way that is not recoverable: a denylist that
misses one form deletes data, while an allowlist that misses one form annoys a user.
`SqlPolicy.UnrecognisedStatementsFailClosed` is the test that pins this.

### Why it is not our SQL parser

We have a parser, but it understands only our frozen subset. The gate has to make a
*safe* decision about strings the parser cannot parse at all — including strings that
are not SQL. So it is a scanner plus a keyword table, and it is deliberately
stricter than the parser.

### What it refuses beyond the obvious

| Form | Why it would otherwise get through |
|---|---|
| `SELECT 1; DROP TABLE users` | Read-only prefix; libpq's simple query protocol runs both |
| `SELECT * INTO backup FROM users` | Leading keyword is `SELECT`; it creates a table |
| `WITH d AS (DELETE FROM orders RETURNING *) SELECT * FROM d` | Leading keyword is `WITH` |
| `COPY ... TO PROGRAM 'sh -c ...'` | Executes a shell command on the server |
| `EXPLAIN DELETE FROM orders` | Leading keyword is `EXPLAIN` |
| `SELECT 'unterminated` | An unterminated literal makes every later separator ambiguous |
| `SET ...`, `BEGIN`, `COMMIT` | Session state is not read-only, and `SET` can switch the transaction out of read-only mode |

Demonstrated, not asserted:

```
DROP TABLE users                                            REFUSED  (schema modification, rule=statement-kind)
DELETE FROM orders                                          REFUSED  (data modification, rule=statement-kind)
UPDATE users SET age = 1                                    REFUSED  (data modification, rule=statement-kind)
SELECT 1; DROP TABLE users                                  REFUSED  (SELECT, rule=multiple-statements)
SELECT * INTO backup FROM users                             REFUSED  (SELECT, rule=select-into)
WITH d AS (DELETE FROM orders RETURNING *) SELECT * FROM d  REFUSED  (data modification, rule=statement-kind)
```

Row counts before and after that run are identical, and the `FakeAdapter` records
`reachedBackend == false` for every one of them — so the claim "none reaches the
database" is tested, not merely plausible.

### The four bugs this class had when first written, and the fix

Every structural check originally ran over text whose *literal contents* were intact.
That is wrong in both directions:

| Statement | Original verdict | Correct verdict | Direction |
|---|---|---|---|
| `SELECT c FROM t WHERE city = 'INTO'` | refused as `SELECT … INTO` | allow | false positive |
| `SELECT c FROM t WHERE n = 'PROGRAM'` | refused as `COPY … TO PROGRAM` | allow | false positive |
| `SELECT c FROM t WHERE c = 'a;b'` | refused as multiple statements | allow | false positive |
| `SELECT $$unterminated` | **allowed** | refuse | **false negative** |

The first three are how a safety feature gets switched off by a frustrated user. The
fourth is the dangerous direction, and its cause was a one-character mistake:
`isWordChar` included `$`, so the scanner never recognised the dollar-quote opener
and never noticed the input ended inside it.

The fix is one scanner with two modes —
`stripComments` and `stripCommentsAndBlankLiterals` — and a rule that every
structural check uses the blanked form, where a literal keeps its delimiters and
length but loses its contents. Plus:

```cpp
/// Characters allowed in a dollar-quote TAG: letters, digits and underscore — but
/// NOT '$', which is the delimiter.
bool isTagChar(char c) { return std::isalnum((unsigned char)c) || c == '_'; }
```

All four are regression-tested by name. Worth stating plainly: these bugs were found
by writing adversarial tests against my own gate, not by review. A safety check is
exactly the place where "it looks right" is not evidence.

---

## 5. Defence in depth: three independent read-only layers

The gate is a program, and programs have bugs — §4 is the proof. So it is not the
only thing standing between a typo and the data:

| Layer | Mechanism | Fails how |
|---|---|---|
| 1. Policy gate | `SqlPolicy::check` in `PostgresAdapter::execute`, before any byte is sent | A scanner bug |
| 2. Session setting | `SET default_transaction_read_only = on` at connect | A `SET` that the gate let through (it does not) |
| 3. Database role | A role with no INSERT/UPDATE/DELETE grants, documented in `SECURITY.md` and `docker-compose.yml` | Misconfiguration by the operator |

They are independent: layer 1 is ours, layer 2 is the server enforcing a session
property, layer 3 is the server enforcing a privilege. All three have to fail
together for a write to land. `statement_timeout` (15 s) and
`idle_in_transaction_session_timeout` are set at the same point, which bounds the
damage a legal-but-enormous `SELECT` can do.

---

## 6. `EXPLAIN` and `EXPLAIN ANALYZE`

`EXPLAIN (FORMAT JSON)` is parsed into `PostgresPlanNode`, in which **every field is
`std::optional`**, for the same reason the statistics structures are: PostgreSQL
omits what does not apply, and a plan node with `Actual Rows` absent is not a plan
node that produced zero rows.

One arithmetic subtlety is worth calling out because getting it wrong produces a
confident wrong answer:

```cpp
/// PostgreSQL reports `Actual Rows` PER LOOP. A nested-loop inner side that ran
/// 50,000 times and returned one row each time reports 1, not 50,000.
double PostgresPlanNode::totalActualRows() const { return actualRows * actualLoops; }
```

A comparison that read `Actual Rows` directly would report our estimate as 50,000×
too high on exactly the plans where the question matters most.

### Execution is opt-in and announced

`EXPLAIN ANALYZE` **runs the query**. The adapter will not do it by accident:

```cpp
DbOutcome<std::string> explainAnalyze(const std::string& sql, bool acknowledgeExecution);
```

Called without the flag, it refuses with a message saying why. The CLI prints
`PostgreSQL EXECUTED this query (EXPLAIN ANALYZE).` after every such run — visible in
the §11 output — and plain `EXPLAIN` is available for the case where the user wants a
plan and no execution. `SqlPolicy::isExplainAnalyze` detects every spelling,
including `EXPLAIN (ANALYZE, BUFFERS)`, and a column named `analyze` does not trigger
it (there is a test).

---

## 7. Importing PostgreSQL's statistics

`PostgresStatisticsProvider` reads `pg_class` (for `reltuples` and `relpages`) and
`pg_stats` (for per-column figures) and produces the `DatabaseStatistics` type
Milestone 6 already defined. Three conversions carry all the subtlety.

### `reltuples == -1` means "never ANALYZEd"

Not "empty". PostgreSQL 14+ uses `-1` as the sentinel for a table whose statistics
have never been gathered. Read naively, a fresh table becomes a zero-row table, and
every join estimate involving it collapses to the one-row floor. We return
`std::nullopt`, so the engine falls back to its documented default and *says so*.

### `n_distinct` is a count when positive and a fraction when negative

```cpp
std::optional<double> resolveDistinctValues(double nDistinct, std::optional<double> rowCount) {
    if (nDistinct > 0.0) return nDistinct;        // an absolute count
    if (nDistinct == 0.0) return std::nullopt;    // unknown — NOT "no distinct values"
    if (!rowCount || *rowCount <= 0.0) return std::nullopt;
    const double ndv = -nDistinct * *rowCount;    // a fraction of the row count
    if (!std::isfinite(ndv) || ndv <= 0.0) return std::nullopt;
    return ndv;
}
```

The negative encoding is PostgreSQL saying "this column's distinct count scales with
the table" — a unique key is `-1`, meaning NDV equals the row count. Multiplying
without the sign flip would make every unique column look like it has a negative
number of distinct values; treating `0` as zero would make `NDV = 0` and every
equality selectivity a division by zero.

### `histogram_bounds` is absent for low-cardinality columns

This one was discovered from real `pg_stats` output, not from the documentation
reading. PostgreSQL does not build a histogram for a column whose values all fit in
the most-common-value list — which is every low-cardinality column, including
`users.age` with its 70 distinct values. The first implementation read
`histogram_bounds`, found nothing, and defaulted. Consequence: *every* `age > n`
estimate would have used the 1/3 default, and the cost model would have looked much
worse than it is for a reason that had nothing to do with the cost model.

The fix: when `histogram_bounds` is absent but `most_common_vals` holds the complete
distribution, take min and max over the MCV list. The two paths are separate
functions — `parseHistogramBounds` (ordered; endpoints suffice) and
`parseUnorderedBounds` (unordered; scan all) — because an MCV list is *not* sorted
and reading its first and last element would silently produce a wrong range.

### Provenance is recorded per statistic

```cpp
enum class StatisticOrigin { PostgresCatalog, PostgresStats, McvFallback, NotAvailable };
```

`StatisticsImportReport` carries one of these per statistic, and `qpe-pg stats`
prints it. Against the seeded database:

```
Statistics import:
  order_items: rows=PostgreSQL catalog, pages=PostgreSQL catalog
      columns with statistics:    4  [order_id, product_id, quantity, unit_price]
  orders: ...  5  [amount, created_at, id, status, user_id]
  products: ... 4  [category, id, name, price]
  users: ...    7  [active, age, city, created_at, email, id, name]

Every statistic came from PostgreSQL's catalog.
```

That last line only prints when it is true. The requirement was "do not present
fallback estimates as PostgreSQL-derived statistics", and a boolean summary line is
not enough on its own — hence per-statistic origins underneath it.

---

## 8. Fallback when statistics are missing

A connection failure yields **no** statistics, not partial ones. The engine then uses
Milestone 6's documented defaults and marks every affected estimate `defaulted`,
which propagates up the plan as the worst-of its inputs. The CLI prints a warning
naming the source, and the API response carries it in `warnings[]`:

```
"warnings": ["Estimates use the built-in sample statistics, not this database's."]
```

The alternative — filling the gaps from the fixture and carrying on quietly — would
produce numbers that look like measurements of the user's database and are not. That
is the specific failure the spec's "do not present fallback estimates as
PostgreSQL-derived statistics" is about, and the mechanism against it is that
`StatisticsSource` is a field on the report rather than a comment in the code.

---

## 9. Reading the real schema, and the bug that forced it

Up to Milestone 6 every query was bound against `Catalog::sampleCatalog()`, a
fixture. That was fine while nothing else had an opinion about the schema. A real
database promptly disagreed:

```sql
SELECT u.name, p.name FROM users u JOIN orders o ON u.id = o.user_id
                                   JOIN products p ON p.id = o.product_id
```

Our binder accepted it — the fixture gave `orders` a `product_id`. PostgreSQL
rejected it: the SQL schema models that relationship properly, through
`order_items`. A comparison between two planners is meaningful only for queries both
accept, and a hardcoded catalog makes that set impossible to know.

`PostgresCatalogProvider` reads `information_schema.columns` joined to
`information_schema.tables` with `table_type = 'BASE TABLE'`, ordered by
`(table_name, ordinal_position)`. Three decisions in that sentence:

* **`information_schema`, not `pg_attribute`** — it already excludes dropped and
  system columns, and it respects the connecting role's privileges, so a table the
  role cannot read does not enter the catalog our planner uses.
* **`BASE TABLE`** excludes views and foreign tables, which our engine cannot reason
  about.
* **`ORDER BY ordinal_position`** is what makes our `SELECT *` expansion match
  PostgreSQL's. Our `SchemaColumn` carries a `columnIndex`; if the order differed,
  `SELECT *` would produce the right columns in the wrong order.

`mapPostgresType` maps PostgreSQL's dozens of types onto our four. Two choices worth
defending: `numeric` → `Float` (treating a money column as an integer would be a lie
about its domain), and dates/timestamps → `String`, which is the honest description
of what this engine can do with them — compare for equality, and nothing else, since
the selectivity model would have to place a date literal on a numeric axis to
estimate a range. Unknown types become `Unknown`, which the binder permits in a
projection and refuses in arithmetic.

The fixture was **not** replaced: several hundred tests bind against it, and a test
suite that needed a database to check the parser would be a worse test suite. The
fixture was reconciled *additively* (`products.category`, `order_items`) so existing
column indices did not move.

---

## 10. Plan comparison, and the type that makes a dishonest ratio unwritable

The spec's instruction was blunt: do **not** compute `ourCost / postgresCost` and call
it a performance improvement. A comment saying so would be a request. This is the
mechanism:

```cpp
struct Measurement {
    enum class Source { OurEstimate, PostgresEstimate, PostgresActual };
    enum class Unit   { Rows, OurCostUnits, PostgresCostUnits, Milliseconds };
    Source source; Unit unit; double value = 0.0;
    static bool comparable(const Measurement& a, const Measurement& b);
};
```

There are **no arithmetic operators on this type**, and no implicit conversion to
`double`. `ourCost / pgCost` does not compile. A ratio can only be formed by reaching
into `.value` twice, which is a visible, deliberate act that `comparable()` — which
requires matching units — exists to make obviously wrong. Row counts *are* divided,
because rows are the one quantity both systems measure in the same unit, and the
output says so.

Two pairing decisions needed thought:

* **Scans pair after the filter.** PostgreSQL folds a filter into its scan node
  (`Seq Scan ... Filter: (age > 25)`, one node reporting post-filter rows); our plan
  has `PhysicalFilter` above `PhysicalSeqScan`. Comparing our raw scan against
  PostgreSQL's filtered scan would compare 50,000 against 47,591 and blame the
  estimator. So the comparer walks up from each scan to the highest node still
  covering exactly one relation — `RelationSubtree{scan, top}` — and labels it
  `(+filter)`.
* **Joins are reported as a set, not pair-by-pair.** The two planners may choose
  different join orders — that is the interesting part — so "join #2 vs join #2" is
  not a well-defined question. The comparer reports counts, operators and the
  top-level cardinality, which are defined regardless of shape.

A test greps the rendered output for `speedup`, `faster`, `% improvement` and
`cost ratio` and fails if any appears.

---

## 11. Estimated versus actual: what the comparison actually shows

```
OUR OPTIMIZER                                                     |   POSTGRESQL
------------------------------------------------------------------+------------------------------
PhysicalProject [u.name, o.amount]                                |   Hash Join
└── PhysicalHashJoin [INNER, (u.id = o.user_id), build on left]   |   ├── Seq Scan on orders o
    ├── PhysicalProject [u.id, u.name]                            |   └── Hash
    │   └── PhysicalFilter [(u.age > 25)]                         |       └── Seq Scan on users u
    │       └── PhysicalSeqScan [users AS u]                      |
    └── PhysicalProject [o.user_id, o.amount]                     |
        └── PhysicalFilter [(o.amount > 100)]                     |
            └── PhysicalSeqScan [orders AS o]                     |

Separate measurements, deliberately NOT combined:
  Our estimated cost .............. 10136.92 our cost units (our estimate)
  PostgreSQL estimated cost ....... 6230.01 PostgreSQL cost units (PostgreSQL estimate)
  Our estimated rows .............. 171861.22 rows (our estimate)
  PostgreSQL estimated rows ....... 172296 rows (PostgreSQL estimate)
  PostgreSQL actual rows .......... 172464 rows (PostgreSQL measured)
  PostgreSQL execution time ....... 131.525 ms (PostgreSQL measured)

relation      ours                        postgres          our rows     pg rows      actual    ours x      pg x
----------------------------------------------------------------------------------------------------------------
o             PhysicalSeqScan (+filter)   Seq Scan         198096.96      181162      181186      1.09      1.00
u             PhysicalSeqScan (+filter)   Seq Scan          44063.43       47553       47591      0.93      1.00
(join 1)      PhysicalHashJoin            Hash Join        171861.22      172296      172464      1.00      1.00
```

Both planners chose a hash join on the same relations, and our join cardinality is
within 0.4% of the measured 172,464. That is the containment assumption working on a
foreign-key join, which is the case it is designed for.

The estimator's documented weaknesses are visible on purpose, because the seed data
was built to expose them:

| Query | Ours | Actual | Ratio | The assumption that failed |
|---|---|---|---|---|
| `users.city = 'city_0'` | 1,649 | 8,660 | **0.19×** | Uniformity. `city_0` is deliberately skewed; we divide by NDV=30 and get the average. PostgreSQL has the value in its MCV list and is near-exact |
| `orders.amount > 500` | 190,084 | 101,978 | **1.86×** | Linear interpolation over min/max. `amount` has a long right tail, so a linear fraction of the range overestimates. PostgreSQL's 100-bucket histogram follows the shape |

Those two rows are the most valuable output of this milestone. A 5.3× underestimate
is not a bug to hide; it is the measured price of the uniformity assumption, and the
only way to have that number is to execute the query. §14 of the Milestone 6 report
predicted both failures from the formulas; this is the confirmation.

---

## 12. The WebAssembly boundary

### One core, three targets

`core/` compiles unchanged for the native build, the Emscripten build and the
wasi-sdk build. There is no `engine_wasm.cpp` and no `#ifdef __EMSCRIPTEN__` anywhere
in `core/src/` outside `db/`, which is excluded from the wasm target because a
browser cannot open a socket. The spec's instruction — "avoid `engine.cpp`,
`engine_wasm.cpp`, `engine_browser.cpp` containing three separate implementations" —
is satisfied structurally: there is one implementation and three CMake targets over
the same source list.

### Why a C ABI rather than Embind

```c
const char* qpe_analyze_query(const char* sql, const char* optionsJson);
const char* qpe_check_policy(const char* sql);
void        qpe_free(const char* result);
const char* qpe_engine_version(void);
int         qpe_contract_version(void);
```

That is the entire surface. Embind can hand JavaScript a live `PhysicalNode`, and
three reasons not to:

1. **Lifetime across a language boundary.** An Embind handle is JavaScript holding a
   pointer into C++ memory that it must remember to `.delete()`. Forget one and it
   leaks; use one after the owning plan is freed and the module traps. A JSON string
   is copied out, and the C++ side owns nothing afterwards.
2. **Coupling.** An exposed class makes every private field name part of the
   frontend's API; renaming a member would break a React component. With JSON, the
   serializers in `core/src/json/` are the only contract — and they have been the
   documented wire format since Milestone 2.
3. **Toolchain independence.** Embind is Emscripten-only. A plain C ABI compiles
   under Emscripten, under wasi-sdk, and **natively** — which is what lets
   `wasm_api_test.cpp` test these five functions in the ordinary C++ suite (26 tests)
   rather than only through a browser.

### Why one coarse call rather than many fine ones

Each crossing costs a JS↔wasm transition plus copies through linear memory, and a
fine-grained API (`getPlanNode(i)`) turns a 40-node plan into hundreds of crossings
*and* forces the module to keep engine state alive between them — the lifetime
problem, reintroduced. One call means one parse, one optimization, one serialization,
and **no state between calls at all**: the module is a pure function from string to
string, so it cannot leak, needs no teardown, and can be called from several workers
at once. The honest cost is that a caller wanting only the AST still pays for the
physical plan; `optionsJson` trims the genuinely large parts (`includeTokens`,
`includeEnumerationTrace`), and the fixed cost is well under a millisecond.

`qpe_contract_version()` is incremented only when a field changes meaning or is
removed. Additive changes do not bump it, so a frontend can adopt new fields without
a lockstep release, and an unrecognised option key is ignored rather than rejected.

### Three toolchain problems, and what they cost

1. **`__cxa_throw` undefined.** wasi-sdk's `libc++abi` has no exception support. I
   had introduced four `try`/`catch` blocks around `std::stoi` in this milestone —
   the only ones in `core/` — and they broke the wasm link. The fix was to remove
   them and add `parse_number.hpp` (`strtod`/`strtoll` with `errno` and
   full-consumption checks), restoring Architecture Decision 3. Then
   `-fno-exceptions` was needed for the whole wasi build anyway, because libc++'s own
   `vector<bool>::__throw_length_error` pulls in `__cxa_throw`.
2. **`LinkError: fd_prestat_get requires a callable`.** A wasi module imports all 43
   WASI functions whether it uses them or not. The smoke test now generates stubs
   from `WebAssembly.Module.imports()` returning `ENOSYS` (52), with `proc_exit`
   throwing — so the stub list cannot drift from what the module actually imports.
3. **The engine produced JSON its own parser refused.** A `WHERE` clause with 200
   conjuncts serializes as a 200-level `left`/`right` chain, and `kMaxDepth` was 64.
   Raised to 256 — chosen to exceed what the engine itself can emit, with
   `TheJsonParserAcceptsNestingAsDeepAsTheEngineCanProduce` to keep the two in step.

Emscripten remains the right choice for a browser (it generates the glue and the
`fetch` loader); the CDN was unreachable in this environment, so `build-wasm.sh`
supports both and `wasm/dist/build-info.json` records which was used.

---

## 13. The TypeScript contract

`ts/src/contract.ts` is the whole published interface — 422 lines of types, and **no
`any` anywhere**, which the spec asked for explicitly. The central shape:

```ts
export type QueryAnalysisResult = QueryAnalysisSuccess | QueryAnalysisFailure;

export interface QueryAnalysisSuccess { success: true;  /* plans, costs, events, … */ }
export interface QueryAnalysisFailure { success: false; error: ApiError; }
```

A discriminated union on `success` rather than optional fields everywhere: after
`if (!result.success) return result.error`, TypeScript *knows* the rest is present,
so a component cannot read `result.physicalPlan` on a failed parse. `ApiErrorType` is
a string union (`'ParseError' | 'SemanticError' | 'UnsupportedQuery' |
'OptimizationError' | 'DatabaseError' | 'InternalError'`), not a number, so a log
line is readable without the C++ header.

`tsconfig.json` sets `strict` and `noUncheckedIndexedAccess`. The second one matters
for plan trees: `node.children[0]` has type `T | undefined`, which forces the
handling of an empty child list that a plan renderer would otherwise get wrong on a
leaf.

`QueryEngine.load()` instantiates the module, checks `qpe_contract_version()` against
`SUPPORTED_CONTRACT_VERSION` and refuses a mismatch with a message naming both — a
loud failure in place of a silent misread of a changed field.

The smoke test caught one real contract bug: I had flattened `optimization.summary`
in the TypeScript while the serializer nests it. Three assertions failed, the
contract was wrong, and the contract was fixed. Writing the types by hand from the
serializer *is* the weak point here, and §14 says so.

---

## 14. Credentials and the trust boundary

| Requirement | Mechanism |
|---|---|
| Never hardcode credentials | `ConnectionConfig::fromEnvironment()` reads `PGHOST`/`PGPORT`/`PGDATABASE`/`PGUSER`/`PGPASSWORD`/`PGSOCKETDIR`. There is no password parameter on any CLI flag |
| Never in Git | `.env` is in `.gitignore`; `docker-compose.yml` uses `${POSTGRES_PASSWORD:?set it in .env}` so it fails loudly rather than defaulting |
| Never in React / TS / WASM / local storage | There is no function in `qpe_api.h` that accepts a host, a port or a credential, and `ts/` contains no connection code |
| No raw exceptions to the frontend | §3's two-field error model |
| Never logged | `ConnectionConfig::describe()` prints host, port, database and user, and **never** the password. It is the only thing the CLI prints at connect time |

`make check-secrets` is the executable form of those claims and runs in `make verify`:

```
ok   .env is not tracked
ok   no password assignment in C++ or TypeScript source
ok   no frontend source references a database connection
ok   the WebAssembly boundary does not reference libpq
ok   credentials come from the environment only
```

The two architectural prohibitions — React → PostgreSQL credentials, and browser
WASM → a PostgreSQL socket — are impossible here rather than forbidden. The wasm
module exports five functions, none of which takes a connection; libpq is linked only
into `qpe-pg`. `SECURITY.md` has the full reasoning, including two honest gaps: there
is no per-user rate limiting (the single-process CLI has no users), and
`statement_timeout` bounds a query's runtime but not the memory a legal `SELECT` can
ask PostgreSQL to use.

---

## 15. The database and its seed data

`db/schema.sql`: `users`, `products`, `orders`, `order_items`; primary keys, foreign
keys, CHECK constraints and 8 indexes. `db/seed.sql`: 50,000 users, 2,000 products,
200,000 orders, 500,000 order items, generated from `generate_series` so the data is
**deterministic** — a comparison whose numbers change between loads is not evidence
of anything.

The data is shaped to make the estimator's documented assumptions measurable (§11):
`users.city` is skewed so uniformity fails; `orders.amount` has a long right tail so
linear interpolation fails; `users.age` is NULL in 1 row of 53 so `nullFrac` is
non-zero; `orders.status` has 4 values so PostgreSQL emits an MCV list and no
histogram, which is what exposed the §7 bug.

One detail worth recording because it took three attempts. `users.age` first used
`18 + (i % 70)`, which is perfectly uniform — useless for demonstrating anything. The
second attempt averaged two residue sequences, and the distinct count collapsed to
13. The reason is arithmetic, not SQL: for two linear sequences with the *same*
modulus, `(a·i + b·i) mod m = (a+b)·i mod m`, so the sum is itself linear. The fix
pairs a fast-cycling component with a slow one:

```sql
CASE WHEN i % 53 = 0 THEN NULL
     -- Triangular over 18..87: the average of a FAST-cycling component
     -- (i mod 70) and a SLOW one (i/70 mod 70).
     ELSE 18 + ((i % 70) + ((i / 70) % 70)) / 2
END,
```

verified in Python before touching SQL. Result: 70 distinct values with a triangular
distribution, which is what `pg_stats` now reports.

Both paths to a database are supported. `docker-compose.yml` is the documented one
(with `max_parallel_workers_per_gather = 0`, so PostgreSQL's plans stay comparable
with our non-parallel model). The Docker daemon was unavailable in this environment,
so `scripts/local-postgres.sh` runs a cluster directly — `initdb`, start on port
5433 over a Unix socket with no TCP listener, create, load, reset, destroy. Every
live result in this report came from a real PostgreSQL 16.15 server through that
script, not from a mock.

---

## 16. Tests added

| File | Suites | Tests |
|---|---|---|
| `sql_policy_test.cpp` | `SqlPolicy` | 33 |
| `database_test.cpp` | `ConnectionConfig`, `QueryResult`, `FakeAdapter`, `PostgresAdapter`, `PostgresPlan`, `PostgresStatistics` | 52 |
| `comparison_test.cpp` | `PlanComparison`, `Measurement` | 20 |
| `wasm_api_test.cpp` | `WasmApi` | 26 |
| `postgres_live_test.cpp` | `PostgresLive` | 24 |
| **Total new** | | **155** |

525 → **680**. No earlier test was modified or deleted.

The ones that are not routine:

* **`FakeAdapter` applies the real `SqlPolicy`.** A fake that approved everything
  would make the policy tests meaningless. It records `reachedBackend` per call, so a
  test can assert that a refused statement was never sent — which is the actual
  safety property, not just that an error was returned.
* **`PostgresLive.*` skip themselves** when no database is configured — 22 of the 24
  skip, and the other two assert that a missing or misconfigured database produces a
  `ConnectionFailed`, not a crash. Offline the suite reports 658 passed, 22 skipped.
  These are not "integration tests we run sometimes": they are 24 of the 680, and
  `make verify-all` requires them.
* **`WasmApi.*` test the C ABI natively**, which is only possible because the
  boundary is a C ABI (§12).
* **The anti-dishonesty test** greps rendered comparison output for `speedup`,
  `faster`, `% improvement` and `cost ratio`.
* **`PostgresStatistics.TableNamesAreQuotedInTheCatalogQueries`** was rewritten after
  my first version asserted an off-by-one `find()` result. It now asserts the
  property: every `'` followed by `;` must be part of a doubled quote, and the total
  quote count must be even.

Three of my own test expectations turned out to be wrong rather than the code:
`StripCommentsRemovesComments` (a comment becomes one space *in addition to* an
existing one, and the newline survives for line-number fidelity),
`TheCostSummaryDeclaresItsStatisticsSource` (I asserted "millisecond" was absent; the
caveat legitimately says "Not milliseconds"), and a scan-rows bound that used the
seeded database's 50,000 users when the test binds the M6 fixture's 100,000. Each was
fixed in the test, with the reason recorded — "fix the test" is only honest when the
test was the thing that was wrong.

---

## 17. Build and verification results

### Build

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo && cmake --build build -j
```

Clean under `-Wall -Wextra -Werror=switch`. Zero warnings. libpq is optional: without
it, `QPE_WITH_POSTGRES` is off, `PostgresAdapter` compiles to a stub returning
`ConnectionFailed` with a message naming the missing dependency, and everything
except the 24 live tests still builds and runs.

### Tests

```
[==========] 680 tests from 49 test suites ran. (2620 ms total)
[  PASSED  ] 680 tests.
```

Including the 24 `PostgresLive` tests against PostgreSQL 16.15.

### Sanitizers and Valgrind

* ASan + UBSan: **680/680 pass**, no reports.
* Valgrind: **0 errors** on `qpe-pg explain-analyze`, `qpe-pg stats`,
  `qpe-pg compare-analyze` and `qpe --physical --breakdown --json`.

A leak Valgrind did find and that is now fixed: the CLI's catalog fallback path did
`*new qpe::Catalog(...)`. It holds by value now.

### WebAssembly and TypeScript

```
51 passed, 0 failed          # node ts/smoke-test.mjs, against the real .wasm
TypeScript: no type errors   # tsc --noEmit, strict + noUncheckedIndexedAccess
```

Four TypeScript errors were fixed rather than suppressed: an `Error.cause`
parameter-property shadowing (TS4115), `Uint8Array<ArrayBufferLike>` not assignable
to `BufferSource` (the loader now returns an `ArrayBuffer`), and missing
`node:fs/promises` types (added `@types/node`). No `// @ts-ignore` was added.

### Live behaviour exercised end to end

| Check | Result |
|---|---|
| `ping` | Connected; PostgreSQL 16.15; 4 tables read from `information_schema` |
| Three `SELECT`s through the gate | Correct rows |
| `EXPLAIN` | Parsed; no execution |
| `EXPLAIN ANALYZE` | Parsed with actual rows and times; execution announced |
| Statistics import | 20 columns, every statistic from PostgreSQL's catalog |
| `compare` / `compare-analyze` | §11 |
| 11 destructive statements | All refused with `RejectedByPolicy`; `COUNT(*)` unchanged before and after |
| `make check-secrets` | 5/5 |

---

## 18. Known limitations

### Deliberate (scope)

| Limitation | Note |
|---|---|
| No React UI | Milestone 8 |
| `SELECT` only | The gate is an allowlist; widening it is a decision with a security argument attached, not a feature |
| No connection pooling | One process, one connection. A server-side API needs a pool |
| No parallel plans compared | `max_parallel_workers_per_gather = 0`, because our model has no gather node. Comparing against a parallel plan would compare against something we cannot express |
| No index-scan comparison | PostgreSQL chose a bitmap heap scan for `city = 'city_0'` and we have no index operators, so the *shapes* legitimately differ there |

### Architectural (scoped, with known fixes)

| Limitation | Fix |
|---|---|
| The TypeScript contract is hand-written from the C++ serializers and can drift | Generate it from a schema, or add a test that diffs a golden JSON document against the types |
| `PlanComparer` pairs scans by alias, so a self-join (`users u1 JOIN users u2`) pairs by the alias text and relies on both planners using the same aliases | Pair by `RelationSet`, which the plan already carries |
| No `EXPLAIN (BUFFERS)` | The parser ignores unknown keys, so adding it is additive |
| `statement_timeout` bounds time, not memory | A `work_mem` cap and a row-count limit on `run` |
| The wasm module is built with wasi-sdk here, while a browser wants Emscripten | `build-wasm.sh` supports both; the Emscripten path is untested in this environment and is Milestone 8's first task |
| Statistics are imported once at startup | A long-running server would need invalidation |

---

## 19. Implemented now vs deferred

### Implemented now

| Capability | Notes |
|---|---|
| `DatabaseAdapter` interface with a structured error model | Status, our message, PostgreSQL's message, SQLSTATE, hint |
| `PostgresAdapter` over libpq, optional at build time | The only file including `libpq-fe.h` |
| `ConnectionConfig` from the environment | No credential in source, in a flag, or in a log line |
| Read-only gate as a fail-closed allowlist | Exact required message; 33 tests; 4 self-found bugs fixed |
| Gate enforced in the engine before any byte is sent | `FakeAdapter` proves the backend is not reached |
| Three independent read-only layers | Gate, `default_transaction_read_only`, role |
| `EXPLAIN` and `EXPLAIN ANALYZE (FORMAT JSON)` parsing | All-optional fields; per-loop row arithmetic |
| Execution opt-in and announced | `acknowledgeExecution` flag; CLI states it ran the query |
| `pg_class` + `pg_stats` → our statistics | `reltuples == -1`, signed `n_distinct`, MCV fallback for min/max |
| Per-statistic provenance | `StatisticOrigin`; fallbacks are never labelled PostgreSQL-derived |
| Catalog from `information_schema` | Our binder and PostgreSQL's parser agree by construction |
| `Measurement` type with no arithmetic | `ourCost / pgCost` does not compile |
| Structured plan comparison | Side-by-side trees, scans paired post-filter, joins as a set |
| Estimated vs actual row ratios | Uniformity 0.19×, interpolation 1.86× — measured, not claimed |
| C ABI WebAssembly boundary, 5 functions | No C++ classes exposed; no state between calls; natively testable |
| Contract versioning | Checked at load; additive changes do not bump it |
| Typed TypeScript wrapper | Discriminated union; `strict` + `noUncheckedIndexedAccess`; no `any` |
| One core, three targets | No `engine_wasm.cpp`; `core/` unmodified outside `db/`, `compare/`, `api/` |
| `qpe-pg` CLI, 7 commands | Database access stays server-side |
| Schema, deterministic seed data, two setup paths | 752,000 rows; Docker and no-Docker |
| `SECURITY.md`, `Makefile`, `make check-secrets` | The security claims are executable |
| 155 new tests (680 total), 51 smoke checks | Including 24 against a live server |

### Deferred to Milestone 8

| Deferred | Why |
|---|---|
| React UI: editor, plan tree visualization, rule timeline | Milestone 8's entire scope |
| A server-side HTTP endpoint for database features | The boundary is designed (§14) and `qpe-pg` is the reference implementation of what it must do |
| Emscripten build verified in a browser | CDN unreachable here; the build script already supports it |
| Interactive side-by-side plan diffing | `PlanComparer` produces the data; this is rendering |
| Streaming or paginated query results | `run` returns a whole result set |
| Generated TypeScript types | §18 |

### Deferred beyond Milestone 8

Outer joins, index and merge-join operators, interesting orders, multi-column
statistics and correlation, buffer-pool modelling, parallel plans, histogram-based
selectivity with per-bucket resolution. Each has an extension point and none is
blocked by a decision taken here.

---

## 20. How Milestone 8 fits

Everything Milestone 8 needs already exists and is tested:

* **The data it renders** is the JSON from `qpe_analyze_query`, whose shape is pinned
  by `contract.ts` and by 51 smoke assertions.
* **The engine it calls** is a pure function from string to string with no state, so
  a React component can call it in a worker without lifecycle management.
* **The database features** have a reference implementation in `qpe-pg` and a
  documented trust boundary: the UI must reach them through a server endpoint, never
  through the browser. `SECURITY.md` §6 is written for whoever builds that endpoint.
* **The comparison** is already structured data, not formatted text — `PlanComparer`
  returns pairs, counts and `Measurement`s, so rendering it is a view concern.

The one thing Milestone 8 must not do is make the browser hold a credential. The code
makes that awkward on purpose; the document says why.

---

## Interview-ready summary

> Milestone 7 connected a real PostgreSQL server to a from-scratch query optimizer
> without letting the two contaminate each other. PostgreSQL supplies statistics
> (`pg_stats`), the schema (`information_schema`) and ground truth
> (`EXPLAIN ANALYZE`); our C++ engine still does all the parsing, planning,
> optimization and costing, and no file under `opt/`, `cost/` or `physical/` changed.
>
> Two parts I would talk about in an interview. First, the read-only gate: I built it
> as a fail-closed allowlist rather than a denylist, then found four bugs in it by
> writing adversarial tests — three false positives and one false negative where an
> unterminated dollar-quote was allowed because `isWordChar` included `$`. The lesson
> is that a safety check is the one place "it looks right" is not evidence. Second,
> the `Measurement` type: the spec said never to divide our cost by PostgreSQL's and
> call it a speedup, so instead of a comment I gave the type no arithmetic operators,
> which makes the dishonest expression a compile error.
>
> The payoff is in two numbers. Our estimate for a skewed equality predicate is
> 0.19× the measured row count, and for a long-tailed range predicate 1.86×. Both
> failures were predicted from the formulas in Milestone 6; this is the milestone
> where they became measurements. The WebAssembly boundary is five C functions, JSON
> in and JSON out, with no C++ class exposed — which also means the browser boundary
> is tested by the ordinary C++ suite rather than only in a browser.
