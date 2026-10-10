# Query Plan Explainer & Mini Query Optimizer

An educational SQL query optimizer built from scratch in C++17. It takes a SQL
query and shows how a database turns it into an execution plan — parsing it,
converting it to relational algebra, optimizing the plan, and explaining *why*
each optimization was applied.

**Current status: Milestone 8 of 10 complete.**
SQL text → tokens → AST → bound query → relational algebra → logical plan →
rule-based optimizer → join-order DP → cardinality and cost estimation →
physical plan works end to end; the same C++ core runs **in the browser as
WebAssembly**, **against a real PostgreSQL server** for side-by-side plan
comparison, and now behind an **interactive React interface** that draws every
stage of it. 925 automated checks pass across five suites — including a
differential test that *executes* the original and optimized plans over 2,100
randomly generated queries and demands identical results, a mutation-testing
pass over 39 deliberately planted bugs, 24 tests against a live PostgreSQL
instance, and 33 end-to-end assertions driven through a real browser.
Benchmarking and production hardening are Milestones 9 and 10.

## What works today

```
SQL ──▶ Lexer ──▶ Tokens ──▶ Parser ──▶ AST ──▶ Binder ──▶ Bound query
                                                              │
                                    ┌─────────────────────────┴───────────┐
                                    ▼                                     ▼
                          Relational Algebra                      Logical Plan
                          (π, σ, ⋈, γ, τ)                  (LogicalProject, …)
                                                                          │
                                                                          ▼
                                                         Optimizer (rule driver)
                                                           ├─ PredicatePushdown
                                                           ├─ ProjectionPruning
                                                           └─ JoinOrderOptimization
                                                                ├─ join graph
                                                                ├─ DP over relation subsets
                                                                └─ CostEstimator
                                                                          │
                              Statistics ─▶ Cardinality ─▶ Cost Model ─────┘
                              (external)    estimation     (cost units)
                                                                          │
                                                                          ▼
                                                              PhysicalPlanner
                                                           ├─ candidate operators
                                                           ├─ cost each candidate
                                                           └─ select the cheapest
                                                                          │
                                                                          ▼
                                            physical plan + rows + costs + breakdowns
                                                                          │
                                                     original plan + optimized plan
                                                        + explained event timeline
                                                                          │
                         ┌────────────────────────────────────────────────┴───┐
                         ▼                                                    ▼
              JSON over the C ABI                                   PlanComparer
            (qpe_analyze_query)                              our plan vs PostgreSQL's
                         │                                                    ▲
                         ▼                                                    │
              WebAssembly module                                  DatabaseAdapter
                         │                                    ├─ SqlPolicy (read-only gate)
                         ▼                                    ├─ EXPLAIN / EXPLAIN ANALYZE
             TypeScript QueryEngine                           ├─ pg_stats → Statistics
            (discriminated-union result)                      └─ information_schema → Catalog
                         │                                                    ▲
                         ▼                                                    │
                   React interface  ──── HTTP /api ────▶  server/qpe-server.mjs
                   (plan graph, timeline,                 (execFile, argv array;
                    cost analysis, diff)                   the only credential holder)
                                                                              │
                                                                              ▼
                                                                    PostgreSQL server
```

The two paths are deliberately disjoint. The WebAssembly module analyses queries
with no network access of any kind — there is no function in its C ABI that takes
a host, a port or a credential — and PostgreSQL is reached only from the native
`qpe-pg` binary, server-side, behind an HTTP boundary that holds the only
credential in the system. See [`SECURITY.md`](SECURITY.md) for why the boundary
is drawn there and [`server/README.md`](server/README.md) for how it is held.

| Component | Status |
|---|---|
| Lexer (tokenizer) | ✅ Complete, 30 tests |
| Recursive-descent + Pratt parser | ✅ Complete, 26 tests |
| AST with source locations | ✅ Complete |
| Operator precedence & associativity | ✅ Complete, 22 tests |
| Error messages with carets | ✅ Complete, 19 tests |
| Catalog & schema representation | ✅ Complete |
| Binder / column resolution | ✅ Complete, 54 tests |
| Relational algebra + renderer | ✅ Complete |
| Logical planner & schema propagation | ✅ Complete, 42 tests |
| JSON serialization | ✅ Complete, 44 tests |
| Plan validator | ✅ Complete, 5 tests |
| Predicate pushdown (INNER joins) | ✅ Complete, 38 tests |
| Projection / column pruning | ✅ Complete, 27 tests (incl. 5 anti-optimization, 6 interaction) |
| Optimizer driver, events, before/after | ✅ Complete, 16 tests |
| Join graph extraction | ✅ Complete, 13 tests |
| Join-order DP enumerator (bushy) | ✅ Complete, 20 tests |
| Join reordering rule | ✅ Complete, 23 tests |
| Cost-estimation interface | ✅ Complete, 4 tests |
| Statistics layer + JSON loader | ✅ Complete, 19 tests |
| Selectivity estimation | ✅ Complete, 30 tests |
| Cardinality estimation | ✅ Complete, 25 tests |
| Cost model (configurable) | ✅ Complete, 32 tests |
| Physical operators & planner | ✅ Complete, 31 tests |
| Read-only SQL safety gate | ✅ Complete, 33 tests |
| PostgreSQL adapter (libpq, optional) | ✅ Complete, 52 tests |
| `EXPLAIN` / `EXPLAIN ANALYZE` plan parsing | ✅ Complete |
| `pg_stats` → statistics import | ✅ Complete |
| `information_schema` → catalog | ✅ Complete |
| Plan comparison (ours vs PostgreSQL) | ✅ Complete, 20 tests |
| Live-database tests | ✅ 24 tests against a real server |
| WebAssembly C ABI + TypeScript wrapper | ✅ Complete, 26 tests + 51 smoke checks |
| Differential (execution) testing | ✅ 2,100 random queries per run |
| Mutation testing | ✅ 39 planted bugs; 37 caught, 2 provably unreachable |
| PostgreSQL JSON wire format | ✅ Complete, 15 tests |
| Server-side HTTP boundary | ✅ Complete, 22 tests |
| React + TypeScript frontend (Vite) | ✅ Complete, 124 tests |
| Interactive plan graph (React Flow + dagre) | ✅ Complete |
| Original vs optimized comparison | ✅ Complete, by stable node identity |
| Optimization timeline from engine events | ✅ Complete |
| Cost analysis view | ✅ Complete |
| Browser end-to-end verification | ✅ 33 assertions, real Chromium + real PostgreSQL |
| Outer joins, index scans, merge joins | ⬜ Later (extension points in place) |
| Benchmarking framework | ⬜ Milestone 9 |
| Production hardening | ⬜ Milestone 10 |

## Build

Requires CMake ≥ 3.16 and a C++17 compiler. GoogleTest is vendored under
`third_party/`, so the build needs no network access.

```bash
cmake -S . -B build
cmake --build build -j
```

## Run the tests

```bash
cd build && ctest --output-on-failure
```

All 695 tests pass, and the suite is clean under AddressSanitizer,
UndefinedBehaviorSanitizer and Valgrind.

That is the C++ suite. There are four more, each able to claim something the
others cannot:

| Suite | Command | Covers |
|---|---|---|
| C++ engine | `./build/tests/qpe_tests` | 695 tests, 24 of them against a live database |
| Server boundary | `node --test server/qpe-server.test.mjs` | 22 tests: argv safety, error stripping, the execution acknowledgement |
| Frontend | `cd web && npm test` | 124 tests over components, data handling and interactions |
| WebAssembly C ABI | `node ts/smoke-test.mjs` | 51 checks against the real module |
| Browser, end to end | `node web/e2e/browser-check.mjs` | 33 assertions in a real Chromium against a real PostgreSQL |

They are listed separately rather than summed into one figure because they are
not interchangeable. The frontend suite mocks the engine and stubs the graph
canvas, so it cannot speak for layout or for the module actually instantiating —
and the browser run found three defects none of the others could, which is in
[`docs/milestone-8-report.md`](docs/milestone-8-report.md) §5.

24 of those (`PostgresLive.*`) need a PostgreSQL server. 22 **skip themselves**
when none is configured — the other two assert that a missing or misconfigured
database fails as a connection error rather than a crash — so the suite is green on a
machine with no database (658 pass, 22 skip):

```bash
make test-unit    # everything except the live-database tests
make test-live    # only those, once a server is running
```

## Use the CLI

```bash
./build/cli/qpe --sql "SELECT name FROM users"                      # logical plan
./build/cli/qpe --sql "SELECT name FROM users" --algebra            # relational algebra
./build/cli/qpe --sql "SELECT name FROM users" --plan --ids --rels  # with metadata
./build/cli/qpe --sql "SELECT ... JOIN ... WHERE ..." --optimize    # before/after + why
./build/cli/qpe --sql "SELECT ... JOIN ..." --joins                 # join graph + DP enumeration
./build/cli/qpe --sql "SELECT ... JOIN ..." --physical              # physical plan, rows and costs
./build/cli/qpe --sql "SELECT ..." --breakdown --alternatives       # where every cost came from
./build/cli/qpe --sql "SELECT 1 FROM users" --stats                 # the statistics behind the estimates
./build/cli/qpe --sql "..." --physical --no-stats                   # plan knowing nothing
./build/cli/qpe --file query.sql --all                              # every stage + JSON
```

| Flag | Effect |
|---|---|
| `--sql "..."` | Read the query from the command line |
| `--file path` | Read the query from a file |
| `--tokens` | Print the token stream |
| `--ast` | Print the abstract syntax tree |
| `--algebra` | Print the relational algebra expression |
| `--plan` | Print the logical query plan (default) |
| `--optimize` | Original vs optimized plan, with an explained event for every change |
| `--joins` | Join graph, subset enumeration and every candidate's estimated rows and cost |
| `--physical` | Physical plan with estimated rows and costs at every level |
| `--stats` | The statistics the estimates are derived from |
| `--breakdown` | Per-operator cost breakdown (implies `--physical`) |
| `--alternatives` | Rejected physical candidates and their costs |
| `--confidence` | Mark each estimate `from statistics`, `partially defaulted` or `defaulted` |
| `--stats-file f` | Load statistics from JSON file `f` instead of the fixture |
| `--no-stats` | Plan with no statistics at all, to show the documented defaults |
| `--json` | Also print JSON for the selected stages |
| `--all` | Every stage, with JSON |
| `--ids` | Show plan node IDs |
| `--schema` | Show each node's output schema |
| `--rels` | Show each node's RelationSet |
| `--compact` | Single-line JSON |

The engine is queried against a small built-in sample catalog (`users`, `orders`,
`products`, `accounts`) and a matching statistics fixture. **Statistics are external
data** — supply your own with `--stats-file`. The catalog no longer has to be a
fixture either: `qpe-pg` reads the real one out of `information_schema`, which is what
keeps our binder and PostgreSQL's parser agreeing on what columns exist.

Costs printed anywhere are in **cost units** internal to this model: not
milliseconds, not I/O operations, and not comparable with any other system's cost
numbers.

### The database CLI

`qpe` never opens a socket. Everything that talks to PostgreSQL lives in a second
binary, `qpe-pg`, which takes its connection details from the environment and
never from a flag or a literal in the source:

```bash
eval "$(make -s pg-env)"                 # or: export PGHOST=... PGDATABASE=...
./build/cli/qpe-pg ping
./build/cli/qpe-pg compare-analyze --sql "SELECT ..."
```

| Command | Effect |
|---|---|
| `ping` | Connect, report the server version, and leave |
| `run --sql "..."` | Execute a `SELECT` through the read-only gate and print the rows |
| `explain --sql "..."` | PostgreSQL's plan, with its own estimates. Does **not** execute |
| `explain-analyze --sql "..."` | Executes the query and reports actual rows and timings |
| `stats` | Import `pg_stats` and show what was found, defaulted or missing |
| `compare --sql "..."` | Our plan beside PostgreSQL's, estimates only |
| `compare-analyze --sql "..."` | The same, plus PostgreSQL's actual row counts |

Anything that is not a `SELECT` is refused before a byte reaches the server — see
[PostgreSQL Integration](#postgresql-integration) and
[`SECURITY.md`](SECURITY.md).

## Example

```bash
$ ./build/cli/qpe --sql "SELECT u.name FROM users u WHERE u.age > 20" --ast
```

```
SelectStatement
├── SelectList
│   └── SelectItem
│       └── ColumnRef(table=u, column=name)
├── From
│   └── Table(users AS u)
└── Where
    └── BinaryExpression(>)
        ├── ColumnRef(table=u, column=age)
        └── Literal(Integer, 20)
```

The same AST as JSON (abridged):

```json
{
  "type": "SelectStatement",
  "selectAll": false,
  "select": [
    { "type": "SelectItem",
      "expression": { "type": "ColumnRef", "table": "u", "column": "name",
                      "location": { "line": 1, "column": 8, "offset": 7, "length": 6 } },
      "alias": null }
  ],
  "from": { "type": "Table", "name": "users", "alias": "u" },
  "joins": [],
  "where": {
    "type": "BinaryExpression", "operator": "Greater", "symbol": ">",
    "left":  { "type": "ColumnRef", "table": "u", "column": "age" },
    "right": { "type": "Literal", "literalType": "Integer", "value": 20 }
  },
  "groupBy": [], "orderBy": [], "limit": null
}
```

## Error messages

Errors name what was expected, what was found, and where:

```bash
$ ./build/cli/qpe --sql "SELECT FROM users;"
```

```
Parse error at line 1, column 8:
Expected an expression, but found keyword FROM.
  SELECT FROM users;
         ^^^^
hint: The select list cannot be empty. Name a column, or use '*'.
```

## Query Representation Pipeline

A query passes through four representations, each doing one job:

```
SQL           the text the user wrote
 ↓ lexer + parser
AST           what was written, structurally — no meaning attached
 ↓ binder
Bound query   every name resolved, every expression typed
 ↓ planner
Relational    the mathematical expression:  π, σ, ⋈, γ, τ
Algebra
 ↓ planner
Logical Plan  the operator tree a system executes and rewrites
```

### What relational algebra is, and why we use it

Relational algebra is a small, closed set of operators over relations (tables).
Closed means every operator takes relations and produces a relation, so they
compose without limit. The six we use:

| Operator | Symbol | Meaning |
|---|---|---|
| Table scan | *R* | read a base relation |
| Selection | σ<sub>p</sub>(R) | keep the rows satisfying *p* |
| Projection | π<sub>c</sub>(R) | keep/compute the columns *c* |
| Join | R ⋈<sub>θ</sub> S | pair rows of *R* and *S* satisfying *θ* |
| Aggregate | γ<sub>keys; aggs</sub>(R) | group and summarize |
| Sort | τ<sub>keys</sub>(R) | order the rows |

**Why bother, when we could rewrite the SQL directly?** Because algebra has
*laws*, and laws let you prove a rewrite is correct instead of hoping it is.
Milestone 4's predicate pushdown is one such law:

> σ<sub>p</sub>(R ⋈ S) ≡ R ⋈ σ<sub>p</sub>(S)  when *p* references only attributes of *S*

That equivalence is why the optimizer is allowed to move a filter below a join.
Without the algebra you have a pile of special cases; with it you have a theorem
and a precondition to check.

Two of our operators — Sort (τ) and Limit — are *not* part of classical
relational algebra, because classical algebra works on sets, which have no order
and no size limit. SQL works on bags with an optional ordering, so real systems
extend the algebra. The same mismatch is why SQL's projection does not remove
duplicates the way mathematical π does.

### What a logical query plan is

A logical plan is an operator tree that a database actually holds in memory,
manipulates, and eventually hands to an executor. It says **what** to compute,
not **how**: `LogicalJoin` does not say whether the join will be a hash join or a
nested loop — that is a *physical* decision, handled separately by the
physical planner.

### Why we keep algebra and logical plan separate

They look similar, and the difference is worth being precise about:

| | Relational algebra | Logical plan |
|---|---|---|
| What it is | A mathematical *expression* | An operator *tree* a system manipulates |
| Carries | Operator + operands, nothing else | Node IDs, output schema, RelationSet, cost slots |
| When two are equal | When they denote the same relation | When the trees match node for node |
| Its job | To prove a rewrite is sound | To *be* the thing that gets rewritten |

Concretely, the extra machinery on a plan node is what optimization needs:

- **Stable node IDs** let the UI show "*this* filter moved below *that* join"
  rather than one tree disappearing and another appearing.
- **Cached output schema** means a rule can ask "what columns does this subtree
  emit?" in O(1) instead of re-walking it.
- **`RelationSet`** — a bitmask of which base relations a subtree touches — turns
  the pushdown-validity question into one expression:
  `(predicateRelations & ~childRelations) == 0`.
- **Estimate slots** are empty today and filled by the cost model in Milestone 6.

None of that belongs in the algebra, because none of it changes *which relation
the expression denotes*. Keeping them apart keeps the algebra honest and the
plan useful.

### Why the binder sits between them

The binder resolves every name before any plan exists. `u.name` stops being two
strings and becomes `(relation 0, column 1, type STRING)`.

This is the module most student projects skip, and skipping it is why their
optimizers are subtly wrong. Consider:

```sql
SELECT o1.amount FROM orders o1 JOIN orders o2 ON o1.user_id = o2.user_id
```

Both sides are the table `orders`. Any optimizer that decides where a predicate
may go by matching alias *strings* has no reliable way to tell the two sides
apart. With binding, they are relations 0 and 1, and the question becomes a
bitmask test that cannot be got wrong.

### Logical order vs written order

SQL is written `SELECT … FROM … WHERE …`, but it cannot be *evaluated* in that
order — `SELECT` picks columns from rows that `FROM` and `WHERE` have not
produced yet. The logical order is:

```
FROM → JOIN → WHERE → GROUP BY → SELECT → ORDER BY → LIMIT
```

Two consequences follow directly, and both are common interview questions:

- A `SELECT` alias is **not** visible in `WHERE` or `GROUP BY` (they run first),
  but **is** visible in `ORDER BY` (which runs after projection).
- `WHERE` cannot reference an aggregate, because aggregation happens after it.
  That is exactly what `HAVING` is for.

The planner builds the tree in this order, bottom-up.

### Example 1 — filter and projection

```bash
$ ./build/cli/qpe --sql "SELECT name FROM users WHERE age > 20" --algebra --plan --ids
```

```
=== RELATIONAL ALGEBRA ===
π_{users.name}(σ_{(users.age > 20)}(users))

=== LOGICAL PLAN ===
#3 LogicalProject [users.name]
└── #2 LogicalFilter [(users.age > 20)]
    └── #1 LogicalScan [users]
```

### Example 2 — join, with relation sets shown

```bash
$ ./build/cli/qpe --sql "SELECT u.name, o.amount FROM users u \
    JOIN orders o ON u.id = o.user_id WHERE o.amount > 100" --algebra --plan --ids --rels
```

```
=== RELATIONAL ALGEBRA ===
π_{u.name, o.amount}(σ_{(o.amount > 100)}((users AS u ⋈_{(u.id = o.user_id)} orders AS o)))

=== LOGICAL PLAN ===
#5 LogicalProject [u.name, o.amount]  rels={R0,R1}
└── #4 LogicalFilter [(o.amount > 100)]  rels={R0,R1}
    └── #3 LogicalJoin [INNER, (u.id = o.user_id)]  rels={R0,R1}
        ├── #1 LogicalScan [users AS u]  rels={R0}
        └── #2 LogicalScan [orders AS o]  rels={R1}
```

Note the filter sits **above** the join even though its predicate references only
`orders` (R1). That is deliberate: the planner emits the naive, semantically
literal plan, and the optimizer (next section) is what moves it. Keeping the two
apart means the naive plan is always available as the correct baseline every
rewrite must preserve.

### Semantic errors

The binder rejects what the parser cannot see:

```bash
$ ./build/cli/qpe --sql "SELECT id FROM users JOIN orders ON users.id = orders.user_id"
```

```
Binding error at line 1, column 8:
Ambiguous column reference 'id'.
  SELECT id FROM users JOIN orders ON users.id = orders.user_id
         ^^
hint: It could mean users.id or orders.id. Qualify it explicitly.
```

It also catches unknown columns and tables, unknown aliases, duplicate aliases,
type errors (`name + 1`), aggregates in `WHERE`, and the classic "column must
appear in the GROUP BY clause".

## Predicate Pushdown

### The idea

A filter that sits above a join makes the join process rows it will later throw
away. If the filter only looks at one input, it can be applied to that input
*before* the join, and the join does less work. That is predicate pushdown, and
it is usually the single most valuable rewrite an optimizer makes.

### Why it is correct

An inner join is a filtered cross product: R ⋈<sub>θ</sub> S = σ<sub>θ</sub>(R × S).
Selections over a product commute freely, which gives three laws:

| Law | Used when |
|---|---|
| σ<sub>p</sub>(R ⋈<sub>θ</sub> S) ≡ σ<sub>p</sub>(R) ⋈<sub>θ</sub> S | *p* uses only columns of R |
| σ<sub>p</sub>(R ⋈<sub>θ</sub> S) ≡ R ⋈<sub>θ∧p</sub> S | *p* uses columns of both |
| R ⋈<sub>θ∧p</sub> S ≡ σ<sub>p</sub>(R) ⋈<sub>θ</sub> S | *p* is in the ON clause but uses only R |

Before any of these apply, predicates are **split into conjuncts** on AND, since
σ<sub>p∧q</sub>(R) ≡ σ<sub>p</sub>(σ<sub>q</sub>(R)). `u.age > 30 AND o.amount > 100`
as a whole needs both inputs; split, each half goes to its own side. **OR is never
split** — `u.age > 30 OR o.amount > 100` is not equivalent to either half.

### How the rule decides

One top-down pass carries a list of *pending* conjuncts. Every Filter it meets is
dissolved into that list; every other operator decides, per conjunct, whether it
may pass:

| Operator | Passes a conjunct when… | Why |
|---|---|---|
| Inner join | it uses only one input (→ that input); uses both (→ join condition) | the three laws above |
| Project | every column it uses exists below the projection | projection never changes which rows exist |
| Sort | always | removing rows doesn't change the order of the rest |
| Aggregate | it uses **only grouping-key columns**, and there **is** a GROUP BY | filtering whole groups before or after grouping is the same; filtering by anything else changes the aggregated values |
| Limit | never | filtering first changes *which* rows the limit keeps |

Each move is guarded twice: the conjunct's `RelationSet` must be a subset of the
child's, **and** the conjunct must be computable from the child's output schema,
matched by `(relation, column index)` — never by name, which is ambiguous in a
self-join.

Two cases are deliberately conservative:

- **No GROUP BY.** `SELECT COUNT(*) FROM orders` returns one row even over an
  empty table. Pushing any filter — even a constant — below it could turn that
  one row into zero.
- **Unknown functions.** With no function catalog, the rule cannot know whether
  `f(x)` is deterministic, so it is not moved across a join, where it would be
  evaluated a different number of times.

### Example — five predicates, four destinations

```bash
./build/cli/qpe --optimize --sql "SELECT u.name FROM users u
  JOIN orders o ON u.id = o.user_id AND o.status = 'paid'
  JOIN accounts a ON a.id = u.id
  WHERE u.age > 30 AND a.balance > 10
    AND (u.city = 'A' OR o.amount > 5) AND u.age < o.amount"
```

```
=== ORIGINAL PLAN ===
#7 LogicalProject [u.name]
└── #6 LogicalFilter [((((u.age > 30) AND (a.balance > 10)) AND ((u.city = 'A') OR (o.amount > 5))) AND (u.age < o.amount))]
    └── #5 LogicalJoin [INNER, (a.id = u.id)]
        ├── #3 LogicalJoin [INNER, ((u.id = o.user_id) AND (o.status = 'paid'))]
        │   ├── #1 LogicalScan [users AS u]
        │   └── #2 LogicalScan [orders AS o]
        └── #4 LogicalScan [accounts AS a]

=== OPTIMIZED PLAN ===
#7 LogicalProject [u.name]
└── #5 LogicalJoin [INNER, (a.id = u.id)]
    ├── #3 LogicalJoin [INNER, (((u.id = o.user_id) AND ((u.city = 'A') OR (o.amount > 5))) AND (u.age < o.amount))]
    │   ├── #10 LogicalProject [u.id, u.name, u.age, u.city]
    │   │   └── #6 LogicalFilter [(u.age > 30)]
    │   │       └── #1 LogicalScan [users AS u]
    │   └── #11 LogicalProject [o.user_id, o.amount]
    │       └── #8 LogicalFilter [(o.status = 'paid')]
    │           └── #2 LogicalScan [orders AS o]
    └── #12 LogicalProject [a.id]
        └── #9 LogicalFilter [(a.balance > 10)]
            └── #4 LogicalScan [accounts AS a]
```

(The `LogicalProject` nodes above the filters come from projection pruning, the
second rule — see the next section.)

- `u.age > 30` went below **both** joins to `users`, keeping node ID #6.
- `a.balance > 10` went to `accounts`, in a new filter #9.
- `o.status = 'paid'` came **out of the ON clause** to `orders` (filter #8).
- The OR and `u.age < o.amount` each need `u` and `o`, so they stopped at the
  lowest join where both exist (#3) and became part of its condition. Note the
  OR passed *below* join #5 first — #5's left input covers both relations.

Each move comes with a generated explanation (abridged):

```
[Pushed] (u.age > 30)
  why: Predicate `(u.age > 30)` uses only columns of `users AS u`. An inner join is
       a filtered cross product, so a predicate on one input can be applied to that
       input before joining without changing the result (σ_p(R ⋈ S) ≡ R ⋈ σ_p(S));
       it moved below joins #5 and #3. Filtering earlier means fewer rows flow into
       the join.

[MergedIntoJoin] ((u.city = 'A') OR (o.amount > 5))
  why: Predicate … uses columns of `users AS u` and `orders AS o`, so neither input
       of join #3 can evaluate it alone … (It first moved below join #5, one of
       whose inputs contains all of those relations.) Because the join is INNER, a
       filter directly above it is equivalent to an extra join condition
       (σ_p(R ⋈_θ S) ≡ R ⋈_{θ∧p} S).
```

These sentences are assembled from structural facts — the relations the
predicate uses, the operators it crossed, and the law that justifies each
crossing — not written per query.

### Node identity

A filter that moves **keeps its node ID** (#6 above), so a UI can animate it
sliding down rather than one tree vanishing and another appearing. When a filter
splits, its first piece keeps the ID and the others get fresh IDs from the plan's
allocator (#8, #9). No ID is ever reused for a different node.

### Outer joins: the extension point

Only INNER joins are optimized today. The rule never branches on join type
itself; it asks a small policy table, `pushdownPolicyFor(JoinType)`, which
returns all-false for every outer join — so an outer join is left exactly as
written, which is always correct. Supporting LEFT JOIN later means filling in its
row of that table, not restructuring the rule.

### How we know it is correct

- **Structural tests** for every case: each side of a join, conjunct splitting,
  OR spanning both sides, ON-clause conjuncts, three-way joins, self-joins,
  stacked filters, filters above projections and sorts, and every barrier.
- **Differential test.** A seeded generator produces 1,500 random queries
  (1–3 tables including self-joins, random AND/OR/NOT trees, cross-relation
  comparisons, GROUP BY, ORDER BY, LIMIT) and random data. Both plans are
  *executed* by a small test-only evaluator, and the results must match row for
  row. The generator is checked for non-vacuity: hundreds of queries must be
  both rewritten **and** return rows.
- **Invariants** on every plan: validator passes, root schema unchanged, the
  multiset of predicates preserved exactly, and a second optimization changes
  nothing.
- **Mutation testing.** Deliberately planted bugs — pushing below LIMIT, below an
  ungrouped aggregate, splitting an OR, using overlap instead of subset — must
  each make the suite fail. The OR mutant produces a structurally valid plan that
  only execution can expose, which is why the differential test exists.
- **A safety net.** The optimizer validates its own output. If a rule ever
  produced an ill-formed plan, the original is returned instead: a slower plan is
  acceptable, a wrong one is not.

## Projection / Column Pruning

### The idea

A scan reads every column of its table, but a query usually uses two or three.
Every unused column is bytes copied through every operator above. Column pruning
inserts a projection that drops them as early as it is safe to do so.

### Required-column analysis

The rule cannot simply keep the SELECT list. A column must survive if *anything*
above needs it, so the analysis walks the plan top-down and accumulates a
requirement set, where each column also records why it is needed:

| Operator | What its child must provide |
|---|---|
| Project | the columns its projection list reads (it defines its own output) |
| Filter | its parent's requirement **+** the predicate's columns |
| Join | its parent's requirement **+** the condition's columns, then split by relation |
| Aggregate | the grouping keys' columns **+** the aggregate arguments' columns |
| Sort | its parent's requirement **+** the sort keys' columns |
| Limit | its parent's requirement (it evaluates nothing) |
| Scan | — leaf |

Columns are tracked as `(relation, column index)`, never by name — in
`orders o1 JOIN orders o2` both sides have `amount`, and only the relation ID
distinguishes them. At a join the requirement is split by relation, because a
column of `orders` can only come from the side containing `orders`.

Project and Aggregate deliberately do **not** pass their parent's requirement
down: they define their own output, so anything above them is satisfied by their
own expression lists.

### Where the projection goes, and why not right above the scan

A narrowing projection is inserted at the **top of each single-relation subtree**
— above any filters, not between a filter and its scan.

That placement is a correctness requirement, not a preference. Putting it
directly above the scan creates a loop between the two rules:

```
pruning inserts:   Filter [u.age > 20]            pushdown then pushes the
                   └── Project [u.id,u.name,u.age] filter below the Project…
                       └── Scan users

next pass:         Project [u.id,u.name,u.age]     …and pruning inserts another
                   └── Filter [u.age > 20]         Project above the scan.
                       └── Project […]             Forever.
                           └── Scan users
```

Each rule looks correct alone; together they grow the plan without bound. The
20-pass cap would stop the hang but leave a bloated plan. Inserting above the
filter chain means no filter is ever directly above an inserted projection, so
the rules cannot oscillate, and the second pass finds a projection already
carrying exactly the required columns and leaves it alone. The rule is idempotent
by construction.

**The honest cost.** For a query over a single relation the subtree root *is* the
final projection, so nothing is inserted:

```
SELECT name FROM users WHERE age > 20     →  plan unchanged
```

That is defensible — the final projection already narrows the output, so a second
one below it would not change what any operator emits — but the Filter does still
see all seven columns. A physical scan with a column list (a later milestone)
is the proper fix.

The rule also never edits an existing projection list. It only inserts. That is
what guarantees the plan's output schema is unchanged, which is the invariant
every pruning test checks.

### Example

```bash
./build/cli/qpe --optimize --sql "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id"
```

```
=== OPTIMIZED PLAN ===
#4 LogicalProject [u.name]
└── #3 LogicalJoin [INNER, (u.id = o.user_id)]
    ├── #5 LogicalProject [u.id, u.name]
    │   └── #1 LogicalScan [users AS u]
    └── #6 LogicalProject [o.user_id]
        └── #2 LogicalScan [orders AS o]
```

`u.id` and `o.user_id` survive although the query selects neither — the join
condition needs them. `users` drops 5 of 7 columns, `orders` 4 of 5. The event
explains itself from the requirement set:

```
Only 2 of LogicalScan #1's 7 columns are used anywhere above it: `u.id` (the join
condition of LogicalJoin #3) and `u.name` (the projection list of LogicalProject
#4). A projection is inserted to drop the other 5, so narrower tuples flow into
LogicalJoin #3. Row count is unaffected: under SQL's bag semantics a projection
changes tuple width, not cardinality.
```

### Rule ordering

Pushdown runs first, then pruning. Moving filters does not change *which* columns
the plan needs — the requirement is a union over all ancestors, so a predicate's
columns are required wherever the predicate sits — but it does change where they
are needed, and running pushdown on the simpler tree keeps pushdown simple. The
driver then runs both rules again; the second pass changes nothing, which is how
the optimizer knows it has converged.

One nice interaction: because pruning runs *after* pushdown, a column used only
by a filter that has moved down to a scan does not have to survive that filter.
In `SELECT u.name … WHERE u.age > 20`, the inserted projection keeps `u.id` and
`u.name` but not `u.age` — the filter below it has already consumed `age`.

### Why optimizer correctness matters more than optimizer cleverness

A planner that produces a slow plan costs time. A planner that produces a wrong
plan returns wrong answers, silently, and no amount of downstream testing finds
it. So every rule here is conservative by default, every transformation is
justified by a named algebraic law, and the optimizer validates its own output
before returning it — falling back to the unoptimized plan if a rule ever
produces something ill-formed.

## Join Order Optimization

### Why join order is the optimization that matters

Pushdown and pruning make each operator cheaper. Join ordering changes *how much
data exists* at each step, and that is a different order of magnitude.

A join is the only operator here whose output can be much larger than its input.
Take three relations and a chain of predicates:

```
users (1,000 rows) ── u.id = o.user_id ── orders (50,000) ── o.product_id = p.id ── products (200)
```

Every valid order returns the same rows. They do not cost the same:

| Order | First intermediate | Second intermediate |
|---|---|---|
| `(users ⋈ orders) ⋈ products` | 50,000 | 50,000 |
| `(orders ⋈ products) ⋈ users` | 50,000 | 50,000 |
| `users × products` then `⋈ orders` | **200,000** (Cartesian) | 50,000 |

The third order has no predicate between `users` and `products`, so it must form
a Cartesian product — 200,000 rows materialized to answer a 50,000-row query.
Nothing is *wrong* with it; it is simply much worse. And with six or seven
relations the spread between the best and worst order is routinely several
orders of magnitude. This is why every real database plans join order rather
than executing the order the user typed.

The user's written order is an accident of how they phrased the query.
Relational algebra gives us the licence to change it: for inner joins, `⋈` is
**commutative** (`R ⋈ S ≡ S ⋈ R`) and **associative**
(`(R ⋈ S) ⋈ T ≡ R ⋈ (S ⋈ T)`), so any parenthesization over any permutation of
the relations produces the same bag of rows — provided every predicate ends up
somewhere it can still be evaluated. That proviso is the whole engineering
problem.

> Those two laws are exactly what outer joins lack. `LEFT JOIN` is neither
> commutative nor freely associative, which is why this milestone reorders
> **inner joins only** — see *Limitations* below.

### Step 1 — the join graph

Before enumerating anything we stop looking at a tree and start looking at a
**graph**. Nodes are relations; an edge exists between two relations when some
conjunct references both of them.

```
qpe --sql "SELECT u.name, o.amount, p.name, a.balance
           FROM accounts a
           JOIN products p ON p.price = a.balance
           JOIN users    u ON u.id = a.id
           JOIN orders   o ON o.user_id = u.id AND o.product_id = p.id" --joins

Relations:
  R0  accounts AS a
  R1  products AS p
  R2  users AS u
  R3  orders AS o
Join edges:
  a <-> p   (p.price = a.balance)
  a <-> u   (u.id = a.id)
  p <-> o   (o.product_id = p.id)
  u <-> o   (o.user_id = u.id)
```

```
        a ──── p
        │      │            a 4-cycle: every relation has two neighbours,
        │      │            and a—o / p—u are NOT joinable directly
        u ──── o
```

The graph is what tells us which orders are sensible. `{a} ⋈ {o}` has no edge, so
it would be a Cartesian product, and the enumerator declines to build it unless
there is no alternative.

Three things about how the graph is built are deliberate:

* **Extraction never mutates the plan.** `extractJoinRegion` walks down through a
  maximal run of inner joins and *clones* what it finds. The original plan is
  still intact if we decide to keep it, which matters because "don't optimize" is
  always a legal answer.
* **A region leaf is a whole subtree, not a scan.** By the time reordering runs,
  pushdown has already put filters under the joins and pruning has inserted
  projections. A leaf is therefore `Project(Filter(Scan))`, carried into the new
  tree as one unit, so reordering never loses the earlier rules' work.
* **Relations are identified by `RelationId`, never by table name.** A self-join
  (`FROM users a JOIN users b …`) is two relations with the same table name and
  different ids. Matching on strings would fuse them and produce a silently wrong
  plan; the whole layer uses `RelationSet`, a 64-bit bitmask over relation ids.

A conjunct sitting in an `ON` clause that references fewer than two relations
(`ON u.age > 30`) cannot be carried by any join in a rebuilt tree — it connects
nothing. Those are collected as **residual conditions** and re-applied in a
filter above the region, so no predicate is ever dropped. (Normally pushdown has
already moved such a conjunct down before reordering runs; the residual path is
the safety net, and it is tested directly.)

### Step 2 — the search space, and why we do not enumerate trees

The naive framing is "try every join tree". For *n* relations the number of
distinct bushy trees is

```
(2(n-1))!  /  (n-1)!        =  n=4: 120,  n=6: 30,240,  n=8: 17,297,280
```

Enumerating trees is hopeless and also wasteful, because it re-solves the same
sub-problems over and over. The key observation — **optimal substructure** — is:

> If the best plan for `{a, p, u, o}` joins `{a, p}` with `{u, o}`, then the
> `{a, p}` side of it must be the best plan for `{a, p}`.

If it were not, swapping in the better `{a, p}` plan would produce a better plan
for the whole set, contradicting optimality. So we never need to remember more
than **one plan per subset of relations**, and there are only 2ⁿ subsets.

That is the classic Selinger dynamic program. Our implementation is **DPsub**:
iterate over subsets in increasing size, and for each subset try every way of
splitting it in two.

```
best[S] = the cheapest plan producing exactly the relations in S

best[{r}]  = the leaf subtree for r                                    (base case)
best[S]    = min over all splits S = L ⊎ R, L,R ≠ ∅, of
                 Join( best[L], best[R], conditions connecting L and R )
```

Because subsets are visited in increasing size, `best[L]` and `best[R]` are
already solved when `best[S]` is computed — no recursion, no memo table to
check, just a bottom-up loop. This is the duplicate-work elimination: the plan
for `{u, o}` is computed **once** and reused by every larger subset containing
it.

Enumerating the subsets of a subset uses the standard bitmask trick:

```cpp
for (uint32_t left = (s - 1) & s; left != 0; left = (left - 1) & s) {
    const uint32_t right = s & ~left;
```

`(left - 1) & s` walks the submasks of `s` in decreasing order, touching each
exactly once. Each split appears twice, as `(L, R)` and `(R, L)`; since inner
join is commutative those give mirror-image trees, so we keep only the half
where `L` contains the lowest-numbered relation of `s`:

```cpp
const uint32_t lowestBit = s & (~s + 1);
if ((left & lowestBit) == 0) continue;   // mirror image; already seen
```

### Step 3 — tree shapes

The split `S = L ⊎ R` is *arbitrary*, and that single choice determines which
shapes the search can reach.

```
  left-deep              right-deep                bushy
       ⋈                      ⋈                      ⋈
      / \                    / \                    /  \
     ⋈   d                  a   ⋈                  ⋈    ⋈
    / \                        / \                 / \  / \
   ⋈   c                      b   ⋈               a   b c  d
  / \                            / \
 a   b                          c   d
```

| Shape | Constraint on splits | Why it exists |
|---|---|---|
| Left-deep | right side is always a single relation | Every intermediate result feeds directly into the next join; only one relation is ever "in flight". Classic Selinger restricted to these. |
| Right-deep | left side is always a single relation | Useful for hash joins where you want several build sides in memory at once. |
| Bushy | no constraint | Two independent sub-joins can each be small even when every left-deep prefix is large. |

We allow **bushy** plans — `L` and `R` are any non-empty split — because on the
4-cycle above the bushy plan genuinely wins, and restricting to left-deep would
make the optimizer unable to express the right answer. The cost of generality is
the `O(3ⁿ)` split count below rather than `O(n · 2ⁿ)`.

### Complexity

| Quantity | Count | For n = 10 |
|---|---|---|
| Subsets in the DP table | 2ⁿ | 1,024 |
| `(subset, split)` pairs examined | 3ⁿ / 2 (mirrors skipped) | ~29,500 |
| Plans retained | 2ⁿ | 1,024 |

The `3ⁿ` comes from a neat counting argument: summing `2^|S|` over all subsets
`S` assigns each relation independently to *left*, *right*, or *outside*, which
is 3 choices each. Halving accounts for the mirror-split skip.

`3ⁿ` is exponential, so the enumerator takes a **relation cap** (default 12,
matching PostgreSQL's `geqo_threshold`). Above it, enumeration is skipped, the
written order is kept, and a `Blocked` event says so with the reason. Refusing
to optimize is always correct; burning unbounded time is not. Genetic or greedy
search for large join graphs is future work, and the cap is a constructor
option, not a hardcoded table count.

### Step 4 — choosing among candidates, honestly

Cost estimation is **not** part of the enumerator. `JoinEnumerator` holds a
`const CostEstimator&` and asks it to price each candidate:

```cpp
class CostEstimator {
    virtual bool providesRealCosts() const = 0;
    virtual PlanEstimates estimateScan(const PlanNode&) const = 0;
    virtual PlanEstimates estimateJoin(const JoinCostInput&,
                                       const PlanEstimates& left,
                                       const PlanEstimates& right) const = 0;
    // …
};
```

`PlanEstimates`' fields are all `std::optional`, so "I don't know" is a
representable answer rather than a fabricated number. Two implementations ship
today:

* `UnavailableCostEstimator` — returns nothing at all. The enumerator still runs
  and still avoids Cartesian products; selection falls through to the structural
  tie-breakers.
* `NominalCostEstimator` — **a clearly-labelled placeholder.** It assumes 1,000
  rows per relation and fixed selectivities. Its output is reported as *nominal
  units*, never as rows or milliseconds.

Milestone 6 replaces the placeholder with real cardinality estimation behind the
same interface; nothing in `JoinEnumerator` or `JoinReordering` changes.

**No performance claim is made in this milestone.** Every `JoinReordered` event
produced with the placeholder estimator says so in its own explanation:

> *"That estimator is a PLACEHOLDER: its numbers are nominal units, not
> cardinalities or costs, so this choice reflects join-graph structure
> (constrained pairs first, Cartesian products last) rather than measured or
> estimated work. Milestone 6 supplies the real cardinality and cost model; no
> cost saving is claimed here."*

The same honesty flag appears in the JSON (`"costEstimatesAreReal": false`) and
at the bottom of the `--joins` trace.

#### Tie-breaking is a total order

Two candidates with equal cost must not be resolved by iteration order, or the
same query would plan differently between builds. `isBetter` applies five
criteria in sequence:

1. **Fewer Cartesian products.** Structural, cost-independent, always decisive.
2. **Lower estimated total cost** — only when the estimator supplied it for both.
3. **Lower estimated cardinality** — likewise.
4. **Fewer relations on the right input**, i.e. prefer left-deep. With no cost
   information this is what decides, and it picks the conventional shape.
5. **Lexicographically smaller plan signature.** A total order, so ties are
   impossible.

The DP table is a `std::map` (ordered), subsets are visited in a defined order,
and the signature comparison closes the last gap: the enumeration trace, the
selected plan, and every node ID are byte-for-byte reproducible across runs.

### Step 5 — rebuilding, and not rebuilding

If the chosen order has the same **signature** as the order that was written, the
subtree is returned untouched — no node IDs churn, and the next optimizer pass
reports no change, which is how the fixpoint loop terminates. The signature is
deliberately id-independent (relation sets plus sorted condition text), so
"same shape, different node numbering" counts as unchanged.

When the order does change, the rebuilt joins **reuse the original joins' node
IDs**, assigned post-order. The UI can then animate a reordering as the same
operators moving rather than as a wholesale replacement.

The result is validated before it is returned: every column referenced must be
computable from its input, node IDs must be unique, and cached relation sets
must match the subtree. If validation fails, the optimizer returns the original
plan and records why. A slow plan is a performance bug; a wrong plan is a
correctness bug, and only one of those is acceptable.

### Interaction with the other rules

The driver runs `PredicatePushdown → ProjectionPruning → JoinOrderOptimization`,
then repeats to a fixpoint (capped at 20 passes).

Pushdown first, for a concrete reason: pushdown works on the tree as written, and
a conjunct that belongs to one relation is easier to recognize and place before
the joins move. Once it has run, filters sit at the leaves and travel with their
relation, so reordering cannot separate a predicate from its input. Pruning next,
so the projections it inserts are likewise carried along as part of each leaf.
Reordering last, on a tree where every predicate is already as low as it can go.

Reordering does not re-run pushdown or pruning itself. It does not need to:
regrouping the joins can reveal new opportunities, and the driver's next pass
picks them up. Convergence is guaranteed because reordering only rewrites when
the signature changes, and the chosen signature is the DP optimum for that
region — so the second pass over the same region selects the same order and
reports no change.

Because events are recorded in the order the rules ran, an early event's
explanation names the parent a node had *at that moment*. If reordering later
moves that parent, the explanation still describes a real transformation, but
the node numbers in it are best read against the event timeline rather than
against the final plan. Node IDs are stable, so the two are always reconcilable.

### Worked example — the 4-cycle, where bushy wins

The join graph shown earlier, written left-deep by the user:

```
=== ORIGINAL PLAN ===
#8 LogicalProject [u.name, o.amount, p.name, a.balance]
└── #7 LogicalJoin [INNER, ((o.user_id = u.id) AND (o.product_id = p.id))]
    ├── #5 LogicalJoin [INNER, (u.id = a.id)]
    │   ├── #3 LogicalJoin [INNER, (p.price = a.balance)]
    │   │   ├── #1 LogicalScan [accounts AS a]
    │   │   └── #2 LogicalScan [products AS p]
    │   └── #4 LogicalScan [users AS u]
    └── #6 LogicalScan [orders AS o]
```

The DP solves the ten subsets of size ≥ 2 bottom-up. Two pairs are refused
outright:

```
  {p} x {u}: no connecting condition, skipped (would be a Cartesian product)
  {a} x {o}: no connecting condition, skipped (would be a Cartesian product)
```

and at the top subset all six surviving splits are priced:

```
  Subset {a, p, u, o}:
    candidate {a, u, o} |><| {p}   on (o.product_id = p.id) AND (p.price = a.balance)   cost=127000
    candidate {a, p, o} |><| {u}   on (u.id = a.id) AND (o.user_id = u.id)              cost=127000
    candidate {a, p, u} |><| {o}   on (o.product_id = p.id) AND (o.user_id = u.id)      cost=127000
    candidate {a, u} |><| {p, o}   on (p.price = a.balance) AND (o.user_id = u.id)      cost= 37000
    candidate {a, p} |><| {u, o}   on (o.product_id = p.id) AND (u.id = a.id)           cost= 37000
    candidate {a} |><| {p, u, o}   on (u.id = a.id) AND (p.price = a.balance)           cost=127000
```

Every **left-deep** split — the four that put three relations on one side — is
priced above the two **bushy** splits, because a left-deep plan must carry a
three-relation intermediate while a bushy plan joins two small pairs. The two
bushy candidates tie at 37,000 nominal units and criterion 5 (signature) settles
it deterministically:

```
=== OPTIMIZED PLAN ===
#8 LogicalProject [u.name, o.amount, p.name, a.balance]
└── #3 LogicalJoin [INNER, ((o.product_id = p.id) AND (u.id = a.id))]
    ├── #7 LogicalJoin [INNER, (p.price = a.balance)]
    │   ├── #9 LogicalProject [a.id, a.balance]
    │   │   └── #1 LogicalScan [accounts AS a]
    │   └── #2 LogicalScan [products AS p]
    └── #5 LogicalJoin [INNER, (o.user_id = u.id)]
        ├── #10 LogicalProject [u.id, u.name]
        │   └── #4 LogicalScan [users AS u]
        └── #11 LogicalProject [o.user_id, o.amount, o.product_id]
            └── #6 LogicalScan [orders AS o]
```

Note what is preserved: all four conjuncts are still there (two migrated to the
top join, which is the only place that can evaluate them once the pairs are
formed), the projections pruning inserted travelled with their relations, and
node IDs #3/#5/#7 were reused rather than reissued.

A second example, where reordering *removes* a Cartesian product the written
order forced:

```
qpe --sql "SELECT u.name, p.name, o.amount
           FROM users u JOIN products p ON u.age > 30
           JOIN orders o ON o.user_id = u.id AND o.product_id = p.id" --joins

  {u} x {p}: no connecting condition, skipped (would be a Cartesian product)
  …
  JoinOrderOptimization [JoinReordered]
    Before: join order ((u JOIN p) JOIN o)
    After:  join order ((u JOIN o) JOIN p)
```

The written order joins `u` and `p` first with nothing connecting them — a
Cartesian product — because the only conjunct in that `ON` clause, `u.age > 30`,
touches one relation. Pushdown has already turned that conjunct into a filter on
`users`, and the DP then finds an order with no Cartesian product at all.

### How we know it is correct

* **Structural unit tests** — 56 across `JoinGraph`, `JoinEnumerator`,
  `JoinReordering` and `CostEstimator`: 2/3/4-relation graphs, self-joins and
  aliases, multiple predicates per join, disconnected graphs, condition
  preservation, subset-by-subset DP bookkeeping, determinism, the relation cap,
  residual conditions, and no-change detection.
* **Differential execution testing** — 1,500 random queries per run are executed
  by a test-only reference evaluator against both the original and the optimized
  plan. Results are compared as **multisets**, since reordering legitimately
  permutes row order. The last run: *390 queries with joins reordered, 157 of
  them returning a non-empty result*, all matching.
* **Predicate preservation** — checked as a multiset of rendered conjuncts
  before and after, at the plan level, not by string comparison of the tree.
* **Mutation testing** — eleven deliberate bugs planted in the join-order code
  (drop a `connects` exclusion, invert the Cartesian-product preference, skip the
  wrong half of each mirror split, allow gratuitous cross products, treat a
  single-relation conjunct as an edge, never count cross products, never rewrite,
  drop residual conditions, skip 2-relation subsets, remove the signature
  tie-break). All eleven are caught by the suite. One of them — *treat a
  single-relation conjunct as an edge* — **survived** the first run and exposed a
  genuine gap: the residual-condition path had no direct test. Adding
  `JoinReordering.SingleRelationConjunctInAJoinConditionIsNotLost` closed it.
* **Sanitizers and Valgrind** — 387/387 under ASan + UBSan; Valgrind reports 0
  errors and 0 leaks on the four-relation `--joins --json` path.

### Limitations, stated plainly

| Limitation | Why, and what would fix it |
|---|---|
| Costs are nominal placeholders | Milestone 6 supplies real cardinality estimation behind the existing `CostEstimator` interface. **No speedup is claimed today.** |
| Inner joins only | `LEFT/RIGHT/FULL JOIN` are neither commutative nor freely associative. Reordering them needs conflict/eligibility machinery (`JoinPushdownPolicy` is the hook); a region containing one is simply not extracted. |
| Relation cap of 12 | `3ⁿ` splits. Beyond the cap the written order is kept and a `Blocked` event explains why. A greedy or genetic search is future work. |
| No "interesting orders" | Real optimizers keep several plans per subset when one is sorted usefully. We keep one, which is optimal only under the assumption that cost is order-independent — true for our logical plans, not for physical ones with merge joins. Physical planning is future work. |
| Subqueries, semi/anti joins, outer-join-aware pushdown | Not in the frozen SQL subset. |
| Deep expression nesting is bounded by the C stack | The parser, plan walkers and `BoundExpression` destructor are all recursive. A pathologically deep `AND` chain would overflow the stack, as in any recursive-descent front end without an explicit depth guard (PostgreSQL uses `max_stack_depth`). Adding one is a small, separate change. |

## Statistics

Every number in this milestone is derived from statistics, and the statistics come
from **outside the engine**. That is not a detail of packaging — it is what makes
the cost model auditable. If `rowCount = 100000` lived in the optimizer, then
"why did it choose this plan?" and "what does it believe about my data?" would be
the same unanswerable question.

```json
{
  "tables": {
    "users": {
      "rowCount": 100000,
      "pageCount": 1000,
      "columns": {
        "id":  { "distinctValues": 100000, "nullFraction": 0 },
        "age": { "distinctValues": 73, "nullFraction": 0.01, "min": 18, "max": 90 }
      }
    }
  }
}
```

`qpe --stats` prints what the planner is working from; `--stats-file f.json`
replaces it; `--no-stats` removes it entirely. The same query planned against
different statistics gets different plans, which is the point.

### The three quantities that matter

| Statistic | What it means | What it decides |
|---|---|---|
| **Cardinality** (`rowCount`) | how many rows a table holds | the size of every scan, and so the scale of everything above it |
| **NDV** (`distinctValues`) | how many *distinct* non-null values a column holds | equality selectivity and join cardinality — the two most consequential estimates in the model |
| **Range** (`min`/`max`) | the numeric extent of a column | range selectivity by interpolation |

Plus `nullFraction` (NULLs satisfy no comparison) and `pageCount` (how much I/O a
scan pays).

NDV deserves the emphasis. A column with NDV 2 and a column with NDV 100,000 in a
table of 100,000 rows are the difference between a predicate that keeps half the
table and one that keeps a single row — and between a join that collapses and a
join that explodes. Everything else in the model is arithmetic around it.

### Absent is not zero

Every statistic is a `std::optional`. `nullFraction = 0` means *this column has no
NULLs*; `nullFraction = nullopt` means *nobody told us*. The loader never fills a
missing field with a default, because defaulting is the **estimator's** job and the
estimator has to know it is defaulting in order to say so.

That is what `EstimateConfidence` carries:

| Confidence | Meaning |
|---|---|
| `from statistics` | every input came from the catalog |
| `partially defaulted` | at least one input was missing; a documented default filled in |
| `defaulted` | no usable statistics — the number is a convention, not a measurement |

Combining two estimates takes the *worse* confidence, so it propagates upward. Run
with `--confidence` to see it per node, and `--stats` to see which figures exist.

### When statistics are missing

Missing statistics are the normal state of a table nobody has ANALYZEd, so this is
a supported mode rather than an error. The policy: **use a documented default,
mark the estimate, and never pretend.**

| Missing | Default | Why this value |
|---|---|---|
| `rowCount` | 1,000 rows | has to be *something*; small enough not to dominate, large enough not to look free |
| `pageCount` | `ceil(rows / 100)` | derived, and the breakdown says it was derived |
| NDV, for equality | selectivity 0.005 | PostgreSQL's `DEFAULT_EQ_SEL`. Borrowing a known convention beats inventing an unexplained constant |
| min/max, for a range | selectivity 1/3 | PostgreSQL's `DEFAULT_INEQ_SEL` |
| NDV, elsewhere | 10% of input rows | assumes moderate diversity |
| an unreadable predicate | selectivity 1/3 | **not** 1.0: a predicate we cannot parse still filters something, and assuming otherwise would systematically overestimate every plan containing one |

`qpe --no-stats` plans with nothing at all. It still produces a valid plan, every
estimate is marked `defaulted`, and the plan footer says so.

---

## Selectivity

Selectivity is the fraction of rows a predicate passes: a number in [0, 1].
Everything about cardinality follows from it.

### Equality

```
selectivity(col = value) = (1 - nullFraction) / NDV(col)
```

The reasoning: if a column holds NDV distinct values spread evenly, each value
covers `1/NDV` of the rows. NULLs are excluded first, because in SQL `NULL = x` is
UNKNOWN, which `WHERE` treats as false.

```
users.age = 30   ->  0.99 / 73     = 0.013562
users.id  = 42   ->  1.00 / 100000 = 0.00001
```

`<>` is the complement, `1 - selectivity(=)`. And one special case is not an
estimate at all: a literal outside the column's known `[min, max]` **cannot**
match, so the selectivity is exactly 0.

### Range

```
selectivity(col > v) = (max - v) / (max - min) x (1 - nullFraction)
selectivity(col < v) = (v - min) / (max - min) x (1 - nullFraction)
```

This is linear interpolation under the uniformity assumption — the value `v` cuts
the range at a point, and we take the fraction on the passing side.

```
users.age > 50   ->  (90 - 50) / (90 - 18) x 0.99 = 0.55
users.age > 25   ->  (90 - 25) / (90 - 18) x 0.99 = 0.89375
```

`>=` and `<=` add one NDV step for the boundary value itself. Results are clamped
to [0, 1], so `age > 5` is 0.99 (everything non-NULL) and `age > 200` is 0.

Two degenerate cases are handled explicitly rather than by luck. When
`min == max` the width is zero, so interpolation would divide by zero; the
comparison becomes a yes/no question instead. When the column has no numeric range
at all — a string column, or one with no statistics — the model falls back to the
default and says which default it used.

A comparison written the other way round (`50 < u.age`) is mirrored first.
Without that, half of every predicate shape would silently fall through to the
unknown-predicate default.

### AND, OR, NOT

```
P(A AND B) = P(A) x P(B)
P(A OR  B) = P(A) + P(B) - P(A) x P(B)
P(NOT A)   = 1 - P(A)
```

Both compound rules rest on the **independence assumption**, and it is worth being
clear about how wrong it can be. `city = 'Paris' AND country = 'France'` is
estimated as `(1/500) x (1/200)`, when in reality the second predicate barely
filters anything the first has not already. The model will underestimate correlated
conjunctions badly. Fixing this needs multi-column statistics; PostgreSQL has the
same blind spot without its extended-statistics feature.

The `- P(A) x P(B)` term in OR is not decoration. Without it two predicates of
selectivity 0.6 would sum to 1.2, and a filter would claim to emit more rows than
it read.

### Column to column

```
selectivity(A.x = B.y) = 1 / max(NDV(A.x), NDV(B.y))
```

Taking the **max**, not the min, is what keeps the estimate honest: the more
diverse column bounds how many matches can exist. Using the min would claim more
matches than either column can support.

### The one rule that is easy to get wrong

NDV is **capped by the rows actually flowing in**:

```
effectiveNDV = min(NDV_from_statistics, inputRows)
```

Above `WHERE u.id = 42` there is one row, so `u.id` has one distinct value there,
not 100,000. Feeding an uncapped base-table NDV into a join formula above a
selective filter is one of the classic ways to be wrong by orders of magnitude.

---

## Cardinality Estimation

Selectivity is a statement about a *predicate*. Cardinality is a statement about an
*operator*. Cost is a statement about an *algorithm*. Three questions, three
classes — which is why a join whose order changed has the same cardinality and a
different cost, and you can tell which one a plan choice turned on.

| Operator | Output rows |
|---|---|
| `Scan` | `rowCount` from statistics, else the default |
| `Filter` | `childRows x selectivity(predicate)` |
| `Join` | see below |
| `Project` | `childRows` — a projection changes tuple width, not row count |
| `Sort` | `childRows` — a sort permutes rows |
| `Limit` | `min(childRows, limitCount)` |
| `Aggregate` | distinct groups; exactly **1** with no `GROUP BY` |

Two of those are exact rather than estimated: a projection under SQL's bag
semantics performs no deduplication, and an ungrouped aggregate produces one row by
definition.

Grouped aggregation multiplies the NDVs of its grouping keys, capped at the input
row count — there cannot be more groups than rows. It inherits the independence
problem: `GROUP BY (city, country)` is overestimated for the same reason the
conjunction was.

### Join cardinality

```
|A join B| = |A| x |B| / max(NDV(A.key), NDV(B.key))
```

The derivation: assume every value of the less diverse key also appears in the more
diverse one (the **containment assumption**). Then each row of A finds
`|B| / NDV(B.key)` matches, and there are `|A|` of them. Taking the max of the two
NDVs is what makes the formula symmetric.

Several equality conjuncts multiply their reductions. A non-equality join condition
does not fit the formula at all, so it contributes its ordinary selectivity over the
product instead. A **cross product** is `|A| x |B|` exactly — the only join estimate
in the model that rests on no assumption whatsoever.

Every estimate is floored at **one row**. Not zero: a zero-row estimate propagates
zero cost to everything above it and makes an arbitrarily bad plan look free.
PostgreSQL clamps identically.

#### Where this formula is visibly wrong

Worth stating, because it shows up in this project's own worked example. For

```sql
SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id
WHERE u.age > 25 AND o.amount > 100
```

the model estimates 980,196 output rows. The arithmetic is right:

```
89,375 filtered users x 980,196 filtered orders / max(89375, 80000) = 980,196
```

But the containment assumption cannot see that the filter on `users` removed
*specific* users, so roughly 11% of the surviving orders should have lost their
match. The true answer is nearer 876,000. This is the standard textbook formula
behaving exactly as documented, and correcting it needs correlation information
between a filter and a join key — precisely what the model does not have.

---

## Cost Model

### Cost units

The numbers are **cost units**. Not milliseconds, not I/O operations, not CPU
cycles. They exist only to order plans relative to one another, and comparing them
with another system's cost figures is meaningless. The *ratios* between the
constants are the model; the absolute scale is arbitrary.

Every constant lives in one struct, `CostModelConfig` — there is not a single bare
numeric literal in `cost_model.cpp`. That is not tidiness: the only way to learn
whether a model is *sensitive* to a constant is to change it and re-plan, which is
impossible if `0.0025` is scattered across eleven functions.

```cpp
struct CostModelConfig {
    double seqScanCostPerPage      = 1.0;      double seqScanCostPerRow    = 0.01;
    double rowsPerPage             = 100.0;    double predicateCostPerRow  = 0.0025;
    double projectionCostPerRow    = 0.0025;   double outputCostPerRow     = 0.005;
    double hashBuildCostPerRow     = 0.025;    double hashProbeCostPerRow  = 0.01;
    double nestedLoopComparisonCost= 0.0025;   double sortCostFactor       = 0.01;
    double aggregateCostPerRow     = 0.01;     double aggregateCostPerGroup= 0.01;
};
```

### Startup cost and total cost

Every operator reports both: `startup` is what must be paid before the **first** row
appears, `total` what producing **all** rows costs.

The split is not bookkeeping. It is the difference between a **pipelined** operator
and a **blocking** one:

| | startup | can stop early? |
|---|---|---|
| Scan, Filter, Project, Nested loop join | ~0 | yes |
| Sort, Aggregate | `== total` | no |
| Hash join | the whole build side | partially |

That single distinction is what makes `LIMIT` modellable and what lets a nested
loop join beat a hash join.

### Per-operator formulas

**Sequential scan**

```
total = pages x seqScanCostPerPage + rows x seqScanCostPerRow
```

Two terms because a scan does two things: reads pages (I/O) and hands up tuples
(CPU). Collapsing them into one per-row constant would make a narrow table and a
wide table with the same row count cost the same — and the page count is exactly
that distinction. When `pageCount` is unknown it is derived from rows, and the
breakdown says it was derived.

**Filter**

```
total = childTotal + childRows x predicateCostPerRow x conjunctCount
```

Charged over the rows that **arrive**, not the rows that leave: a filter evaluates
its predicate on everything it reads.

**Projection**

```
total = childTotal + outputRows x projectionCostPerRow
```

**Nested loop join**

```
total = outerTotal
      + outerRows x innerTotal                        <- the term people leave out
      + outerRows x innerRows x nestedLoopComparisonCost
      + outputRows x outputCostPerRow
```

The second term is the whole character of the operator: a nested loop join does not
read its inner input once, it reads it again for **every outer row**. That is why it
is catastrophic for two large inputs and perfectly good when the outer side is one
row. Which side drives the loop is therefore a real decision, and the planner costs
both orientations and keeps the cheaper.

**Hash join**

```
startup = buildTotal + buildRows x hashBuildCostPerRow + probeStartup
total   = startup + probeTotal + probeRows x hashProbeCostPerRow
                  + outputRows x outputCostPerRow
```

The build side is consumed **entirely** before the first output row exists, so all
of its cost is startup cost. The build side is chosen as the **smaller** input,
because its size is what has to fit in memory.

**Sort**

```
total = childTotal + n x log2(n) x sortCostFactor        (0 for n <= 1)
startup = total
```

`n <= 1` is handled explicitly: `log2(1) = 0` is correct but `log2(0) = -inf` would
poison every cost above it.

**Aggregate**

```
total = childTotal + childRows x aggregateCostPerRow + groups x aggregateCostPerGroup
startup = total
```

**Limit** — the interesting one

```
total = childStartup + (childTotal - childStartup) x (outputRows / childRows)
```

A `LIMIT` does **not** mean its child only costs what producing *n* rows costs. What
it means is that a *pipelined* child can stop early, so the fraction of the child's
post-startup work that gets paid is the fraction of rows consumed. A *blocking*
child has `startup == total`, and the formula then charges all of it:

> `LIMIT 10` over a sort of a million rows still sorts a million rows.

That falls out of the startup/total split rather than needing a special case, which
is the nicest thing about tracking the two separately.

---

## Physical Planning

The logical plan says **what** to compute. The physical plan says **how**.

```
Logical Operator
       |
       v
Physical Alternatives        (one per operator; TWO for a join)
       |
       v
Cost Estimation              (the same CostModel that ranked join order)
       |
       v
Selected Operator            (+ an event naming the loser and its cost)
```

| Logical | Physical |
|---|---|
| `LogicalScan` | `PhysicalSeqScan` |
| `LogicalFilter` | `PhysicalFilter` |
| `LogicalProject` | `PhysicalProject` |
| `LogicalJoin` | `PhysicalHashJoin` **or** `PhysicalNestedLoopJoin` |
| `LogicalAggregate` | `PhysicalAggregate` |
| `LogicalSort` | `PhysicalSort` |
| `LogicalLimit` | `PhysicalLimit` |

The one-to-many row is why the two plans cannot be one tree. A hash join and a
nested loop join over the same inputs produce the same rows by entirely different
means at entirely different costs. If the join node carried an algorithm, then
"this plan is equivalent to that one" and "this plan is cheaper than that one"
would be statements about the same field.

### Selection is cost-based, not preferential

Both candidates are built and costed; the cheaper wins. Nothing in the code says
"hash joins are better". The proof is that the same query flips its choice when the
hash constants change, and there is a test that does exactly that.

Tie-breaking is a **total order**: lower total cost, then lower startup cost, then
operator name. The third criterion means an exact tie always resolves the same way
regardless of generation order.

### Why bottom-up is correct here, and where it stops being

The planner recurses bottom-up and commits to the cheapest operator at each node.
That is sound because none of this milestone's operators changes what its parent can
do — a hash join and a nested loop join produce the same rows in the same
(unspecified) order, so the parent's options are unaffected.

It stops being sound the moment **physical properties** matter. A merge join wants
sorted inputs, so a more expensive sorted child could enable a cheaper parent — the
*interesting orders* problem. Greedy bottom-up selection cannot see that; the fix is
to keep the best plan per `(node, required property)` pair rather than per node. We
have no order-sensitive operator, so the simpler algorithm is exactly right today,
and that is the seam where it would change.

### One cost calculation, not two

Join **ordering** (Milestone 5) and operator **selection** (this milestone) are
ranked by the same function. When the enumerator asks what a candidate join costs,
the estimator prices **the cheaper of a hash join and a nested loop join** using the
same `CostModel` the physical planner will use. So the order chosen and the
operators later selected agree by construction, rather than by coincidence.

This mattered: a mutation that made the estimator always quote the hash-join cost
passed the entire test suite, silently breaking exactly this property. There is now
a test for it.

### Cost breakdown

Every node carries its components, so a figure can be checked rather than trusted:

```
PhysicalHashJoin [INNER, (u.id = o.user_id), build on left]
Input rows:
  left  = 89375
  right = 980196
Estimated output rows:
  980196   [from statistics]
  derivation: 89375 x 980196.04 / max(NDV=89375, NDV=80000) = 980196.04
Cost components:
  build input                          2473.44   = cost of the build side, read once (startup)
  hash build                           2234.38   = 89375 rows x 0.025 per row inserted (startup)
  probe input                         27450.49   = cost of the probe side
  hash probes                          9801.96   = 980196 rows x 0.01 per probe
  output tuples                        4900.98   = 980196 rows x 0.005 per row
This operator alone:
  16937.32
Cumulative plan cost:
  46861.24   (startup 4707.81)
Rejected alternatives:
  PhysicalNestedLoopJoin            2.643e+09   estimated total cost 2.643e+09 vs 46861.24
```

`--breakdown` prints this for every node; `--alternatives` shows the rejected
candidates inline.

---

## Worked example, end to end

```sql
SELECT u.name, o.amount
FROM users u JOIN orders o ON u.id = o.user_id
WHERE u.age > 25 AND o.amount > 100;
```

Statistics: `users` 100,000 rows / 1,000 pages; `orders` 1,000,000 rows / 12,500
pages; `users.age` NDV 73 range [18,90] nullFrac 0.01; `orders.amount` NDV 50,000
range [1,5000]; `users.id` NDV 100,000; `orders.user_id` NDV 80,000.

**1. Rule-based rewriting.** Both conjuncts are pushed to their own relation, and
projection pruning inserts narrowing projections. **2. Join order.** Two relations,
so one order — nothing to choose. **3. Cardinalities and costs:**

```
PhysicalProject [u.name, o.amount]                     rows=980196   cost=49311.73  startup=4707.81
└── PhysicalHashJoin [INNER, (u.id = o.user_id), build on left]
                                                       rows=980196   cost=46861.24  startup=4707.81
    ├── PhysicalProject [u.id, u.name]                 rows=89375    cost=2473.44
    │   └── PhysicalFilter [(u.age > 25)]              rows=89375    cost=2250.00
    │       └── PhysicalSeqScan [users AS u]           rows=100000   cost=2000.00
    └── PhysicalProject [o.user_id, o.amount]          rows=980196   cost=27450.49
        └── PhysicalFilter [(o.amount > 100)]          rows=980196   cost=25000.00
            └── PhysicalSeqScan [orders AS o]          rows=1000000  cost=22500.00
```

Every figure above is reproducible from the formulas:

| Step | Arithmetic | Result |
|---|---|---|
| scan `users` | `1000 x 1.0 + 100000 x 0.01` | 2,000 |
| `u.age > 25` selectivity | `(90-25)/(90-18) x 0.99` | 0.89375 |
| filter rows | `100000 x 0.89375` | 89,375 |
| filter cost | `2000 + 100000 x 0.0025` | 2,250 |
| projection cost | `2250 + 89375 x 0.0025` | 2,473.44 |
| scan `orders` | `12500 x 1.0 + 1000000 x 0.01` | 22,500 |
| `o.amount > 100` selectivity | `(5000-100)/(5000-1)` | 0.98020 |
| filter rows | `1000000 x 0.98020` | 980,196 |
| join rows | `89375 x 980196 / max(89375, 80000)` | 980,196 |
| hash startup | `2473.44 + 89375 x 0.025` | 4,707.81 |
| hash total | `4707.81 + 27450.49 + 980196 x 0.01 + 980196 x 0.005` | 46,861.24 |

**4. Physical alternatives.** The nested loop join would cost
**2,643,000,000** — it would re-read 980,196 rows once per outer row. The hash join
costs **46,861**, so it wins:

```
PhysicalOperatorSelection [PhysicalOperatorSelected]
  Before: LogicalJoin #3 over 89375 x 980196 rows
  After:  PhysicalHashJoin, estimated cost 46861.24 for an estimated 980196 output rows
  Reason: Two physical implementations were generated and costed.
          PhysicalHashJoin = 46861.24; PhysicalNestedLoopJoin = 2.643e+09.
          PhysicalHashJoin was selected because it has the lower estimated total cost
          under the current cost model, building the hash table on the left input
          (89375 rows, the smaller of the two). These are ESTIMATES in cost units
          derived from the supplied statistics, not measurements: no execution has
          taken place.
```

### The same query, one predicate changed

```sql
... WHERE u.id = 42
```

`u.id = 42` estimates **one** row. Now the nested loop reads `orders` exactly once —
the same as the hash join — and pays no build cost:

```
PhysicalNestedLoopJoin [INNER, (u.id = o.user_id), outer is left]   rows=12.5  cost=29750.06
  x rejected PhysicalHashJoin  cost=37250.09
```

Same formulas, same statistics, opposite conclusion. That is what makes this a cost
model rather than a preference.

### Real cardinalities change the join order too

On a four-relation query, the estimator under Milestone 5's *placeholder* chose a
bushy plan. With real statistics the top subset is costed like this:

```
  Subset {a, p, u, o}:
    candidate {a, p, u} |><| {o}   est. rows=125       cost= 41030    <- selected
    candidate {a, u} |><| {p, o}   est. rows=125       cost= 57175
    candidate {a, u, o} |><| {p}   est. rows=10        cost= 58438.8
    candidate {a, p} |><| {u, o}   est. rows=85.9375   cost= 58492.3
    candidate {a} |><| {p, u, o}   est. rows=85.9375   cost= 73832.3
    candidate {a, p, o} |><| {u}   est. rows=8.59375   cost=193781
```

Note the candidate estimated at **10** rows is not the winner: producing a smaller
result is not the same as producing it cheaply, and a cost model is what tells the
two apart. Note also the 4.7x spread between the best and worst order — on two
relations there is nothing to choose, and this is where the DP earns its keep.

---

## What this cost model does not do

Deliberately. The goal is a transparent model that demonstrates the principles of
cost-based optimization, not a reproduction of a production planner. It does **not**
model:

| Not modelled | Consequence |
|---|---|
| Buffer pool / cache effects | a page is a page; a hot table costs the same as a cold one |
| Indexes | no index scans, so no index-vs-scan decision and no cheap `LIMIT` path |
| Disk vs memory, sequential vs random I/O | one page constant covers all of it |
| CPU architecture, cache behaviour, branch prediction | per-row constants are flat |
| Parallel execution | no gather nodes, no per-worker costing |
| Network cost | single-node only |
| Memory pressure and hash-table spilling | a hash build is assumed to fit; a real one that spills costs far more |
| Data correlation | the independence assumption, applied everywhere |
| Skew | the uniformity assumption; real distributions are not flat |
| Histograms | one NDV and one range per column, so no per-bucket resolution |
| Predicate correlation | `city = 'Paris' AND country = 'France'` is badly underestimated |
| Adaptive / runtime re-planning | estimates are fixed before execution |
| String ranges | a lexicographic `min`/`max` is refused rather than guessed |
| Interesting orders | one plan per subset, so no merge-join-enabling sort |

Two further points are properties of the estimates themselves rather than of the
model, and Milestone 7 made both of them measurable:

* **Estimates are not measurements.** The planner has still executed nothing. What
  is new is that `EXPLAIN ANALYZE` can now be asked for the actual row counts, so
  an estimation error is visible rather than theoretical — the uniformity
  assumption costs a 5.3x underestimate on a skewed column, and the independence
  assumption a 1.86x overestimate on a long-tailed one. Both numbers come from the
  comparison output, not from a claim.
* **The cost units are still not comparable with PostgreSQL's.** The comparison
  reports *plan shapes* and *cardinalities*, and the `Measurement` type makes
  `ourCost / postgresCost` impossible to write at all. "Our cost is 120,
  PostgreSQL's is 150, therefore ours is better" is not a statement that means
  anything, so the code is arranged so that nobody can accidentally say it.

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
covered on any machine. The 24 live-database tests are a separate, smaller set that check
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
[SECURITY.md](SECURITY.md).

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

## WebAssembly

### Why WASM at all

The alternative is a server that parses SQL. WASM is better here for three reasons:

1. **The analysis is a pure function.** Parse, plan, optimize, estimate — no I/O, no state,
   no database. Pushing it to the client removes a network round trip from every keystroke
   and lets the editor show a plan as the user types.
2. **It is the same code.** A JavaScript reimplementation of the optimizer would be a second
   thing to keep correct, and the two would drift. The module is compiled from
   `core/src/`, the same sources the C++ tests exercise.
3. **It keeps the trust boundary clean.** The analysis half has no credentials and needs
   none; shipping it to the browser makes that structural rather than conventional.

### How the WebAssembly build is wired

```
                      core/src/   (the engine: parser, planner, optimizer, cost model)
                     /                                   \
                    /                                     \
          native build                                 wasm build
     ┌──────────────────────┐                   ┌──────────────────────┐
     │ qpe      (analysis)  │                   │ qpe.wasm             │
     │ qpe-pg   (database)  │                   │   exports:           │
     │ qpe_wasm_api (lib)   │                   │     qpe_analyze_query│
     │   └─ linked into     │                   │     qpe_check_policy │
     │      the test suite  │                   │     qpe_free         │
     └──────────────────────┘                   └──────────┬───────────┘
                                                            │
                                                  ts/src/queryEngine.ts
                                                            │
                                                  web/  (the React interface)
```

One core, two builds. `wasm/qpe_api.cpp` is compiled by **both**: there is no
`engine_wasm.cpp`, no second implementation, and no `#ifdef __EMSCRIPTEN__` in the boundary
source. The native target exists precisely so the C ABI can be tested by the ordinary C++
suite — a boundary that can only be exercised through a browser is a boundary that does not
get tested.

### The serialization boundary

```c
const char* qpe_analyze_query(const char* sql, const char* optionsJson);
void        qpe_free(const char* result);
const char* qpe_check_policy(const char* sql);
const char* qpe_engine_version(void);
int         qpe_contract_version(void);
```

JSON in, JSON out. That is the whole surface.

**Why a C ABI rather than Embind.** Embind can expose C++ classes to JavaScript directly,
and that is the wrong thing here:

* *Lifetime across a language boundary.* An Embind-exposed `PhysicalNode` is a JavaScript
  handle to C++ memory that JavaScript must remember to `.delete()`. Forget one and it
  leaks; use one after deleting its owner and the module traps. A JSON string is copied out
  and the C++ side owns nothing afterwards.
* *Coupling.* An exposed class makes every field name part of the frontend's API. Renaming
  a private member would break a React component. With JSON, the serializers in
  `core/src/json/` are the only contract — and they have been the documented wire format
  since Milestone 2.
* *Toolchain independence.* Embind is Emscripten-specific. A plain C ABI compiles under
  Emscripten, under wasi-sdk, and natively.

**Why one coarse call rather than many fine ones.** Each crossing costs a JS-to-wasm
transition plus copies in and out of linear memory. A fine-grained API — `getTokenCount()`,
`getPlanNode(i)`, `getCost()` — turns a 40-node plan into hundreds of crossings, and forces
the module to keep engine state alive between them, which reintroduces the lifetime problem
above.

One call means one parse, one optimization, one serialization, and **no state between calls
at all**. The module is a pure function from string to string, so it cannot leak, needs no
teardown, and is safe to call concurrently from several workers. A test runs 50 interleaved
analyses and asserts byte-identical output for the same input.

The cost: a caller wanting only the AST still pays to build the physical plan. The
`optionsJson` flags trim the genuinely large parts (`includeTokens`,
`includeEnumerationTrace`), and the honest note is that the fixed cost is small — the
engine plans a query in well under a millisecond and the JSON is tens of kilobytes.

### Building the module

```bash
./scripts/build-wasm.sh              # auto-detect a toolchain
./scripts/build-wasm.sh emscripten   # force Emscripten
./scripts/build-wasm.sh wasi         # force wasi-sdk
```

**Emscripten is the right choice for the browser** and the one to use if available. It
emits a JavaScript loader beside the `.wasm` that handles instantiation, memory growth and
string marshalling, and the result works in every browser with no further glue.

**wasi-sdk** is the fallback: a standalone `wasm32-wasi` module with no JavaScript at all,
which Node instantiates directly and a browser runs with a small shim. It is also proof
that the boundary is a plain C ABI rather than something Emscripten-shaped — the same
`qpe_api.cpp` compiles under both and under the native compiler.

One wrinkle, and it is a decision from Milestone 2 paying off. wasi-sdk ships a `libc++abi`
built **without exception support**, so `__cxa_throw` does not exist to link against.
Architecture Decision 3 says the engine does not use exceptions — and it did not, until
Milestone 7 reached for `std::stoi` in four places and needed `try`/`catch` around it. Those
were the only `try` blocks in `core/`, and they were the entire reason the module would not
link. Replacing them with `strtod`/`strtoll`-based parsing (`core/src/common/parse_number.hpp`)
made the engine exception-free as documented, and the wasm build needs no special case. The
module is compiled `-fno-exceptions`, which turns the standard library's own internal
throws into `abort()` — the right behaviour where a 4 GB allocation failure is not
recoverable anyway.

### TypeScript wrapper

```typescript
import { QueryEngine } from './ts/src/queryEngine.js';

const engine = await QueryEngine.load();
const result = engine.analyzeQuery('SELECT name FROM users WHERE age > 20');

if (result.success) {
  console.log(result.physicalPlan.cost.totalCost);   // typed
  console.log(result.costSummary.confidence);        // 'from statistics' | ...
} else {
  console.log(result.error.type, result.error.line); // narrowed to the failure case
}
```

`ts/src/contract.ts` is the whole interface — hand-written rather than generated, because
generating it would couple the two again in a different direction: a field would appear in
the contract because a member exists, not because the frontend needs it.

`QueryAnalysisResult` is a **discriminated union** on `success`, so the compiler enforces
that the error case is handled. That is the reason the contract is not `any`: the one thing
a frontend must never do is read `result.physicalPlan` without checking whether the analysis
succeeded.

`tsconfig.json` runs `strict` plus `noUncheckedIndexedAccess`. Those flags caught four real
errors in the wrapper on their first run, including a `Uint8Array<ArrayBufferLike>` that
could have been a `SharedArrayBuffer`.

### Smoke test

```bash
make wasm && make wasm-smoke
```

```
51 passed, 0 failed

Worked example result:
  plan root ......... PhysicalProject
  estimated rows .... 980196
  estimated cost .... 49311.73 cost units
  confidence ........ from statistics
  join selected ..... PhysicalHashJoin (build on left)
  alternative ....... PhysicalNestedLoopJoin at 2.64e+09
  module memory ..... 32.0 MiB
```

It checks every stage the contract promises, that pushdown and pruning actually fired, that
the join was chosen by cost with the loser recorded, that estimates carry their provenance,
that errors are structured rather than thrown, and that 300 repeated analyses do not grow
memory.

It found a real bug on its first run: the TypeScript contract flattened
`optimization.summary` onto `optimization`, because I wrote it from memory rather than from
the serializer. That is exactly what a smoke test across a real boundary is for.

### Analysis and execution are separate

| | Analysis | Execution |
|---|---|---|
| Where | Browser, in WASM | Server, in `qpe-pg` |
| Entry point | `analyzeQuery(sql)` | `POST /api/database/...` → `qpe-pg` |
| Needs a database | No | Yes |
| Holds credentials | No | Yes |
| Side effects | None | `EXPLAIN ANALYZE` executes |

The browser WASM module must never own a PostgreSQL connection. It has no sockets, so it
cannot — the design makes the rule unnecessary rather than relying on it. The interface
built in Milestone 8 reaches the database through `server/qpe-server.mjs`, which runs the
policy gate by calling through `qpe-pg` rather than trusting the browser's advisory
check — an endpoint that trusted that check would be trusting its own client.
[SECURITY.md](SECURITY.md) has the full argument.

---

## Developer commands

`make` lists everything. The ones that matter:

```bash
make build         # configure and build the engine, CLIs and tests
make test          # the whole C++ suite (live tests skip if no database)
make verify        # build + tests + credential check, no database needed

make pg-start pg-load      # PostgreSQL without Docker
make db-up db-load         # PostgreSQL with Docker
eval "$(make -s pg-env)"   # export the connection variables

make wasm          # build the .wasm from the same C++ core
make ts-test       # typecheck the wrapper and run the smoke test

make demo          # analysis, then EXPLAIN, then the comparison
make demo-safety   # the read-only gate refusing destructive SQL
make check-secrets # prove no credentials are in the repo or the frontend

make verify-all    # everything, including live-database and WASM checks

make ui            # the React interface in development mode
make api           # the database API (reads PG* from the environment)
make ui-test       # typecheck and run the 124 frontend tests
make e2e           # the browser run (needs the three processes above)
```

## The web interface

A React frontend that runs the C++ engine in the browser as WebAssembly, draws the
plans it produces, and — through a small server-side process — puts them beside
PostgreSQL's.

![The Query Plan Explainer showing a physical plan, with the selected hash join's cost breakdown](docs/screenshots/physical-plan.png)

*The physical plan for the predicate-pushdown sample, with the hash join selected. Every
figure on screen came from the engine running in the browser; the screenshots in
`docs/screenshots/` are captured by the end-to-end run, not mocked up.*

<details>
<summary>More of the interface</summary>

![Original and optimized plans side by side, with the differences marked](docs/screenshots/plan-comparison.png)

*Original beside optimized. Nodes are matched by the identifier the engine assigns, which
survives a rewrite, so `[moved]` is something the two plans say rather than an inference
from where things are drawn.*

![The optimization timeline, listing each rule application with the engine's own explanation](docs/screenshots/optimization-timeline.png)

*The optimization timeline. Every entry is an event the engine emitted, with its own
`reason` string shown verbatim.*

![Our estimates beside PostgreSQL's, with actual row counts from EXPLAIN ANALYZE](docs/screenshots/estimated-vs-actual.png)

*Our estimates beside PostgreSQL's, after EXPLAIN ANALYZE. The two cost figures are
labelled with their own units and never combined; the accuracy column is estimated rows ÷
actual rows, the one quantity both systems measure the same way.*

</details>

### What it shows

Eight views over one analysis, each fed by the engine's own JSON:

| Tab | What it is |
|---|---|
| Overview | Estimated rows and cost, what the optimizer did, and how much of it rests on real statistics |
| AST | The parser's output, rendered structurally — source locations included, collapsed by default |
| Relational algebra | The bound query as π, σ, ⋈, γ, τ, in notation and as a tree |
| Logical plan | The plan before optimization, as an interactive graph |
| Optimized plan | Original beside optimized, with every difference marked |
| Physical plan | The chosen operators, with per-node cost breakdowns and the rejected alternatives |
| Optimization | Every rule application in order, with the engine's own explanation |
| Cost analysis | Per-operator cost, the confidence of each estimate, and why each operator was chosen |
| PostgreSQL | EXPLAIN, EXPLAIN ANALYZE, statistics import, and the side-by-side comparison |

### Running it

Three processes, and the only one that needs a database is the middle one.

```bash
# 1. Build the engine and copy it where the frontend can fetch it
./scripts/build-wasm.sh
./scripts/sync-wasm.sh

# 2. The database API — the only process that holds a credential (optional)
eval "$(./scripts/local-postgres.sh env)"      # or: set -a; . ./.env; set +a
node server/qpe-server.mjs                      # http://127.0.0.1:5174

# 3. The frontend
cd web
npm install
npm run dev                                     # http://127.0.0.1:5173
```

Or `make ui` for the frontend and `make api` for the server.

**The database is optional.** Without step 2, the engine still loads, every query still
parses, plans, optimizes and costs, and seven of the eight tabs work exactly as they
do with a database. The PostgreSQL tab says what is missing and offers to re-check.
That is not a graceful-degradation nicety; it is what the architecture is for.

For a production-style build:

```bash
cd web
npm run build          # type-check, then bundle into web/dist
npm run preview        # serve it on http://127.0.0.1:4173
```

### Architecture

```
  ┌─────────────────────── the browser ───────────────────────┐
  │                                                           │
  │   React + TypeScript                                      │
  │        │                                                  │
  │        ├── QueryEngine (ts/src/queryEngine.ts)            │
  │        │        │                                         │
  │        │        └── qpe.wasm  ← the same core/src as the  │
  │        │             (C ABI)     native build and CLI     │
  │        │                                                  │
  │        └── fetch('/api/...')  ─── no credential, no libpq,│
  │                 │                 no socket, by construction
  └─────────────────┼─────────────────────────────────────────┘
                    │  (Vite proxies /api in dev)
  ┌─────────────────▼───────── the server ────────────────────┐
  │   server/qpe-server.mjs                                   │
  │        │  execFile, argv array, no shell                  │
  │        └── build/cli/qpe-pg --json                        │
  │                 │  read-only gate, session settings,      │
  │                 │  statistics, catalog, comparison        │
  │                 └── libpq ──▶ PostgreSQL                  │
  └───────────────────────────────────────────────────────────┘
```

Three properties of that drawing are the design, not an accident of it:

* **Analysis never leaves the browser.** No query you type is sent anywhere unless you
  press a button on the PostgreSQL tab. The module has no network access of any kind —
  there is no function in `wasm/qpe_api.h` that takes a host, a port or a credential.
* **The frontend has no database configuration.** `web/src/api/database.ts` is the only
  file that calls `fetch`, and every URL in it is relative. There is no base-URL
  setting, so there is no knob a future change could point at a database.
* **There is exactly one read-only gate**, in C++, and the server calls through it.
  A second gate written in TypeScript would be a second gate that could disagree with
  the first, and the disagreement would be found in production.

[`SECURITY.md`](SECURITY.md) has the full argument; [`server/README.md`](server/README.md)
covers the HTTP boundary specifically.

### The plan graph

[React Flow](https://reactflow.dev) draws it and [dagre](https://github.com/dagrejs/dagre)
lays it out. The choice was between that and writing a tree layout plus zoom, pan,
fit-view, selection and edge routing by hand, which would have been a worse version of
something two libraries already do.

Everything in the graph comes from the plan JSON. There is no sample graph anywhere in
the rendering path — if the engine returns a two-node plan, the graph has two nodes,
and the empty state is an empty state rather than a decorative example.

A few details that are deliberate:

* **Rows flow upward.** `rankdir: 'BT'`, leaves at the bottom, so an arrow points the
  way rows actually travel — the way every plan printer in this project and every
  database textbook draws it.
* **Selecting a node outlines its parent and children**, found through the plan's own
  parent and child ids. Two nodes are related because the plan says so, never because
  they happen to be drawn near each other.
* **A defaulted estimate is labelled.** A number derived from a documented default
  looks exactly like one derived from real statistics and means something very
  different, so the node carries a badge and the details panel a coloured tag.
* **An unknown operator keeps its name.** Index scans and merge joins are on the
  roadmap; when one arrives, this build will draw it grey and label it
  `PhysicalIndexScan` rather than crash or quietly mislabel it as something else.

### Original versus optimized

The two plans are matched **by the node identifier the engine assigns**, which survives
a rewrite. For the predicate-pushdown sample the original plan is

```
5 LogicalProject
  4 LogicalFilter
    3 LogicalJoin
      1 LogicalScan(users)
      2 LogicalScan(orders)
```

and the optimized plan is

```
5 LogicalProject
  3 LogicalJoin
    7 LogicalProject      ← new, from column pruning
      4 LogicalFilter     ← the SAME node, now below the join
        1 LogicalScan(users)
    8 LogicalProject      ← new
      6 LogicalFilter     ← new: the conjunct that went to the other side
        2 LogicalScan(orders)
```

Nodes 1, 2, 3, 4 and 5 are the same nodes in both. So "node 4 moved from above the
join to below it" is something the plans *say*. It is not inferred from two nodes being
drawn in similar places, which would be a claim the UI is not entitled to make.

**The limitation, stated rather than hidden.** A predicate that is *split* across both
join inputs appears as one node that moved (4) and one that was added (6), because that
is literally what the two plans contain. It is accurate and it does not convey "this
filter was split in two". The Optimization tab does convey that, through the engine's
own event for the rewrite, which is why the comparison view points at it instead of
reconstructing the sentence itself.

### The optimization timeline

Every entry is an event the engine emitted, in its order, with its `rule`, `outcome`,
`reason`, `before` and `after` strings shown verbatim. The `reason` is composed by the
C++ side from the structural facts of each rewrite — reassembling an explanation in
TypeScript would be a second, worse explanation that could contradict the first.

There are deliberately **no invented stages**. A timeline that began "query parsed →
logical plan generated" would read better and would be describing events the engine
does not emit. What the view shows instead is a header of facts the engine does
report — passes, whether a fixpoint was reached, which rules fired, how many predicates
were blocked — and then the events.

Clicking *Highlight nodes* marks the nodes that event names, in every plan graph. The
button only appears when the event actually names a node; one that highlighted nothing
would be a lie about the data.

### Cost analysis

A horizontal bar chart of per-operator cost, where each bar is the operator's **own**
cost — its cumulative cost minus its children's — so a parent does not look expensive
merely for sitting above expensive children. Beside it, the full table: estimated rows,
own cost, startup cost, cumulative cost and the confidence of each estimate.

What this view does **not** contain, and will not:

* No chart with our cost and PostgreSQL's on one axis. The two scales are unrelated;
  drawing them together would make a meaningless comparison look like a finding.
* No percentage improvement, no speedup, no cost ratio. The `Measurement` type in C++
  makes `ourCost / postgresCost` impossible to write, the serialized form carries no
  such field, and a test greps the rendered output for the words.

The one division the UI performs is estimated rows ÷ actual rows, and only because both
are row counts measured in the same unit by both systems. 1.0 is a perfect estimate;
`0.19x (5.3x under)` is the uniformity assumption failing on a skewed column.

### Sample queries

Ten, each stating what to look for rather than what it will prove:

| Sample | Demonstrates |
|---|---|
| 1. Simple scan | The smallest plan: one scan under one projection |
| 2. Filter on one table | Selectivity from column statistics, and the confidence marker |
| 3. Predicate pushdown across a join | Each filter moving to the table it constrains |
| 4. Projection pruning | Projections inserted below the join so it carries fewer columns |
| 5. Three-table join | The join-order DP with a real decision, and the build-side choice |
| 6. GROUP BY and aggregation | A blocking operator: startup cost equal to total cost |
| 7. ORDER BY with LIMIT | Why a LIMIT above a Sort cannot avoid the sort |
| 8. OR across two columns | A predicate the optimizer reports as Blocked, and the OR selectivity formula |
| 9. Where the estimator is wrong | A skewed column: run EXPLAIN ANALYZE to see the error measured |
| 10. Outside the supported subset | What a clean failure looks like |

None of them claims a result. Pressing Analyze runs the real engine, and if the output
disagrees with the description then the description is what is wrong.

### Testing the frontend

```bash
cd web
npm run typecheck    # tsc --noEmit, strict + noUncheckedIndexedAccess
npm test             # 124 Vitest tests
```

The fixtures the component tests run against are **real engine output**, captured by
`web/src/test/generate-fixtures.mjs` from the same WebAssembly module the browser
loads. Re-run it after a contract change; the diff is the point. A hand-written fixture
would encode what someone believed the engine emits, and would keep the tests green
through the first field rename that broke the app.

Two things are deliberately **not** covered by that suite, because jsdom cannot cover
them honestly: it reports every element as 0x0, so the graph canvas cannot lay anything
out, and React Flow is replaced by a stub that renders the nodes and nothing else
(`web/src/test/reactFlowStub.tsx` explains why at length). Layout, zoom, the real
WebAssembly module instantiating in a browser and the database round trip are covered
by the end-to-end run instead:

```bash
# needs: the module built and synced, the API server running, the preview serving
node web/e2e/browser-check.mjs
```

33 assertions against a real Chromium, a real `qpe.wasm` and a real PostgreSQL. It
earned its place on the first run by finding three defects nothing else had: the
wrapper's WASI stub list was missing two imports, so the module would not instantiate
in a browser at all; the committed `.wasm` predated a schema change, so a sample query
failed to bind; and the header overflowed by 165px at 820px wide.

### Known limitations of the interface

| Limitation | Note |
|---|---|
| The API types are hand-written from the C++ serializers | Same weakness as the analysis contract. A rename surfaces at runtime, not at build time. Generating them is the fix |
| One process per database request | The server spawns `qpe-pg` per call. Fine for a developer tool, not for a deployment — Milestone 9/10 |
| No streaming or pagination of query results | `Run query` returns a whole result set |
| Statistics are imported per request | A long-running server would need invalidation |
| The editor's completion uses the fixture table names | It must work with no server; a mismatch shows up as a binder error with a position |
| No saved queries or history | Deliberately out of scope |
| The graph is pointer-driven | Node selection is keyboard-reachable through the tab strip and details panel, but panning and zooming are not |

## Supported SQL subset

The full grammar is frozen in [`docs/sql-subset.md`](docs/sql-subset.md). In brief:

**Supported:** `SELECT` (including `*`), `FROM` with aliases, `[INNER] JOIN … ON`,
`WHERE`, `GROUP BY`, `ORDER BY … ASC|DESC`, `LIMIT`, qualified column references
(`u.name`), integer/float/string/boolean/`NULL` literals, function calls
including `COUNT(*)`, the comparison operators `= != <> < > <= >=`, arithmetic
`+ - * / %`, logical `AND OR NOT`, parentheses, `--` and `/* */` comments.

**Not supported yet** (each gives a clear error, never a silent misparse):
subqueries, CTEs, outer joins, `HAVING`, `DISTINCT`, set operations, window
functions, `CASE`, `IN`, `BETWEEN`, `LIKE`, `IS NULL`, and any non-`SELECT`
statement.

This is a deliberate subset. A well-defined subset is a design decision, not a
limitation to apologize for.

## Architecture notes

### Why recursive descent *and* Pratt parsing

Statement grammar (`SELECT … FROM … WHERE …`) is a fixed sequence of clauses, so
recursive descent maps one function per grammar production and reads like the
EBNF. Expression grammar has seven precedence levels, which in pure recursive
descent becomes seven near-identical chained functions. Pratt parsing
(precedence climbing) replaces that cascade with a single
`parseExpression(minBindingPower)` loop consulting a binding-power table.

Associativity falls out of the binding powers: a left-associative operator uses
`(bp, bp+1)`, so in `a - b - c` the right operand cannot absorb the second `-`
and the result groups as `(a-b)-c`. A right-associative operator would use
`(bp+1, bp)`.

### AST ownership

Every node owns its children through `std::unique_ptr`. An AST is a tree, never
a DAG, so unique ownership is exactly right and `shared_ptr` would pay reference
counting for a guarantee we don't need. There is no `delete` in the codebase.

### Expressions are tagged unions, not a class hierarchy

`Expression` carries an `ExprKind` tag and is matched with `switch`, rather than
using virtual dispatch. The optimizer (Milestone 4) does constant structural
pattern matching — "is this a binary comparison with a column on one side?" —
and a `switch` expresses that far better than a visitor.

`std::variant` was considered and rejected for this specific case: the type is
recursive, so a variant needs `unique_ptr` indirection anyway, which costs the
ceremony without the payoff. The exhaustiveness checking variant would have
given us is recovered with `-Werror=switch`, so adding an `ExprKind` without
handling it everywhere is a compile error.

### Source locations everywhere

Every token and every AST node carries `{line, column, offset, length}`. Line and
column are 1-based for humans; offset and length index into the source for caret
rendering. These are present from the first line of code because retrofitting
them means touching every construction site.

### Serialization is a separate layer

No AST node has a `toJson()` method, and no AST header includes a JSON header.
`core/src/json/serialize_ast.cpp` holds free functions that read the AST. The
AST does not know the wire format exists, so changing the format touches one
file. This is the mechanism behind "the frontend never sees C++ internals."

### The engine is pure

`core/` performs no I/O, opens no sockets, and depends on the C++ standard
library alone — with one carefully fenced exception: `core/src/db/` *is* the I/O
layer, it is the only translation unit that includes `libpq-fe.h`, and nothing in
the parser, planner, optimizer or cost model includes anything from it. That is
what made the WebAssembly build a matter of compiling the same sources with a
different toolchain, and what keeps every test deterministic today.

## Repository layout

```
core/src/
  common/   SourceLocation, Result<T>, Diagnostic
  sql/      Lexer, Parser, Token
  ast/      Expression, SelectStatement, tree printer
  catalog/  DataType, Schema, Catalog, RelationSet
  binder/   Scope, BoundExpression, Binder
  algebra/  RelationalExpr + notation renderer
  plan/     PlanNode, LogicalPlan, Planner, tree printer, validator
  opt/      Optimizer driver, rule interface, events, join policy,
            predicate utilities, required-column analysis,
            join graph + extractor + DP enumerator,
            rules/{PredicatePushdown, ProjectionPruning, JoinReordering}
  stats/    ColumnStatistics, TableStatistics, StatisticsCatalog, JSON loader
  cost/     CostEstimator interface, SelectivityEstimator, CardinalityEstimator,
            CostModel + CostModelConfig, StatisticsCostEstimator
  physical/ PhysicalNode, PhysicalPlan, PhysicalPlanner, tree + breakdown printers
  db/       DatabaseAdapter interface, SqlPolicy (read-only gate), FakeAdapter,
            PostgresAdapter (the only file including libpq), EXPLAIN parser,
            pg_stats importer, information_schema catalog reader
  compare/  Measurement, PlanComparer — our plan beside PostgreSQL's
  api/      analyzeQueryToJson: the one entry point the frontend calls
  json/     JsonWriter, JSON parser, AST + plan + optimization + physical
            + PostgreSQL serialization
cli/        qpe (analysis, no network) and qpe-pg (database, JSON or text)
wasm/       C ABI (qpe_api.h) + the WebAssembly build target
ts/         TypeScript contract, QueryEngine wrapper, Node smoke test
server/     The HTTP boundary: the only process that holds a credential
web/        The React interface
  src/api/        the only module that calls fetch; every URL relative
  src/engine/     WebAssembly loading, analysis state, stale-result guard
  src/data/       plan → graph, plan diff, operator metadata, formatting
  src/components/ editor, tabs, graph, details, timeline, cost, PostgreSQL
  src/test/       fixtures generated from the real engine
  e2e/            the browser run
db/         schema.sql, seed.sql
scripts/    build-wasm.sh, sync-wasm.sh, local-postgres.sh
tests/unit/    695 GoogleTest cases (24 of them live-database)
tests/support/ plan builder + test-only reference evaluator
docs/       Frozen SQL grammar, milestone reports
third_party/googletest
Makefile          Every developer command
docker-compose.yml, .env.example   PostgreSQL, with no credentials committed
SECURITY.md       Trust boundaries, the read-only gate, credential handling
```

## License

Educational project.
