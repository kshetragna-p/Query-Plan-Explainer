# PostgreSQL integration

*Part of the Query Plan Explainer internals. [Back to the README](../../README.md) · [Architecture](../../ARCHITECTURE.md)*

---

## PostgreSQL Integration

PostgreSQL joins the project as two things and emphatically not as a third. It is an
**execution backend** (so `EXPLAIN ANALYZE` can tell us what actually happened) and a
**statistics source** (so our cost model works from real numbers). It is **not** our
optimizer. Parsing, planning, optimization and costing stay in the C++ engine; PostgreSQL
is the reference we measure ourselves against.

### How PostgreSQL fits in

```
   C++ Query Engine                       (knows nothing about PostgreSQL)
          │
          ├── Catalog ◀──────────┐
          └── StatisticsCatalog ◀┤        (interfaces, filled from outside)
                                 │
                   ┌─────────────┴──────────────┐
                   │  PostgresCatalogProvider   │   information_schema
                   │  PostgresStatisticsProvider│   pg_class, pg_stats
                   └─────────────┬──────────────┘
                                 │
                        ┌────────▼─────────┐
                        │ DatabaseAdapter  │   (interface)
                        ├──────────────────┤
                        │ PostgresAdapter  │ ──── libpq ──▶ PostgreSQL
                        │ FakeAdapter      │ ──── canned responses (tests)
                        └──────────────────┘
```

Two properties this buys:

**The optimizer cannot reach PostgreSQL.** `core/src/db/postgres_adapter.cpp` is the only
file in the whole engine that includes `libpq-fe.h`. The planner, the cost model and the
rules depend on `Catalog` and `StatisticsCatalog`, which are interfaces. If libpq
disappeared, that one file and its CMake target would be the only casualties.

**Everything is testable with no server.** `FakeAdapter` implements the same interface over
canned responses, so the policy gate, the EXPLAIN parser and the statistics conversions are
covered on any machine. The 27 live-database tests are a separate, smaller set that check
we speak the real protocol — and they *skip* rather than fail when nothing is configured,
because a suite that fails for environmental reasons gets ignored.

libpq is **optional at build time**. Without it the engine still builds, every
non-database test still runs, and the adapter compiles to a stub that explains why it is
unavailable. Making a database a hard dependency would mean nobody could work on the
parser without installing one.

### Docker setup

```bash
cp .env.example .env     # then fill in POSTGRES_PASSWORD
make db-up               # docker compose up -d --wait
make db-load             # schema + seed, ~20 seconds
```

`docker-compose.yml` contains **no credentials**. Every value comes from the environment,
and `${POSTGRES_PASSWORD:?...}` makes Compose refuse to start rather than silently
substitute an empty string — which for a password means trust authentication, i.e. none.

Two settings in it are worth explaining:

* `max_parallel_workers_per_gather=0`. Our engine has no parallel operators, so with
  parallelism on, PostgreSQL's plans sprout `Gather` and `Parallel Seq Scan` nodes we have
  no counterpart for, and the comparison becomes a comparison of two execution models
  rather than of two join orderings. Turn it back on to see what we are *not* modelling —
  that is a genuinely interesting exercise, just a different one.
* `work_mem=16MB` and `shared_buffers=256MB`. Both change which plans PostgreSQL picks, and
  comparing against a server with 128 kB of `work_mem` would be comparing against an
  artefact of the configuration.

### Without Docker

A Docker daemon is not always available — a restricted CI runner, a locked-down machine, a
container that cannot nest containers — and "you need Docker" is a poor answer when
`initdb` is right there.

```bash
make pg-start                      # initdb if needed, then start on port 5433
make pg-load                       # database, schema, seed
eval "$(make -s pg-env)"           # export PGHOST, PGPORT, PGDATABASE, PGUSER
make pg-stop                       # or: make pg-destroy
```

The cluster uses trust authentication over a Unix socket with **no TCP listener at all**,
so no password exists to leak. This is also the path the project's own verification runs
against, which means the integration is exercised wherever `initdb` exists rather than only
where Docker happens to work.

### Schema

`db/schema.sql`. Four tables, shaped to make optimization *visible*:

```
users ──┐
        │ users.id = orders.user_id
        ▼
     orders ──┐
              │ orders.id = order_items.order_id
              ▼
       order_items ──┐
                     │ order_items.product_id = products.id
                     ▼
                  products
```

| Table | Rows | Why it is that size |
|---|---|---|
| `users` | 50,000 | A medium dimension table |
| `products` | 2,000 | Small enough that a nested loop join against it can win on cost |
| `orders` | 200,000 | A fact table, ~4 per user but unevenly distributed |
| `order_items` | 500,000 | The largest; the four-way join through it is where ordering matters most |

Primary keys, foreign keys, check constraints, and eight indexes. The indexes are
deliberate: a comparison in which PostgreSQL only ever picks `Seq Scan` teaches nothing.
Our engine has no index operators at all, so these are exactly where the two planners are
*expected* to diverge — and seeing that divergence explained is the point.

Columns are chosen for a spread of selectivities: `users.id` is unique, `users.city` has 30
values, `orders.status` has 4. Equality on each produces a wildly different estimate.
`users.age` and `users.city` are nullable, so `null_frac` is non-zero and the
`(1 - nullFraction)` factor in our selectivity model has something to do.

### Seed data

`db/seed.sql`. Generated from `generate_series` rather than shipped as a dump: a
700,000-row INSERT script is megabytes of unreviewable repository, while a few dozen lines
of SQL make the *shape* of the data legible.

**Deterministic.** There is no `random()` anywhere; every value is a pure function of the
row number. That matters because the whole point of this database is comparing estimates
against actual row counts, and if the data changed between runs a changed estimate could be
the data rather than the code.

**Deliberately non-uniform.** Our selectivity model assumes uniformity, so data that was
genuinely uniform would flatter it and hide the error we most want to be able to see:

* `city_0` holds about 17% of users; the other 29 cities hold about 3% each.
* `orders.status` is 70% `'paid'`.
* `amount` is 5–1004 for 99% of orders and 2000–10000 for the other 1%.
* `age` is triangular over 18–87, with the centre about 43× denser than the edges.

Getting `age` right took three attempts, and the failures are instructive. The first used
`(i*7)%35 + (i*13)%35`; the second `(37i mod 70 + 53i mod 70)/2` with both multipliers
coprime to the modulus. Both produced **14 distinct ages across 50,000 rows**, because for
any two linear residue sequences with the same modulus, `(a·i + b·i) mod m = (a+b)·i mod m`
— the sum is itself a linear sequence and collapses. The fix averages a *fast-cycling* and
a *slow-cycling* component, `(i % 70 + (i/70) % 70) / 2`, whose parts are genuinely free of
each other. 70 distinct values, verified before being written into SQL.

`ANALYZE` is part of loading, not a tuning step: on a freshly loaded table `reltuples` is
`-1` and `pg_stats` is empty, so without it every estimate on both sides would be a
default.

### Executing queries

```bash
./build/cli/qpe-pg run --sql "SELECT count(*) FROM orders WHERE status = 'paid'"
```

Results come back structured: typed columns, NULL distinct from empty string, and the
client-measured round trip — labelled as the round trip, because it is *not* the server's
execution time and conflating the two is how a benchmark becomes a lie.

Three outcomes, not two:

| Status | Means |
|---|---|
| `QueryFailed` | The server was reached and refused the statement |
| `ConnectionFailed` | The server could not be reached |
| `RejectedByPolicy` | Our gate refused it; it never reached the server |

Collapsing these into a boolean is how a UI ends up telling someone their SQL is wrong when
the server is down. Error objects keep our message and the server's message in **separate
fields**, so the boundary that decides what a user sees can choose rather than having the
choice made for it.

### EXPLAIN

```bash
./build/cli/qpe-pg explain --sql "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id WHERE u.age > 25 AND o.amount > 100"
```

```
Hash Join  (pg rows=172296 pg cost=6230.01)
├── Seq Scan on orders o  (pg rows=181162 pg cost=3971)
└── Hash  (pg rows=47553 pg cost=1189)
    └── Seq Scan on users u  (pg rows=47553 pg cost=1189)
```

`EXPLAIN (FORMAT JSON)` is parsed into `PostgresPlan` — a type **kept separate** from our
`PlanNode` and `PhysicalNode`. Three reasons, in increasing importance:

1. **It is a different vocabulary.** PostgreSQL has `Bitmap Heap Scan`, `Gather Merge`,
   `Memoize`, `Incremental Sort`, CTE scans and parallel workers. We have eight operators.
   Forcing its tree into ours would mean inventing operators we do not implement or
   discarding nodes, and both make the comparison a lie.
2. **It carries different facts.** Its costs are in PostgreSQL's units; `Actual Rows` is a
   measurement our tree has no equivalent of. One struct holding both invites code that
   adds a measured number to an estimated one.
3. **It is untrusted input.** This is JSON a server sent us, and it must tolerate missing
   fields, unknown node types and future PostgreSQL versions. Every field is `optional` for
   that reason. Our own plan types are built by our own planner and assumed well-formed.

One detail the parser gets right that is easy to get wrong: **`Actual Rows` is per loop**.
A nested loop's inner side showing `rows=3 loops=5` produced 15 rows, not 3.
`totalActualRows()` does the multiplication; with one loop the two agree, which is why the
bug is easy to miss.

### EXPLAIN ANALYZE

```bash
./build/cli/qpe-pg explain-analyze --sql "..."
```

```
Hash Join  (pg rows=172296 pg cost=6230.01)  [actual rows=172464 time=129.742ms]
├── Seq Scan on orders o  (pg rows=181162 ...)  [actual rows=181186 time=34.132ms]
└── Hash  (pg rows=47553 ...)                   [actual rows=47591 time=25.669ms]
    └── Seq Scan on users u  (pg rows=47553 ...)  [actual rows=47591 time=10.096ms]
Planning Time: 1.141 ms
Execution Time: 135.979 ms
```

**This executes the query.** `explainAnalyze()` requires an `acknowledgeExecution` flag and
refuses without it — not redundancy, but a way of putting the decision at the call site
where a reviewer sees it, since every other path in the adapter is guaranteed side-effect
free. The CLI warns, the policy verdict carries `executesQuery` so a UI can warn before the
user commits, and the statement timeout bounds how long it can run. See
[SECURITY.md](../../SECURITY.md).

### Importing PostgreSQL's statistics

```bash
./build/cli/qpe-pg stats
```

```
Statistics import:
  users: rows=PostgreSQL catalog, pages=PostgreSQL catalog
      columns with statistics:    7  [active, age, city, created_at, email, id, name]
  ...
Every statistic came from PostgreSQL's catalog.

users:
  rowCount  = 50000
  pageCount = 564
  column        NDV      nullFrac     min    max
  age           70       0.0192       18     87
  city          30       0.0105       -      -
  id            50000    0            2      49999
```

`pg_class` → row and page counts. `pg_stats` → NDV, null fraction, and bounds. Three
conversions matter, and all three are places where loading the value naively produces a
wrong answer rather than an obvious error:

**`reltuples` is not a row count.** It is the planner's estimate as of the last `ANALYZE`,
it is a float, and it is **`-1`** when the table has never been analyzed. Loading `-1` as a
row count gives the table a negative cardinality and every cost above it is nonsense. So
`-1` becomes "unknown", the documented default applies, and the report says
*"this table has never been ANALYZEd"*.

**`n_distinct` is signed, and the sign is semantic.** PostgreSQL stores a *negative* value
to mean "a fraction of the rows": `-1` means every value is distinct, `-0.5` means about
half are. Loading it raw hands the cost model a negative NDV, and `1/NDV` then produces a
negative selectivity. The conversion is `ndv = -n_distinct × rowCount`, which is why the
row count is read first. Live in this database: `users.id` reports `-1` and
`orders.user_id` reports `-0.25395`.

**Min and max need two sources.** This one only became apparent against a real server.
PostgreSQL builds a histogram only for values a most-common-values list does not already
cover — so a column whose distinct values *all* fit in the MCV list has
`histogram_bounds = NULL`. Measured here: `users.age` (70 distinct), `users.city` (30),
`orders.status` (4) and `products.category` (8) have **no histogram at all**, and those are
precisely the columns range predicates get written against.

So the provider reads both. `histogram_bounds` is ordered, so its endpoints are the
extremes. `most_common_vals` is ordered by **frequency**, so the endpoints mean nothing and
the bounds must be taken over the whole array — and it is used only when the list is
*complete* (`array_length(most_common_vals) >= n_distinct`), because an incomplete list
says nothing about the tails. Without that fallback, every `age > n` estimate would fall
back to the default 1/3.

Anything non-numeric is refused rather than guessed, exactly as the statistics file loader
refuses a string range.

### Fallback when statistics are missing

```
PostgreSQL statistics available?
        │
   ┌────┴────┐
  yes        no
   │          │
  use      Milestone 6's documented defaults,
  them     and mark every estimate as defaulted
```

Per *statistic*, not per table — a table can have a real `reltuples` and no column
statistics at all, which is exactly the state before anyone runs `ANALYZE`.

A fallback is never presented as PostgreSQL-derived. The catalog's own label says so, and
`--stats` prints it:

```
Statistics source: PostgreSQL public (incomplete; some estimates use documented defaults)
```

A connection failure yields **no** statistics rather than partial ones: Milestone 6's
estimator handles an empty catalog correctly and marks everything as defaulted, which is
the honest outcome, whereas inventing figures would present a fallback as real data.

### Reading the real schema

Up to Milestone 6 the engine bound every query against a hardcoded fixture catalog. That
was fine while nothing else had an opinion about the schema. Milestone 7 added a real
database and the two promptly disagreed — the fixture gave `orders` a `product_id` column,
while the SQL schema models that relationship properly through `order_items`. So

```sql
SELECT ... FROM users u JOIN orders o ON u.id = o.user_id
                        JOIN products p ON p.id = o.product_id
```

bound successfully in our engine and was then rejected by PostgreSQL with
*"column o.product_id does not exist"*. A comparison is only meaningful for queries both
accept, and a hardcoded catalog makes that set impossible to know.

`PostgresCatalogProvider` reads `information_schema.columns`, so `qpe-pg` binds against the
actual schema and our binder agrees with PostgreSQL's parser by construction — for any
schema, including one changed five minutes ago. It uses `information_schema` rather than
`pg_attribute` because it respects the connecting role's privileges: a table the role
cannot see should not appear in the catalog our binder uses, or we would plan queries the
database will refuse.

PostgreSQL's dozens of types map onto our four. Dates and timestamps deliberately become
`String` rather than `Integer`: they are ordered, but estimating a range on one needs a
date literal placed on a numeric axis, and the statistics loader already refuses
non-numeric bounds for the same reason. Calling them `String` is the honest description of
what this engine can do with them. An unrecognised type becomes `Unknown`, which the binder
permits in a projection and refuses in arithmetic.

The offline `qpe` tool still uses the fixture, because it has no database to ask — the two
now cover the same tables so the same query works in both.

---

## Comparing our optimizer with PostgreSQL

```bash
./build/cli/qpe-pg compare-analyze --sql "SELECT u.name, o.amount, i.quantity
    FROM users u JOIN orders o ON u.id = o.user_id
    JOIN order_items i ON i.order_id = o.id WHERE u.age > 60 AND o.amount > 500"
```

```
OUR OPTIMIZER                                                     |   POSTGRESQL
------------------------------------------------------------------+---------------------------
PhysicalProject [u.name, o.amount, i.quantity]                    |   Hash Join
└── PhysicalHashJoin [INNER, (i.order_id = o.id), build on left]  |   ├── Seq Scan on order_items i
    ├── PhysicalHashJoin [INNER, (u.id = o.user_id), ...]         |   └── Hash
    │   ├── PhysicalProject [u.id, u.name]                        |       └── Hash Join
    │   │   └── PhysicalFilter [(u.age > 60)]                     |           ├── Seq Scan on orders o
    │   │       └── PhysicalSeqScan [users AS u]                  |           └── Hash
    │   └── PhysicalProject [o.id, o.user_id, o.amount]           |               └── Bitmap Heap Scan on users u
    │       └── PhysicalFilter [(o.amount > 500)]                 |                   └── Bitmap Index Scan using users_age_idx
    │           └── PhysicalSeqScan [orders AS o]                 |
    └── PhysicalProject [i.order_id, i.quantity]                  |
        └── PhysicalSeqScan [order_items AS i]                    |
```

### Our cost units and PostgreSQL's are never combined

```
Separate measurements, deliberately NOT combined:
  Our estimated cost .............. 26195.10 our cost units (our estimate)
  PostgreSQL estimated cost ....... 16487.15 PostgreSQL cost units (PostgreSQL estimate)
  Our estimated rows .............. 205585.32 rows (our estimate)
  PostgreSQL estimated rows ....... 72852 rows (PostgreSQL estimate)
  PostgreSQL actual rows .......... 71335 rows (PostgreSQL measured)
  PostgreSQL execution time ....... 148.585 ms (PostgreSQL measured)
```

`26195 / 16487` is a number with no meaning, and printing it as a "speedup" would be the
single most misleading thing this project could do. So the type system refuses to let it
happen: every quantity is a `Measurement` carrying its source and its unit, there is **no
arithmetic operator on the type**, and `Measurement::comparable()` answers whether two may
legitimately be compared:

| Unit | Comparable across sources? |
|---|---|
| Rows | **Yes** — a row is a row, whoever counted it |
| Milliseconds | **Yes** — time is physical |
| Our cost units | Only with our own |
| PostgreSQL cost units | Only with PostgreSQL's |

A test greps the rendered output for `speedup`, `faster`, `% improvement` and `cost ratio`
and fails if any appears.

### Estimated versus actual

Rows *are* comparable, so that comparison is made — and it is the useful one:

```
relation      ours                        postgres          our rows   pg rows    actual   ours x   pg x
--------------------------------------------------------------------------------------------------------
i             PhysicalSeqScan (+filter)   Seq Scan            500000    500000    500000     1.00   1.00
o             PhysicalSeqScan (+filter)   Seq Scan         190084.13    102272    101978     1.86   1.00
u             PhysicalSeqScan (+filter)   Bitmap Heap Scan 19188.91      14247     14040     1.37   1.01
(join 1)      PhysicalHashJoin            Hash Join        205585.32     72852     71335     2.88   1.02
(join 2)      PhysicalHashJoin            Hash Join        71815.47      29141     28647     2.51   1.02
```

`1.00` is a perfect estimate. We are 1.4–2.9× high; PostgreSQL is within 2%. Both numbers
are informative, and the reasons are specific:

**`o` at 1.86×** is the uniformity assumption. `amount` spans 5–9989, so
`(9989-500)/9984 = 0.95` of the range lies above 500 — but 99% of the *mass* is below 1004,
so the true share is 51%. PostgreSQL has a histogram and gets it right. This is the
documented limitation from Milestone 6, visible on real data.

**The joins at 2.5–2.9×** compound the scan errors, which is how estimation error behaves:
multiplicatively up the tree. It is the best argument for getting leaf estimates right.

**PostgreSQL's `Bitmap Heap Scan`** on `users` is an operator we have no counterpart for.
The comparison reports it rather than mapping it onto `PhysicalSeqScan`, because that
divergence is real — it has index operators and we do not.

### Why scans are paired after the filter

PostgreSQL has no separate `Filter` node: it folds a filter into the scan below, so
`Seq Scan on orders` reports rows **after** filtering. Our tree keeps `Filter` separate, so
our `PhysicalSeqScan` reports rows **before**.

Pairing the two scan nodes directly compares a pre-filter count against a post-filter one
and reports an estimation error where there is none — on one query it made a near-perfect
estimate look 10% out. The comparison instead uses the top of our single-relation subtree,
which is what PostgreSQL's scan node emits, and labels it `(+filter)` so a reader can find
the number in our plan.

### Why joins are a set, not pairs

Two independent planners can produce different tree shapes, different node counts and
operators the other has no concept of. Pairing joins positionally would produce confident
nonsense exactly when the shapes diverge — which is when a comparison is most interesting.
Scans are paired by relation alias, which is unambiguous; joins are listed.

---
