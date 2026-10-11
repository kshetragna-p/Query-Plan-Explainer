# Query Plan Explainer & Mini Query Optimizer

A SQL query optimizer written from scratch in C++17, with an interactive interface that
shows how a database turns a query into an execution plan — and explains *why* each
decision was made.

It parses SQL, binds it against a catalog, converts it to relational algebra, builds a
logical plan, applies rewrite rules, chooses a join order by dynamic programming over
cost estimates, selects physical operators, and puts its plan beside PostgreSQL's.

![The physical plan for a two-table join, with the hash join selected and its cost broken down](docs/screenshots/physical-plan.png)

**Status: complete.** 925 automated checks across five suites, including 33 driven
through a real browser against a real PostgreSQL. Nothing below is claimed without a
command you can run to check it.

---

## Contents

1. [What problem this solves](#1-what-problem-this-solves)
2. [Features](#2-features)
3. [Architecture at a glance](#3-architecture-at-a-glance)
4. [The pipeline](#4-the-pipeline)
5. [Tech stack, and why](#5-tech-stack-and-why)
6. [Repository layout](#6-repository-layout)
7. [Prerequisites](#7-prerequisites)
8. [Quick start](#8-quick-start)
9. [Configuration](#9-configuration)
10. [PostgreSQL and sample data](#10-postgresql-and-sample-data)
11. [Running everything](#11-running-everything)
12. [Example queries and what they show](#12-example-queries-and-what-they-show)
13. [Testing](#13-testing)
14. [Benchmarks](#14-benchmarks)
15. [Known limitations](#15-known-limitations)
16. [Security](#16-security)
17. [Troubleshooting](#17-troubleshooting)
18. [Going deeper](#18-going-deeper)
19. [Future work](#19-future-work)
20. [License](#20-license)

---

## 1. What problem this solves

Every database turns your SQL into an execution plan, and the plan — not the SQL — is
what determines whether a query takes 2 milliseconds or 20 seconds. `EXPLAIN` shows you
the result of that process and almost nothing about the process itself: which rewrites
fired, which alternatives were considered, what the planner believed about your data and
why it was wrong.

This project opens that up. It is a real optimizer, small enough to read in an afternoon
and instrumented so that every decision explains itself:

* **Every rewrite is reported** with the rule that made it, the operators it touched, and
  the reason it was legal.
* **Every estimate shows its derivation** — the formula, the statistics it used, and
  whether any of it fell back to a default.
* **Every physical operator records what it beat** and by how much.
* **Its plans sit beside PostgreSQL's**, so the simplifications are visible rather than
  asserted.

It is educational by design and honest about being so. §15 is a list of what it does not
model, and the benchmark report measures where its estimates are wrong rather than
claiming they are not.

## 2. Features

**The engine**

* Hand-written SQL lexer and recursive-descent parser, with Pratt parsing for
  expressions, and errors that carry a line, a column and a caret.
* Binder resolving names against a catalog, with schema propagation through every
  operator.
* Relational algebra representation (π, σ, ⋈, γ, τ) alongside the logical plan.
* **Predicate pushdown**, including merging a predicate into an INNER join's condition.
* **Projection and column pruning** driven by required-column analysis.
* **Join-order optimization**: a join graph, dynamic programming over relation subsets,
  bushy trees, ranked by cost.
* **Statistics** with a strict absent-vs-zero distinction, selectivity estimation,
  cardinality propagation and a configurable cost model.
* **Physical planning**: eight operators, candidate generation, cost-based selection,
  and the rejected alternatives kept for inspection.
* Plan validation on every rewrite, with a documented fallback if a rule ever produces
  an invalid plan.

**The integrations**

* **PostgreSQL**: `EXPLAIN` and `EXPLAIN ANALYZE` parsing, statistics imported from
  `pg_stats`, the schema read from `information_schema`, and a structured plan
  comparison.
* **WebAssembly**: the same C++ sources compiled to a module the browser loads, behind a
  five-function C ABI.
* **A React interface**: an interactive plan graph, an original-versus-optimized diff, a
  timeline of the optimizer's own events, a cost breakdown, and the PostgreSQL
  comparison.
* **A read-only safety boundary** with three independent layers, tested against a live
  database.

## 3. Architecture at a glance

```mermaid
flowchart TB
    subgraph browser["Browser — no network access, no credential"]
        UI["React + TypeScript<br/>plan graph, timeline, cost analysis"]
        WASM["qpe.wasm<br/>the C++ engine"]
        UI <-->|"JSON over a 5-function C ABI"| WASM
    end

    subgraph server["Server — the only credential holder"]
        API["server/qpe-server.mjs<br/>HTTP boundary"]
        PGTOOL["qpe-pg<br/>read-only gate, EXPLAIN, statistics"]
        API -->|"execFile, argv array"| PGTOOL
    end

    PG[("PostgreSQL")]

    UI -->|"fetch /api/..."| API
    PGTOOL -->|libpq| PG

    CORE["core/ — one C++ source tree"]
    CORE -.->|"compiled to wasm"| WASM
    CORE -.->|"linked natively"| PGTOOL
```

Three properties of that drawing are the design, not an accident of it:

* **Analysis never leaves the browser.** The WebAssembly module has no function that
  accepts a host, a port or a credential — see [`wasm/qpe_api.h`](wasm/qpe_api.h).
* **One engine, two builds.** `core/` compiles unchanged for the native binaries and for
  the browser. There is no second implementation.
* **One read-only gate**, in C++, on the server side. A second gate in TypeScript would
  be a second gate that could disagree with the first.

[`ARCHITECTURE.md`](ARCHITECTURE.md) has the full component breakdown, the algorithms
and the trade-offs. [`SECURITY.md`](SECURITY.md) has the trust boundaries.

## 4. The pipeline

```mermaid
flowchart LR
    SQL["SQL text"] --> LEX[Lexer] --> AST[Parser → AST] --> BIND[Binder]
    BIND --> ALG["Relational algebra"]
    BIND --> LP["Logical plan"]
    LP --> OPT["Optimizer"]
    OPT --> PUSH["Predicate<br/>pushdown"]
    OPT --> PRUNE["Projection<br/>pruning"]
    OPT --> JOIN["Join-order DP"]
    PUSH & PRUNE & JOIN --> OPTP["Optimized plan"]
    STATS[("Statistics")] --> CARD["Cardinality<br/>estimation"]
    CARD --> COST["Cost model"]
    COST --> JOIN
    OPTP --> PHYS["Physical planner"]
    COST --> PHYS
    PHYS --> JSON["JSON"]
    JSON --> VIZ["Visualization"]
    JSON --> CMP["Comparison with<br/>PostgreSQL"]
```

Each stage is a separate representation with a separate job, and the reasons are written
up in [`docs/internals/pipeline.md`](docs/internals/pipeline.md).

Verify the stages agree with each other:

```bash
make audit                        # 618 cross-stage invariants over 11 queries
# equivalently: node tools/pipeline-audit.mjs
```

## 5. Tech stack, and why

| Technology | Used for | Why this one |
|---|---|---|
| **C++17** | The whole engine | The domain is pointer-heavy tree manipulation with ownership that matters. `unique_ptr` expresses "a plan node owns its children" exactly, and the performance work (a DP over 2ⁿ subsets) is the kind C++ is for. It is also the language real database engines are written in |
| **CMake** | Build | Ubiquitous for C++, cross-compiles to WebAssembly with a toolchain file and no changes to the source tree |
| **GoogleTest** (vendored) | 707 tests | Vendored under `third_party/`, so the build needs no network |
| **WebAssembly** (wasi-sdk / Emscripten) | Running the engine in a browser | The alternative is a server round trip per keystroke. The engine is pure computation with no I/O, which makes it an unusually good fit |
| **TypeScript** (strict) | The published contract and the UI | A plan tree is full of optional fields; `strict` plus `noUncheckedIndexedAccess` forces the absent cases to be handled rather than crashing on a leaf |
| **React 18 + Vite** | The interface | The UI is a function of one analysis result, which is what React is for. Vite because the dev server starts instantly and the production build is three files |
| **React Flow + dagre** | The plan graph | Zoom, pan, fit-view, selection and edge routing are weeks of work and one import. A plan is a tree, and tree layout is solved |
| **CodeMirror 6** | The SQL editor | Line numbers that stay aligned with a caret, selection, undo and a SQL tokenizer |
| **PostgreSQL + libpq** | Execution backend and reference | The point of comparison. libpq rather than an ORM because the queries are `EXPLAIN`, `pg_stats` and `information_schema` — an ORM would be in the way |
| **Node (no framework)** | The HTTP boundary | 326 lines of `node:http`. A dependency inside the trust boundary is a dependency that has to be audited |

## 6. Repository layout

```
core/src/              the engine — one tree, compiled natively and to wasm
  common/              SourceLocation, Result<T>, Diagnostic
  sql/                 lexer, parser (recursive descent + Pratt)
  ast/                 expressions and statements, tagged unions
  catalog/             DataType, Schema, Catalog, RelationSet
  binder/              scope resolution, BoundExpression
  algebra/             relational algebra + notation renderer
  plan/                logical plan, planner, validator
  opt/                 optimizer driver, events, rules/, join graph, DP enumerator
  stats/               statistics structures and JSON loader
  cost/                selectivity, cardinality, cost model, estimator
  physical/            physical operators and the cost-based planner
  db/                  database adapter, read-only gate, EXPLAIN, pg_stats, catalog
  compare/             Measurement, PlanComparer
  api/                 analyzeQueryToJson — the one entry point the frontend calls
  json/                writer, parser, and every serializer
cli/                   qpe (analysis, no network) · qpe-pg (database)
bench/                 the benchmark harness and its report generator
wasm/                  the C ABI and the WebAssembly build target
ts/                    the published contract and the engine wrapper
server/                the HTTP boundary — the only credential holder
web/                   the React interface
tests/unit/            707 GoogleTest cases
tools/                 the cross-stage pipeline audit
db/                    schema.sql, seed.sql, readonly-role.sql
scripts/               build-wasm, sync-wasm, local-postgres
docs/                  internals, milestone reports, benchmark results, screenshots
```

## 7. Prerequisites

| Requirement | Version | Needed for |
|---|---|---|
| C++17 compiler | GCC 9+ / Clang 10+ | Everything |
| CMake | ≥ 3.16 | Everything |
| Node.js | ≥ 18 | The interface, the HTTP boundary, the tooling |
| libpq development headers | any | **Optional.** `libpq-dev` on Debian/Ubuntu. Without it the engine still builds and every test except the live-database ones runs |
| PostgreSQL | 14+ | **Optional.** For comparison and real statistics |
| wasi-sdk *or* Emscripten | any | **Optional.** For the browser build. `scripts/build-wasm.sh` finds either |

GoogleTest is vendored. Nothing else is downloaded during the C++ build.

## 8. Quick start

The engine alone, with no database and no browser:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build -j

./build/cli/qpe --sql "SELECT u.name, o.amount
                       FROM users u JOIN orders o ON u.id = o.user_id
                       WHERE u.age > 25 AND o.amount > 100" --optimize
```

That prints the original plan, the optimized plan, and an explained event for every
change. Add `--physical` for operators and costs, `--breakdown` for the arithmetic
behind each cost, `--joins` for the join-order search.

The full application:

```bash
# 1. The engine, compiled for the browser
./scripts/build-wasm.sh && ./scripts/sync-wasm.sh

# 2. A database (optional — the interface works without one)
./scripts/local-postgres.sh start && ./scripts/local-postgres.sh load
eval "$(./scripts/local-postgres.sh env)"
node server/qpe-server.mjs &                 # http://127.0.0.1:5174

# 3. The interface
cd web && npm install && npm run dev         # http://127.0.0.1:5173
```

Or with the Makefile: `make build wasm wasm-sync`, then `make pg-start pg-load`,
`make api`, `make ui`. Run `make` on its own for the full list.

## 9. Configuration

**No credential is ever read from a file in this repository.** Everything comes from the
environment.

| Variable | Default | Used by |
|---|---|---|
| `PGHOST`, `PGPORT`, `PGDATABASE`, `PGUSER`, `PGPASSWORD`, `PGSOCKETDIR` | — | `qpe-pg` and, through it, the HTTP boundary |
| `QPE_SERVER_PORT` | `5174` | The HTTP boundary |
| `QPE_SERVER_HOST` | `127.0.0.1` | The HTTP boundary. Loopback by default; change deliberately |
| `QPE_PG_BINARY` | `build/cli/qpe-pg` | Path to the CLI |
| `QPE_SERVER_TIMEOUT_MS` | `20000` | Subprocess timeout |
| `QPE_DEV_ERRORS` | unset | `1` includes PostgreSQL's own error text in responses |
| `QPE_API_TARGET` | `http://127.0.0.1:5174` | Where Vite proxies `/api` |

[`.env.example`](.env.example) documents the Docker path. `.env` is gitignored, and
`make check-secrets` proves no credential is committed.

## 10. PostgreSQL and sample data

Two ways, both reproducible. Neither puts a password in a file.

**Without Docker** — initdb a throwaway cluster on port 5433 over a Unix socket:

```bash
./scripts/local-postgres.sh start      # initdb if needed, then start
./scripts/local-postgres.sh load       # schema, 752,000 rows, read-only role
eval "$(./scripts/local-postgres.sh env)"
./scripts/local-postgres.sh destroy    # when finished
```

**With Docker**:

```bash
cp .env.example .env     # then fill in POSTGRES_PASSWORD
make db-up db-load
```

The schema is `users`, `orders`, `products`, `order_items` with primary keys, foreign
keys, CHECK constraints and 8 indexes. The seed is deterministic — generated from
`generate_series`, so two loads produce identical data and a comparison is reproducible.

The data is shaped to make the estimator's assumptions **visible**: `users.city` is
skewed so uniformity fails, `orders.amount` has a long tail so linear interpolation
fails, `users.age` is NULL in one row of 53, and `orders.status` has four values so
PostgreSQL emits an MCV list and no histogram.

`load` also creates the `qpe_ro` read-only role (§16).

## 11. Running everything

| Command | What it does |
|---|---|
| `make build` | Configure and build the engine, both CLIs, the benchmark and the tests |
| `make test` | The whole C++ suite |
| `make test-unit` | Everything except the live-database tests |
| `make api` | The HTTP boundary |
| `make ui` | The interface, in development mode |
| `make ui-build` | Type-check and build the interface for production |
| `make demo` | Analysis, then PostgreSQL's plan, then the comparison |
| `make demo-safety` | The read-only gate refusing destructive SQL |
| `make verify` | C++ suite and the secret check — runs on a fresh clone with only a compiler and CMake |
| `make verify-all` | Everything, including the cross-stage audit, live-database and frontend checks (needs `make wasm` and a database) |
| `make audit` | The cross-stage audit alone (needs `make wasm` first) |
| `make e2e` | The browser run (needs the three processes up) |

## 12. Example queries and what they show

The interface ships ten samples; these three are the ones worth running first.

**Predicate pushdown across a join**

```sql
SELECT u.name, o.amount
FROM users u JOIN orders o ON u.id = o.user_id
WHERE u.age > 25 AND o.amount > 100
```

Both predicates are written above the join and belong below it. Compare the *Logical
plan* and *Optimized plan* tabs: each filter moves to the table it constrains, and the
*Optimization* tab names the rule and the reason. Expect 4 events and 8 physical nodes.

**A four-relation join**

```sql
SELECT u.name, p.name, i.quantity
FROM users u
JOIN orders o ON u.id = o.user_id
JOIN order_items i ON i.order_id = o.id
JOIN products p ON p.id = i.product_id
WHERE u.age > 40
```

Four relations means the DP has a real choice: 10 subsets, 25 splits, 10 candidate join
trees. The benchmark attributes a **−32%** estimated-cost change here to join ordering
specifically, not to optimization in general.

**Where the estimator is wrong**

```sql
SELECT id, name FROM users WHERE city = 'city_0'
```

Run it, then open the PostgreSQL tab and ask for actual rows. Our estimate comes in at
**0.19× the measured count** — the uniformity assumption meeting a deliberately skewed
column, with PostgreSQL's MCV-based estimate beside it for contrast.

## 13. Testing

Five suites. They are listed separately rather than summed because they are not
interchangeable — each can claim something the others cannot.

| Suite | Command | Count |
|---|---|---|
| C++ engine | `./build/tests/qpe_tests` | **707** (27 in the `PostgresLive` suite; with no database 682 pass and 25 skip) |
| HTTP boundary | `node --test server/qpe-server.test.mjs` | **22** |
| Frontend | `cd web && npm test` | **126** |
| WebAssembly C ABI | `node ts/smoke-test.mjs` | **51** |
| Browser, end to end | `node web/e2e/browser-check.mjs` | **33** |
| Cross-stage audit | `node tools/pipeline-audit.mjs` | **618 invariants** |

Beyond counting cases, three mechanisms are worth naming:

* **Differential testing.** A test-only reference evaluator *executes* the original and
  optimized plans over 2,100 randomly generated queries per run and demands identical
  results. This is what makes "the rewrites preserve semantics" a tested claim.
* **Mutation testing.** 39 deliberately planted optimizer bugs; 37 caught, 2 documented
  as provably unreachable clamps rather than rounded up.
* **Cross-stage invariants.** The unit tests check each stage; `tools/pipeline-audit.mjs`
  checks that the stages *agree* — that the cost summary matches the plan it summarises,
  that every physical node implements a logical node that exists, that no optimizer event
  names a node that does not.

The suite is clean under AddressSanitizer and UndefinedBehaviorSanitizer, and Valgrind
reports no errors on the CLI paths.

## 14. Benchmarks

```bash
make bench                                       # the tables
eval "$(./scripts/local-postgres.sh env)"        # optional: adds the PostgreSQL columns
make bench-report                                # regenerates docs/benchmark-results.md
```

Full results: [`docs/benchmark-results.md`](docs/benchmark-results.md). Methodology:
[`bench/README.md`](bench/README.md).

**The engine plans queries; it does not execute them**, so there is no speedup here and
none is claimed. Two kinds of number are reported and kept apart: measured planning time,
and this engine's own cost estimate for the plan before and after optimization.

What the 20-query corpus showed:

| Finding | Evidence |
|---|---|
| Predicate pushdown is where the gains are on two-relation joins | −24.9% on `q08` with pushdown alone |
| Join ordering is where they are on three and four | −37.1% on `q10` with join-ordering alone, where pushdown alone does nothing |
| **Projection pruning scores as a cost *increase*** | A consistent ≈ +6%. The cost model has no row-width term, so it charges for the projections pruning inserts and cannot see the narrower rows they produce. No wrong decision results — pruning is a rule, not a cost-based choice — but the figure misreports a real benefit |
| 15 of 20 row estimates land within 1.5× of PostgreSQL's | With the two known misses measured: ≈0.19× on skew, ≈1.87× on a long tail. PostgreSQL's side comes from a random `ANALYZE` sample, so the second digit moves between database loads |
| The join-order DP is ~90% of optimizer time | On a four-relation query in a `Release` build, optimization takes ≈537 µs with join reordering enabled and ≈55 µs with it disabled (`qpe-bench --rules pushdown,pruning`). Total planning stays under a millisecond. Absolute microseconds are machine-, cache- and build-type-dependent; the ~90% share is the finding |
| The relation cap works | Whole-process planning time rises to ≈37 ms at 12 relations (261,625 splits examined) and falls to ≈7 ms at 13, where the enumerator reports `Blocked` with the reason and keeps the written order |

The corpus deliberately includes queries the optimizer cannot improve. A benchmark
containing only improvable queries is a flattering benchmark.

## 15. Known limitations

**Not supported** — each rejected with a clear error, never silently misparsed:
subqueries, CTEs, outer joins, `HAVING`, `DISTINCT`, set operations, window functions,
`CASE`, `IN`, `BETWEEN`, `LIKE`, `IS NULL`, and any non-`SELECT` statement. The full
grammar is frozen in [`docs/sql-subset.md`](docs/sql-subset.md).

**Not modelled by the cost model:**

| Not modelled | Consequence |
|---|---|
| Indexes and access paths | No index scans, so no index-vs-scan decision. PostgreSQL will sometimes pick a shape we cannot express |
| Row width | Projection pruning's benefit is invisible to the cost model (§14) |
| Buffer pool and cache | A hot table costs the same as a cold one |
| Data correlation and skew | The independence and uniformity assumptions, applied everywhere |
| Histograms | One NDV and one range per column, so no per-bucket resolution |
| Interesting orders | One plan per relation subset, so no sort-enabling join order |
| Parallelism, memory pressure, spilling | Single-threaded, and a hash build is assumed to fit |

**Architectural, with known fixes:**

* The API types in `web/src/api/types.ts` are hand-written from the C++ serializers, so a
  rename surfaces at runtime rather than at build time.
* The HTTP boundary spawns a process per request. Fine for a developer tool, wrong for a
  deployment.
* Join-order search is capped at 12 relations; above that the written order is kept, and
  the optimizer says so.
* The Emscripten build path is supported but unverified here — the CDN was unreachable in
  the development environment, so the wasi build is what ships.

**The engine does not execute queries.** It plans them. Every actual row count in this
project comes from PostgreSQL.

## 16. Security

Full argument: [`SECURITY.md`](SECURITY.md). The short version.

A query-analysis tool must not be able to modify the database it analyses — someone will
type `DROP TABLE users` just to see the plan. Three independent layers:

| Layer | Mechanism | Verified by |
|---|---|---|
| 1. `SqlPolicy` | A fail-closed allowlist in C++, run before a byte is sent | 33 unit tests; 11 destructive statements refused against a live database with `count(*)` asserted unchanged in the same test (`make demo-safety` prints 6 of them with the rule that refused each) |
| 2. Read-only session | `SET default_transaction_read_only = on` at connect | Live tests |
| 3. Read-only role | `qpe_ro`: CONNECT, USAGE, SELECT and nothing else | Two live tests that **bypass layers 1 and 2** and confirm PostgreSQL itself refuses the write |

Also true, and checked by `make check-secrets`:

* No credential in the repository, in any source file, or in any log line.
* The browser holds no credential and can reach no database: there is no function in the
  WebAssembly C ABI that takes a host, a port or a password.
* `EXPLAIN ANALYZE` executes the query, so it requires an explicit acknowledgement in the
  request and the interface warns before sending it.
* PostgreSQL's own error text is stripped before any response reaches a browser.

## 17. Troubleshooting

| Symptom | Cause and fix |
|---|---|
| `This build has no PostgreSQL support` | libpq headers were missing at configure time. Install `libpq-dev` and re-run `cmake -S . -B build` |
| `No database is configured in the environment` | Run `eval "$(./scripts/local-postgres.sh env)"` first |
| The interface says *Engine failed* | The module is missing or stale. `./scripts/build-wasm.sh && ./scripts/sync-wasm.sh` |
| `sync-wasm.sh` warns that the module is older than the source | Exactly what it is for. Rebuild with `./scripts/build-wasm.sh` |
| *The database API is not reachable* in the PostgreSQL tab | The HTTP boundary is not running: `node server/qpe-server.mjs`. Everything else keeps working |
| `Unknown table 'order_items'` from the browser | A stale WebAssembly module predating a schema change. Rebuild and re-sync |
| `Only read-only SELECT queries are currently supported.` | The gate working. See §16 |
| `Our engine could not plan this query` but PostgreSQL accepts it | The SQL subset is narrower than PostgreSQL's grammar. §15 |
| `permission denied for table users` | You are connected as `qpe_ro`. That is layer 3 doing its job; use `local-postgres.sh env` for the owning role |
| Port 5433 already in use | `./scripts/local-postgres.sh status`, then `stop` or `destroy` |

## 18. Going deeper

The detailed write-ups, each with the reasoning rather than just the mechanism:

| Document | Covers |
|---|---|
| [`ARCHITECTURE.md`](ARCHITECTURE.md) | Component responsibilities, the algorithms, complexity, and the design trade-offs |
| [`docs/internals/pipeline.md`](docs/internals/pipeline.md) | Why four representations, and what each one is for |
| [`docs/internals/predicate-pushdown.md`](docs/internals/predicate-pushdown.md) | The rule, its correctness argument, and what blocks it |
| [`docs/internals/projection-pruning.md`](docs/internals/projection-pruning.md) | Required-column analysis |
| [`docs/internals/join-ordering.md`](docs/internals/join-ordering.md) | The join graph, the DP, and why bushy trees |
| [`docs/internals/cost-model.md`](docs/internals/cost-model.md) | Statistics, selectivity, cardinality, costing, physical planning, and a worked example |
| [`docs/internals/postgresql.md`](docs/internals/postgresql.md) | The adapter, the statistics import, and the comparison |
| [`docs/internals/webassembly.md`](docs/internals/webassembly.md) | The C ABI, and why not Embind |
| [`docs/internals/web-interface.md`](docs/internals/web-interface.md) | The frontend architecture |
| [`SECURITY.md`](SECURITY.md) | Trust boundaries and the read-only argument |
| [`INTERVIEW_GUIDE.md`](INTERVIEW_GUIDE.md) | The project explained, the algorithms, the trade-offs, and the honest failure cases |
| [`docs/audit.md`](docs/audit.md) | The Milestone 9 repository audit and its findings |
| [`docs/benchmark-results.md`](docs/benchmark-results.md) | Measured results |
| [`docs/original-design.md`](docs/original-design.md) | The design document written before implementation |
| `docs/milestone-*-report.md` | What each milestone built, and what went wrong in it |

## 19. Future work

In the order a next contributor should take them:

1. **Row width in the cost model.** The one measured defect (§14). The statistics already
   record `averageWidth` per column; carrying it through the cardinality estimate and
   scaling the projection and hash-build terms would make pruning's benefit visible.
2. **Index and access-path modelling.** The largest source of plan-shape disagreement
   with PostgreSQL, and the prerequisite for a meaningful `LIMIT` path.
3. **Histogram-based selectivity.** Would fix both measured estimation misses at once.
4. **Outer joins**, with the pushdown rule's correctness argument extended rather than
   assumed.
5. **Generated TypeScript types** from the C++ serializers, so a rename is a build
   failure.
6. **A long-lived server process** with a connection pool, instead of one subprocess per
   request.
7. **Interesting orders**, so a join order that enables a merge join can be chosen.

## 20. License

Educational project.
