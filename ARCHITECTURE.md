# Architecture

How the system that exists is put together, why each boundary is where it is, and what
the algorithms do.

This describes **what was built**. The design document written before implementation is
preserved separately at [`docs/original-design.md`](docs/original-design.md) — most of it
survived, and the places where reality disagreed are recorded in the milestone reports.

---

## 1. The shape of it

```mermaid
flowchart TB
    subgraph browser["Browser"]
        direction TB
        UI["React + TypeScript<br/><i>web/</i>"]
        WRAP["QueryEngine wrapper<br/><i>ts/src/queryEngine.ts</i>"]
        WASM["qpe.wasm<br/><i>core/ compiled to WebAssembly</i>"]
        UI --> WRAP --> WASM
    end

    subgraph serverside["Server"]
        direction TB
        HTTP["HTTP boundary<br/><i>server/qpe-server.mjs</i>"]
        CLI["qpe-pg<br/><i>cli/pgtool.cpp</i>"]
        HTTP -->|"execFile, argv array"| CLI
    end

    PG[("PostgreSQL")]

    UI -->|"fetch('/api/...')"| HTTP
    CLI -->|libpq| PG

    subgraph engine["core/ — one source tree, two builds"]
        direction LR
        FRONT["sql · ast · binder<br/>algebra · plan"]
        OPTIM["opt · stats · cost<br/>physical"]
        IO["db · compare"]
        FRONT --> OPTIM --> IO
    end

    engine -.->|"wasi/Emscripten"| WASM
    engine -.->|"native + libpq"| CLI

    style browser fill:#0d1117,stroke:#30363d,color:#e6edf3
    style serverside fill:#0d1117,stroke:#30363d,color:#e6edf3
    style engine fill:#0d1117,stroke:#30363d,color:#e6edf3
```

Two boundaries carry the weight:

**The WebAssembly boundary** is a five-function C ABI taking JSON in and returning JSON
out. It has no state between calls, exposes no C++ class, and has no function that
accepts a host, a port or a credential. That last point is not a policy — it is why a
browser cannot reach a database here even if someone wanted it to.

**The HTTP boundary** is the only process that holds a credential. It validates the
*shape* of a request and spawns `qpe-pg`; it performs no SQL analysis of its own, because
the read-only gate already exists in C++ and a second one in TypeScript could disagree
with the first.

## 2. Component responsibilities

### `core/` — the engine

| Directory | Responsibility | Depends on |
|---|---|---|
| `common/` | `SourceLocation`, `Result<T>`, `Diagnostic` | nothing |
| `sql/` | Lexer; recursive-descent parser with Pratt expressions | `common`, `ast` |
| `ast/` | Tagged-union expressions and statements | `common` |
| `catalog/` | `DataType`, `Schema`, `Catalog`, `RelationSet` | `common` |
| `binder/` | Name resolution, `BoundExpression`, scope | `ast`, `catalog` |
| `algebra/` | Relational algebra expression and renderer | `binder` |
| `plan/` | Logical plan, planner, validator, printers | `binder` |
| `opt/` | Rule driver, events, the three rules, join graph, DP enumerator | `plan`, `cost` |
| `stats/` | Statistics structures, JSON loader | `catalog` |
| `cost/` | Selectivity, cardinality, cost model, estimator | `stats`, `plan` |
| `physical/` | Physical operators, cost-based planner | `plan`, `cost` |
| `db/` | Adapter, read-only gate, EXPLAIN parser, `pg_stats`, `information_schema` | `stats`, `catalog` |
| `compare/` | `Measurement`, `PlanComparer` | `physical`, `db` |
| `api/` | `analyzeQueryToJson` — the single entry point | everything above |
| `json/` | Writer, parser, every serializer | reads the others; nothing reads it |

Two dependency rules are enforced rather than intended:

* **`db/` is a leaf.** Nothing in `opt/`, `cost/`, `physical/`, `plan/` or `binder/`
  includes anything from it. `grep -rl 'db/' core/src/{opt,cost,physical,plan,binder}`
  returns nothing, which is what makes "PostgreSQL did not influence the optimizer" a
  checkable claim rather than an assurance.
* **Serialization is a separate layer.** No AST or plan node has a `toJson()` method and
  no engine header includes a JSON header. Changing the wire format touches one
  directory, and the engine does not know the format exists.

### Everything else

| Component | Responsibility |
|---|---|
| `cli/qpe` | Analysis only. No socket, no credential. This is what compiles to WebAssembly |
| `cli/qpe-pg` | Everything touching PostgreSQL. Separate binary so the separation cannot be lost by accident |
| `bench/` | The benchmark harness: planning time, estimated cost before and after, search effort |
| `wasm/` | The C ABI, compiled by both the native build (for testing) and the wasm build |
| `ts/` | The published contract and the loader. Shared by the smoke test and the frontend |
| `server/` | The HTTP boundary. No dependencies |
| `web/` | The interface. Computes nothing the engine could compute |
| `tools/` | The cross-stage pipeline audit |

## 3. The algorithms

### 3.1 Parsing: recursive descent + Pratt

Statement grammar is a fixed sequence of clauses, so recursive descent maps one function
per production and reads like the EBNF. Expression grammar has seven precedence levels,
which in pure recursive descent becomes seven near-identical chained functions. Pratt
parsing replaces that cascade with one `parseExpression(minBindingPower)` loop consulting
a binding-power table.

Associativity falls out of the binding powers: a left-associative operator uses
`(bp, bp+1)`, so in `a - b - c` the right operand cannot absorb the second `-` and the
result groups as `(a-b)-c`.

**Complexity** O(n) in tokens. **Depth bounded at 256** — unbounded recursion on nested
parentheses segfaulted the parser, which matters especially in a browser where a stack
overflow traps the module.

### 3.2 Predicate pushdown

Move each conjunct as far down the plan as the columns it references allow.

A conjunct referencing only relations below a join's left input can be evaluated there;
the join's output is a filtered product either way, so the result is unchanged. A
conjunct referencing both sides cannot be pushed to either, but for an **INNER** join a
filter directly above is equivalent to an extra join condition —
σ_p(R ⋈_θ S) ≡ R ⋈_{θ∧p} S — so it is merged in and rejects pairs as they are formed.

Correctness rests on relation sets: each node carries a `RelationSet` bitmask, and a
predicate may move to a node whose set is a superset of the predicate's. **Only INNER
joins**, because the equivalence above is false for outer joins — a filter above a LEFT
JOIN that rejects a NULL-extended row is not the same as a join condition that prevents
the extension.

**Complexity** O(n·d) for n conjuncts and depth d. **Reported** as `Pushed`,
`MergedIntoJoin`, `FiltersMerged` or `Blocked`, each with the reason.

### 3.3 Projection pruning

For each node, compute the columns any ancestor requires — the union over the projection
list, every predicate, every join condition, every grouping key and every sort key — and
insert a projection below a join to drop the rest.

Correctness: under SQL's bag semantics a projection changes tuple width, not cardinality,
so inserting one cannot change the row count. The analysis is a single top-down pass
carrying a required-column set.

**Complexity** O(n) in plan nodes. **Measured consequence:** the cost model scores this
rule as a ≈6% *increase*, because it charges for the inserted projection and has no
row-width term to credit the narrower rows. No wrong decision follows — pruning is a
rule, not a cost-based choice — but the figure misreports a real benefit. §14 of the
README, and `docs/benchmark-results.md`.

### 3.4 Join graph and join-order DP

A maximal region of INNER joins becomes a graph: relations as vertices, equi-join
conditions as edges. `RelationId` is assigned per *table reference*, not per table, so a
self-join is two vertices.

Enumeration is DPsub — for every subset S of relations in increasing size order, for
every split of S into two non-empty parts, build the join of the best plan for each part
and keep the cheapest plan for S:

```
for each subset S of relations, by increasing |S|:
    for each split (L, R) of S with L, R non-empty:
        candidate = join(best[L], best[R], conditions between L and R)
        if candidate is cheaper than best[S]: best[S] = candidate
```

**Bushy trees**, not just left-deep: the split is any division of the subset, so
`(A⋈B)⋈(C⋈D)` is reachable. **Mirror splits are skipped** — (L,R) and (R,L) build the
same tree — which halves the work.

Correctness rests on optimal substructure, Selinger's argument: the cheapest plan for a
set of relations is built from the cheapest plans for its parts. That holds here because
the cost model has no notion of interesting orders; with them it would not, and the
standard fix is to keep one best plan *per interesting order* rather than one per subset.

**Complexity** O(3ⁿ) split combinations over O(2ⁿ) subsets. **Capped at 12 relations**,
above which the written order is kept and the optimizer reports `Blocked` with the
reason. Measured: 37 ms at 12 relations, dropping to 8 ms at 13 where the cap fires.

### 3.5 Cardinality estimation

Selectivity per predicate, multiplied through the plan:

| Predicate | Selectivity | Assumption |
|---|---|---|
| `col = value` | `(1 − nullFrac) / NDV` | Values are uniformly distributed |
| `col > value` | Linear interpolation over `[min, max]` | Values are evenly spread across the range |
| `p AND q` | `sel(p) × sel(q)` | The predicates are independent |
| `p OR q` | `sel(p) + sel(q) − sel(p)·sel(q)` | Independence again |
| `R ⋈ S` | `|R| × |S| / max(NDV_R, NDV_S)` | Containment: the smaller domain's keys all appear in the larger |

Every statistic is `std::optional`, so **absent is not zero** — a never-ANALYZEd table is
not an empty table, and `n_distinct = 0` means unknown rather than "no distinct values".
Each estimate carries an `EstimateConfidence` of `FromStatistics`, `PartiallyDefaulted`
or `Defaulted`, combined up the tree as the **worst** of its inputs.

**Measured accuracy:** 15 of 20 benchmark queries within 1.5× of PostgreSQL's estimate.
The two misses are the two assumptions failing: 0.19× on a skewed column (uniformity),
1.86× on a long-tailed one (linear interpolation).

### 3.6 Cost model and physical planning

Every constant lives in `CostModelConfig`; there are no bare literals in the formulas.
Costs are a `(startup, total)` pair, which is what makes `LIMIT` modellable: a blocking
operator has `startup == total`, so a limit above a sort correctly pays for the whole
sort, while a limit above a pipelined operator pays only the fraction it consumes.

Physical planning generates candidates per logical node, costs each, and keeps the
cheapest. A join is the only logical operator with more than one implementation:

* **Hash join** — build a hash table on one input, probe with the other. The build side
  is chosen by input size; the build is blocking, the probe is not.
* **Nested loop** — scan the inner input once per outer row, charged
  `outerRows × innerTotal`. Cheap to start, expensive when the outer side is large.

Rejected candidates are kept with their costs, so the interface can show what each
operator beat. Ties break by total cost, then startup cost, then operator name — a total
order, so the same query always produces the same plan.

### 3.7 Plan comparison

`Measurement` carries a `Source` (our estimate, PostgreSQL's estimate, PostgreSQL's
measurement) and a `Unit` (rows, our cost units, PostgreSQL's cost units, milliseconds).
**It has no arithmetic operators**, so `ourCost / postgresCost` does not compile.

That is the whole mechanism. Row counts are compared because both systems measure them
the same way; cost units never are, because they are unrelated scales and a ratio between
them would look like a finding and mean nothing.

Scans are paired **after** their filter, because PostgreSQL folds a filter into its scan
node and we do not — comparing our raw scan against its filtered one would blame the
estimator for a difference in plan shape.

## 4. Key design decisions and their trade-offs

| Decision | Alternative | Why, and what it costs |
|---|---|---|
| `Result<T>` instead of exceptions | Exceptions | Chosen in Milestone 2 for a reason that only materialised in Milestone 7: wasi-sdk's `libc++abi` has no exception support, so a single `try` in `core/` breaks the WebAssembly build. **Cost:** every call site handles its error explicitly |
| Tagged unions + `-Werror=switch` | `std::variant`, virtual dispatch | The optimizer does constant structural pattern matching, which a `switch` expresses better than a visitor. The type is recursive, so a variant needs `unique_ptr` indirection anyway — the ceremony without the payoff. `-Werror=switch` recovers the exhaustiveness checking |
| `RelationId` per table *reference* | Per table | Self-joins work by construction. **Cost:** a bitmask indexed by reference, so the relation cap counts references |
| A C ABI, not Embind | Embind | An Embind handle is JavaScript holding a pointer into C++ memory it must remember to delete. JSON is copied out and the C++ side owns nothing. It also compiles natively, so the boundary is covered by the ordinary C++ test suite rather than only in a browser |
| One coarse `analyzeQuery` call | Fine-grained accessors | Each crossing costs a JS↔wasm transition plus copies. A fine-grained API turns a 40-node plan into hundreds of crossings *and* forces the module to keep state alive. **Cost:** a caller wanting only the AST still pays for the physical plan |
| The HTTP boundary shells out to `qpe-pg` | Reimplement in Node | There must be exactly one read-only gate. **Cost:** a process per request, documented as unsuitable for deployment |
| Statistics are external data | Computed from the data | The engine never reads a table. It is a planner, and a planner that scanned tables to plan would not be one |
| The engine does not execute queries | Add an executor | Execution is a different project. **Cost:** no result-level correctness check against PostgreSQL — mitigated by a test-only reference evaluator used for differential testing |
| Two CLI binaries | One with a flag | The trust boundary is visible in the build: `qpe` does not link libpq, so there is nothing to review on that side |

## 5. Data flow, one query

`SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id WHERE u.age > 25 AND o.amount > 100`

| Stage | Produces | Checked by |
|---|---|---|
| Lexer | 28 tokens with source locations | — |
| Parser | `SelectStatement`: 2 select items, 1 join, 1 AND predicate | Locations index into the source |
| Binder | 2 relations; each column resolved to `(relation, columnIndex)` | Catalog |
| Algebra | `π_{u.name,o.amount}(σ_{…}(users ⋈ orders))` | — |
| Logical plan | 5 nodes: Project → Filter → Join → Scan, Scan | Schema propagates to the root |
| Optimizer | 4 events; 8 nodes after pushdown and pruning | No relation, predicate or output column lost |
| Join order | 2 relations — one shape, reported as such | — |
| Estimation | 980,196 rows at the root, `from statistics` | Summary equals the root |
| Physical plan | 8 nodes; hash join, build on the left | Every `logicalNodeId` exists |
| JSON | One document, contract v1 | Parsed by the engine's own parser |
| Browser | 8 nodes drawn, the same figures | 33 browser assertions |

`node tools/pipeline-audit.mjs` checks 618 such invariants across 11 queries — that the
summary counts match the plans, that costs are monotonic up the tree except through a
LIMIT, that the summary confidence is the *worst* node's rather than the best, that every
optimizer event names a node that exists.

## 6. Testing strategy

Five suites, each able to claim something the others cannot. The division is deliberate
and is stated rather than implied, because mocking is not evidence of integration.

| Suite | Can claim | Cannot claim |
|---|---|---|
| C++ (707, of which 27 need a database) | The engine is correct, including against a live database | Anything about the artifact the browser loads |
| Server (22) | SQL reaches the subprocess as one argv entry; error text is stripped | Anything about the database |
| Frontend (126) | The UI handles a result correctly | Layout, or that the module instantiates |
| WASM smoke (51) | The C ABI works | Anything about the wrapper's own loader |
| Browser (33) | It all works together | — |

Three mechanisms matter more than the counts:

* **Differential testing** — a reference evaluator executes both plans over 2,100
  random queries per run and demands identical results. This is what makes "the rewrites
  preserve semantics" tested rather than argued.
* **Mutation testing** — 39 planted bugs, 37 caught, 2 reported as provably unreachable
  rather than rounded up. It found a bug 521 passing tests could not see.
* **Cross-stage invariants** — unit tests check each stage; the audit checks that they
  agree.

## 7. What would change at scale

Honest answers to the obvious follow-ups.

**More relations.** The DP is O(3ⁿ); the cap is 12. Beyond that a production planner
switches to a heuristic — greedy with randomized restarts, or genetic search like
PostgreSQL's GEQO. The cap is the honest version of that boundary, and it announces
itself rather than timing out.

**Concurrency.** The engine holds no global state and `analyzeQuery` is a pure function
from string to string, so several instances can run in parallel today. The HTTP boundary
is the serial part, and a connection pool plus a long-lived process is the fix.

**Larger plans.** Planning is under a millisecond for four relations, with 90% of it in
the join DP. The frontend is the first thing that would strain: React Flow renders every
node, and a 200-node plan would want virtualization.

**Better estimates.** In order of value: histograms (fixes both measured misses),
multi-column statistics (fixes the independence assumption), row width (fixes the one
place the model scores a good rewrite as harmful).
