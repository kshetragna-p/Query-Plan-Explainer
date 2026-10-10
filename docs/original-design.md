# Original design document

*Written **before** implementation began, and kept unchanged as a record of what was
planned. It is not a description of what was built — for that, see
[ARCHITECTURE.md](../ARCHITECTURE.md).*

*It is worth reading beside the finished system: most of the plan survived, the
milestone breakdown held, and the places where reality disagreed with it are recorded
in the milestone reports. Section 8's "Development Plan — 10 Milestones" is the
schedule this project actually followed.*

---

# Query Plan Explainer & Mini Query Optimizer
## Architecture & Design Document

**Status:** Locked design. Later implementation work extends this; it does not redesign it.
**Author:** Pandu · **Date:** 2026-09-18

---

## 0. Scope Reality Check (read this first)

This document specifies all 10 milestones. It also defines a **3-Day Interview-Ready Core** (Section 11) — milestones 1–4 plus a text/JSON plan dumper, no WASM, no Postgres, no React.

The reason for the carve-out: an interviewer evaluates *depth of understanding*, not feature count. A parser + logical planner + two correct optimization rules, with tests that prove the tricky cases, is a strong 20-minute conversation. A ten-component system where each piece only handles the demo query collapses on the second follow-up question.

Build the core first. It is the spine; everything else attaches to it without rework — which is exactly what this architecture is designed to guarantee.

---

## 1. High-Level Architecture

### 1.1 The governing principle

**The C++ engine is a pure function.** It takes a SQL string plus a catalog (schema + statistics) and returns a JSON document describing every stage of query processing. It performs no I/O, opens no sockets, reads no files, and has no knowledge that React or PostgreSQL exist.

Everything good about this design follows from that one constraint:

- It compiles to WASM with zero effort, because there is nothing to emulate.
- It is trivially testable — feed a string, compare JSON to a golden file.
- It is deterministic, so tests never flake.
- Postgres integration becomes a *frontend concern*, not an engine concern, so a Postgres outage cannot break the optimizer.

The moment the engine needs a database connection to produce a plan, you've coupled your optimizer to your network stack and made it untestable. We don't do that.

### 1.2 System diagram

```
┌───────────────────────────────────────────────────────────────────────────┐
│                              BROWSER                                       │
│                                                                            │
│  ┌──────────────────────────────────────────────────────────────────────┐ │
│  │                      React + TypeScript (Vite)                        │ │
│  │                                                                       │ │
│  │  ┌────────────┐  ┌──────────────┐  ┌────────────┐  ┌──────────────┐ │ │
│  │  │ SQL Editor │  │ Plan Tree    │  │ Optimizat. │  │ PG Compare   │ │ │
│  │  │ (CodeMirr) │  │ Viz (d3)     │  │ Timeline   │  │ Panel        │ │ │
│  │  └────────────┘  └──────────────┘  └────────────┘  └──────────────┘ │ │
│  │         │                 ▲                ▲                ▲        │ │
│  │         │                 └────────────────┴────────────────┘        │ │
│  │         │                          │                                  │ │
│  │         ▼                  ┌───────┴────────┐                        │ │
│  │  ┌──────────────────────────────────────────┐                        │ │
│  │  │   engineClient.ts   (TS adapter layer)   │                        │ │
│  │  │   - owns ALL JSON<->view-model mapping   │                        │ │
│  │  │   - zod-validates engine output          │                        │ │
│  │  └──────────────────────────────────────────┘                        │ │
│  └────────────────┬──────────────────────────────┬──────────────────────┘ │
│                   │ explain(sql, catalog)        │ HTTP POST /api/explain │
│                   │        -> JSON string        │                        │
│  ╔════════════════▼══════════════════════════╗   │                        │
│  ║        WebAssembly Module (engine.wasm)   ║   │                        │
│  ║        Embind C++ <-> JS boundary         ║   │                        │
│  ║        ONE exported function. Pure.       ║   │                        │
│  ╚════════════════╤══════════════════════════╝   │                        │
└───────────────────┼──────────────────────────────┼────────────────────────┘
                    │                              │
        ┌───────────▼──────────────┐               │
        │   C++ ENGINE  (core/)    │               │
        │                          │               │
        │  sql/    lexer, parser   │               │
        │  ast/    syntax tree     │               │
        │  algebra/ RA operators   │               │
        │  plan/   logical plan    │               │
        │  opt/    rules + join    │               │
        │  cost/   stats + costing │               │
        │  phys/   physical plan   │               │
        │  json/   serialization   │               │
        │                          │               │
        │  NO I/O. NO SOCKETS.     │               │
        │  NO GLOBAL STATE.        │               │
        └───────────┬──────────────┘               │
                    │                              │
                    │ same source compiled twice   │
                    ▼                              ▼
        ┌──────────────────────┐    ┌──────────────────────────────┐
        │  Native build        │    │  pg-service/  (Node + pg)    │
        │  - qpe CLI           │    │  - POST /api/explain         │
        │  - unit tests (gtest)│    │  - runs EXPLAIN (FORMAT JSON)│
        │  - benchmarks        │    │  - runs EXPLAIN ANALYZE      │
        └──────────────────────┘    │  - normalizes PG plan -> our │
                                    │    common PlanNode JSON shape│
                                    └──────────────┬───────────────┘
                                                   │ libpq (node-postgres)
                                                   ▼
                                    ┌──────────────────────────────┐
                                    │  PostgreSQL 16  (Docker)     │
                                    │  - sample schema + seed data │
                                    │  - ANALYZE'd statistics      │
                                    │  - source of catalog stats   │
                                    └──────────────────────────────┘
```

### 1.3 How components communicate

| Edge | Mechanism | Payload | Why |
|---|---|---|---|
| React → WASM | Embind, synchronous call | `(sqlString, catalogJson) → resultJson` | Sync is fine: our engine runs in microseconds. Async adds complexity for nothing. |
| WASM → React | Return value, a single JSON string | `ExplainResult` | One call returns *all* stages. Avoids chatty round-trips and keeps the engine stateless. |
| React → pg-service | HTTP POST, JSON | `{sql}` → `{pgPlan, pgAnalyze, timing}` | Postgres needs a socket; the browser can't open one. |
| pg-service → Postgres | node-postgres (libpq) | SQL text | Standard. |
| Native CLI → engine | Direct linkage | Same C++ API the WASM wrapper calls | Guarantees CLI and browser produce identical plans — a testing superpower. |

**Critical detail:** the catalog (table schemas + statistics) is passed *into* the engine, not fetched by it. In the browser it comes from a static JSON file or from pg-service. In tests it's a literal. This keeps the engine pure and makes "what if this table had 10M rows?" a UI feature for free.

### 1.4 Why one WASM call instead of several

A tempting design exposes `tokenize()`, `parse()`, `optimize()` separately so the UI can step through. Rejected:

- It forces the engine to hold state between calls (where does the AST live?), which means a handle/pointer lifetime problem across the JS boundary — a classic WASM memory-leak source.
- It multiplies the serialization surface.
- The UI wants to show all stages *simultaneously* anyway (tabs), not fetch them lazily.

Instead, one call returns every stage. The engine stays stateless; the UI decides what to display. If a future feature genuinely needs incremental evaluation, we add a second pure function — not statefulness.

---

## 2. Detailed C++ Architecture

I've adjusted your proposed module list in three ways, each for a specific reason:

1. **Added `catalog/`** — schema and statistics need an owner. Without it, stats logic leaks into the cost model and schema logic leaks into the planner.
2. **Added `binder/`** — this is the module most student projects omit, and its absence is why their pushdown is wrong. Explained below.
3. **Removed `pg_client`** from the engine entirely — Postgres lives in the Node service (your chosen design), keeping the engine pure.

### 2.1 Module map

```
core/
├── common/      Result<T>, SourceLocation, arena, IdGenerator
├── sql/         Lexer, Parser              (text  → AST)
├── ast/         AST node definitions       (syntax)
├── catalog/     Schema, TableStatistics    (metadata)
├── binder/      Name resolution, typing    (AST → bound AST)   ★ key module
├── algebra/     Relational algebra ops     (semantics)
├── plan/        LogicalPlan tree           (bound AST → plan)
├── opt/         Rules, rule engine, joins  (plan → better plan)
├── cost/        Selectivity, cardinality, cost
├── phys/        Physical operator choice   (logical → physical)
├── json/        Serialization              (anything → JSON)
└── api/         explain() entry point      (the ONE public function)
```

Dependency direction is strictly downward — `sql/` never includes `opt/`, `opt/` never includes `json/`. Enforced by CMake target visibility, not by convention.

### 2.2 Module responsibilities

**`common/`**
Shared primitives. `Result<T, Error>` for error propagation (no exceptions across the WASM boundary — they're expensive and awkward in Embind). `SourceLocation{line, col, length}` threaded through the lexer and parser so syntax errors can point at the offending character. A monotonic `IdGenerator` for plan node IDs — these IDs are how the UI animates a node moving between the before and after trees, so they must be *stable across optimization*.

**`sql/` — Lexer**
Character stream → token stream. Handles identifiers, quoted identifiers, string literals, numbers, operators, keywords (case-insensitive), whitespace, comments. Records a `SourceLocation` per token. No lookahead beyond one character. Roughly 400 lines and the easiest module to get fully correct — start here.

**`sql/` — Parser**
Recursive descent for statement structure, **Pratt (precedence climbing) for expressions**. This split is the standard answer and worth knowing: statement grammar is naturally recursive-descent, but expression grammar with 8 precedence levels written as recursive descent becomes 8 near-identical functions. Pratt parsing collapses that into one loop plus a precedence table. It's a genuine interview talking point.

Produces AST. Does *not* resolve names, check types, or know what a table is.

**`ast/`**
Pure syntax. `SelectStmt` holds exactly what was written: a `FROM` list with aliases, a `WHERE` expression tree, `GROUP BY`, etc. Column references at this stage are `(optional<qualifier>, name)` — unresolved strings. The AST is deliberately dumb; it is a faithful record of the text.

**`catalog/`**
Owns `Schema` (ordered columns with types) and `TableStatistics` (row count, per-column NDV/min/max/null fraction). Provides lookup by table name. Populated from JSON supplied by the caller. Makes no decisions.

**`binder/` — the module that makes optimization correct** ★

The binder walks the AST and produces a *bound* AST where:
- every table reference is resolved to a catalog entry plus a unique `RelationId`
- every column reference is resolved to `ColumnRef{RelationId, columnIndex, type}`
- aliases are resolved (`u.name` and `users.name` both become the same `ColumnRef`)
- ambiguous references (`SELECT name FROM users, accounts` where both have `name`) become errors
- unknown tables/columns become errors with source locations

**Why this module is the difference between a working optimizer and a broken one:** predicate pushdown must answer "which relations does this expression touch?" If column references are still strings, answering that requires re-resolving aliases at every optimizer step — and every rule will do it slightly differently. With bound `ColumnRef`s carrying `RelationId`, the question becomes a cheap set union computed once. Every rule then shares one correct definition.

Most student projects skip binding and push predicates by string-matching the alias prefix. That breaks on self-joins (`orders o1 JOIN orders o2`), on unqualified columns, and on subqueries. An interviewer who has built a database will ask about self-joins.

**`algebra/`**
Defines the operator vocabulary: `Scan, Filter, Project, Join, Aggregate, Sort, Limit`. These are *descriptions*, not executors — no operator has an `execute()` method, because we don't execute. Keeping this explicit prevents scope creep into building a storage engine.

**`plan/`**
`LogicalPlan` — an immutable-ish tree of `PlanNode`. Converts bound AST → initial (unoptimized) plan using the canonical SQL evaluation order:

```
Scan(s) → Join(s) → Filter(WHERE) → Aggregate(GROUP BY) → Filter(HAVING)
        → Project(SELECT) → Distinct → Sort(ORDER BY) → Limit
```

This is the **logical** order that *defines the result*; the physical execution order the optimizer chooses is different, and that difference is the entire point of the project.

Two consequences worth knowing cold, because they're the most-asked questions about this ordering:
- **SELECT aliases are not visible in WHERE, GROUP BY, or HAVING** — those run before projection — but *are* visible in ORDER BY, which runs after. (PostgreSQL and MySQL permissively allow aliases in GROUP BY as a non-standard extension; SQL Server does not.)
- **DISTINCT sits after SELECT and before ORDER BY.** That's why `SELECT DISTINCT x FROM t ORDER BY y` is an error in standard SQL — `y` isn't in the post-DISTINCT result.

This "naive but always correct" plan is important pedagogically: it's the *semantic* reading of SQL, and every optimization is then provably a transformation that preserves it.

**`opt/`**
A rule engine plus rules. Each `OptimizationRule` exposes `matches(node)` and `apply(node) → (newNode, OptimizationEvent)`. The driver applies rules to fixpoint with an iteration cap (a rule pair that undoes each other's work would otherwise loop forever — cap at ~20 and assert in debug builds).

Rules: `PredicatePushdown`, `ProjectionPruning`, `ConstantFolding` (small, makes the others cleaner), `JoinReordering` (Milestone 5, structurally different — it's cost-based, so it runs after the heuristic rules and consults `cost/`).

**`cost/`**
Selectivity estimation, cardinality propagation, operator cost formulas. Consumed by the physical planner and the join reorderer. Deliberately separate from `opt/` so cost changes don't ripple into rule logic.

**`phys/`**
Chooses an implementation per logical operator: `Join` → `NestedLoopJoin` or `HashJoin`; `Scan` → `SeqScan`; `Sort` → `QuickSort` (in-memory) or external merge. Records *why* each choice was made.

**`json/`**
The only module that knows about the output format. Serializes tokens, AST, logical plan, optimized plan, physical plan, events. Isolating this means the wire format can change without touching engine internals — the boundary stability you asked for.

**`api/`**
```cpp
// The entire public surface of the engine.
std::string explain(const std::string& sql, const std::string& catalogJson);
```
One function. Everything else is internal. This is what WASM exports and what the CLI calls.

### 2.3 Error handling across the boundary

No C++ exceptions cross into JS. `explain()` catches everything internally and returns a well-formed JSON document with `{"ok": false, "errors": [...]}`. The frontend therefore has exactly one code path for engine results, and a syntax error renders as a caret under the bad token rather than a JS exception.

---

## 3. Internal Data Structures

Shown as conceptual sketches — field lists and relationships, not implementations.

### 3.1 Lexical layer

```cpp
enum class TokenKind { Identifier, Number, String, Keyword, Operator, Punct, EndOfInput };

struct Token {
    TokenKind      kind;
    std::string    text;        // as written
    Keyword        keyword;     // Keyword::None if not a keyword
    SourceLocation loc;         // line, column, length  -> error carets
};
```

`SourceLocation` on every token is what makes error messages good. Adding it later means touching every construction site, so it goes in from the first line of code.

### 3.2 AST layer (unresolved syntax)

```cpp
struct Expression { enum class Kind { Literal, ColumnRef, BinaryOp, UnaryOp, FunctionCall }; ... };

struct UnresolvedColumnRef {          // AST stage only
    std::optional<std::string> qualifier;   // "u"  (alias or table name)
    std::string                name;        // "id"
    SourceLocation             loc;
};

struct TableRef { std::string tableName; std::optional<std::string> alias; };

struct JoinClause { JoinType type; TableRef left, right; ExprPtr onCondition; };

struct SelectStmt {
    std::vector<SelectItem>  selectList;    // expression + optional alias
    std::vector<TableRef>    fromList;
    std::vector<JoinClause>  joins;
    ExprPtr                  whereClause;
    std::vector<ExprPtr>     groupBy;
    ExprPtr                  havingClause;
    std::vector<OrderByItem> orderBy;
    std::optional<int64_t>   limit;
};
```

**Design choice: expressions are a tagged union (variant), not a class hierarchy with virtual methods.** Reasoning: the optimizer does structural pattern-matching over expressions constantly ("is this a binary comparison with a column on one side?"). Visitor dispatch for that is verbose; `std::variant` + `std::visit`, or an enum tag + switch, reads better and avoids virtual-call overhead in hot rule loops. The tradeoff is that adding a new expression kind means touching every switch — acceptable, because our expression vocabulary is small and fixed by design.

### 3.3 Catalog layer

```cpp
struct Column      { std::string name; DataType type; bool nullable; };
struct Schema      { std::vector<Column> columns; /* + name→index map */ };

struct ColumnStatistics {
    int64_t distinctCount;              // NDV — drives equality selectivity
    std::optional<double> minValue, maxValue;   // drives range selectivity
    double  nullFraction;
};

struct TableStatistics {
    int64_t rowCount;
    std::unordered_map<std::string, ColumnStatistics> columns;
};
```

Statistics are deliberately histogram-free for v1. NDV + min/max gets you the textbook formulas and is honestly explainable. Histograms are a Milestone-6-stretch item; adding them later changes only `cost/`, because nothing else reads statistics.

### 3.4 Bound layer — the pivot point

```cpp
using RelationId = uint32_t;            // unique per FROM entry, so self-joins work

struct ColumnRef {                      // post-binder; this is what plans carry
    RelationId  relation;
    uint32_t    columnIndex;
    DataType    type;
};

using RelationSet = uint64_t;           // bitset: relation i => bit i
```

**`RelationSet` as a bitset is the single highest-leverage decision in this design.** It makes the two hardest correctness questions into one-line operations:

- *Can this predicate be pushed below this join?* → `(predicateRelations & ~subtreeRelations) == 0`
- *Join-order DP subset enumeration* → iterate subsets of a bitmask

A 64-relation ceiling is irrelevant for us (we cap joins at ~10). `std::set<RelationId>` would work but makes the DP an order of magnitude slower and the pushdown check less obviously correct.

### 3.5 Plan layer

```cpp
struct PlanNode {
    NodeId                  id;              // STABLE across optimization
    LogicalOperator         op;              // Scan|Filter|Project|Join|Aggregate|Sort|Limit
    std::vector<PlanNodePtr> children;
    std::vector<ExprPtr>    expressions;     // predicate / projection list / join cond
    Schema                  outputSchema;    // computed bottom-up
    RelationSet             relations;       // which base relations this subtree covers
    CostEstimate            estimate;        // filled by cost/
    // operator-specific payload (table name for Scan, join type for Join, ...)
};
```

Three fields deserve justification:

- **`id` stable across optimization.** When the UI animates "this Filter moved below the Join," it matches nodes by ID between the before and after trees. If IDs are regenerated, the animation is meaningless and the diff view can't be built. Rules must *preserve* IDs when relocating a node and mint new ones only for genuinely new nodes.
- **`outputSchema` cached on the node.** Recomputing it on demand means walking the subtree every time a rule asks — and rules ask constantly. Cached, it's O(1). The cost is an invalidation obligation: any rule that changes a subtree must recompute schemas up the spine. That obligation is centralized in one helper, not left to each rule.
- **`relations` cached likewise.** Same reasoning; it's a bitwise OR of children.

### 3.6 Optimization events — the "explainer" payload

```cpp
struct OptimizationEvent {
    int          sequence;          // ordering for the UI timeline
    std::string  ruleName;          // "PredicatePushdown"
    std::vector<NodeId> affectedNodes;
    std::string  beforeFragment;    // textual plan fragment, before
    std::string  afterFragment;     // ... and after
    std::string  reason;            // human-readable, generated from structure
    std::optional<CostDelta> costImpact;   // {rowsBefore, rowsAfter, costBefore, costAfter}
};
```

**This structure is the actual product.** It's what separates this project from "I built a SQL parser." Two design notes:

- `reason` is *generated from the structural facts of the transformation*, not hand-written per rule instance. The pushdown rule knows the predicate, knows which relation it references, and knows which side of the join that is — it composes the sentence from those. Hardcoded strings would be a demo, not a system.
- Events are emitted by rules but *owned* by the driver, which assigns `sequence`. Rules stay unaware of global ordering.

### 3.7 Cost layer

```cpp
struct CostEstimate {
    double estimatedRows;      // cardinality
    double startupCost;        // cost before first row emitted (Sort/Hash build)
    double totalCost;          // cost to emit all rows
};
```

Splitting startup from total mirrors PostgreSQL and matters for `LIMIT`: a plan cheap to start beats a plan cheap overall when you only want 10 rows. It costs nothing to model now and is a good interview detail.

### 3.8 Relationship diagram

```
   Token ──(Parser)──▶ AST ──(Binder)──▶ BoundAST ──(Planner)──▶ LogicalPlan
                        │                    │                        │
                   Expression           ColumnRef               PlanNode
                  (unresolved)          RelationId             ├─ Schema
                                             ▲                 ├─ RelationSet
                                             │                 └─ CostEstimate
                                        Catalog                        ▲
                                    Schema + Statistics ───────────────┘
                                                                  (cost/)
   LogicalPlan ──(opt/ rules)──▶ OptimizedPlan ──(phys/)──▶ PhysicalPlan
                      │
                      └──emits──▶ [OptimizationEvent]  ──▶ UI timeline
```

---

## 4. Data Flow — Complete Worked Trace

Query:
```sql
SELECT u.name, o.amount
FROM users u
JOIN orders o ON u.id = o.user_id
WHERE o.amount > 100;
```

Catalog assumed (this is the input, not something the engine discovers):

| Relation | Rows | Columns | Relevant stats |
|---|---|---|---|
| `users` | 10,000 | id, name, email, created_at, address, phone | `id` NDV 10,000 (unique) |
| `orders` | 200,000 | id, user_id, amount, status, created_at, shipping_addr | `user_id` NDV 8,000; `amount` range [0, 250] |

### Stage 1 — SQL → Tokens

```
[Keyword SELECT      1:1 ] [Ident u    1:8 ] [Punct .   1:9 ] [Ident name   1:10]
[Punct ,      1:14] [Ident o    1:16] [Punct .   1:17] [Ident amount 1:18]
[Keyword FROM        2:1 ] [Ident users 2:6] [Ident u   2:12]
[Keyword JOIN        3:1 ] [Ident orders 3:6][Ident o   3:13]
[Keyword ON          3:15] [Ident u 3:18][Punct .][Ident id]
[Operator =   3:25] [Ident o][Punct .][Ident user_id]
[Keyword WHERE       4:1 ] [Ident o][Punct .][Ident amount]
[Operator >   4:18] [Number 100 4:20] [Punct ;] [EndOfInput]
```

Note `u` after `users` is just an `Identifier` — the lexer has no idea it's an alias. That's the parser's job. Keeping the lexer context-free is what keeps it 400 lines.

### Stage 2 — Tokens → AST

```
SelectStmt
├── selectList
│   ├── UnresolvedColumnRef{ qualifier:"u", name:"name"   }
│   └── UnresolvedColumnRef{ qualifier:"o", name:"amount" }
├── fromList: [ TableRef{ table:"users", alias:"u" } ]
├── joins
│   └── JoinClause{ type:INNER, right:TableRef{"orders", alias:"o"},
│                   on: BinaryOp{ "=",
│                         UnresolvedColumnRef{"u","id"},
│                         UnresolvedColumnRef{"o","user_id"} } }
└── whereClause
    └── BinaryOp{ ">", UnresolvedColumnRef{"o","amount"}, Literal{100} }
```

Still pure syntax. `"u"` is a string. Nothing has been validated.

### Stage 3 — AST → Bound AST (the binder)

Scope built from FROM/JOIN: `{ "u" → R0(users), "o" → R1(orders), "users" → R0, "orders" → R1 }`

Resolution:

| Written | Resolves to | Type |
|---|---|---|
| `u.name` | `ColumnRef{ rel:R0, idx:1 }` | TEXT |
| `o.amount` | `ColumnRef{ rel:R1, idx:2 }` | NUMERIC |
| `u.id` | `ColumnRef{ rel:R0, idx:0 }` | INTEGER |
| `o.user_id` | `ColumnRef{ rel:R1, idx:1 }` | INTEGER |

Every expression now carries a `RelationSet`:
- `o.amount > 100` → `{R1}` = bitmask `0b10`
- `u.id = o.user_id` → `{R0,R1}` = `0b11`

**Those two bitmasks are precisely what makes the next optimization provably correct.** The WHERE predicate touches only R1, so it can be evaluated anywhere R1 is available — including directly above the orders scan.

### Stage 4 — Bound AST → Relational Algebra

```
π_{u.name, o.amount} ( σ_{o.amount > 100} ( users ⋈_{u.id = o.user_id} orders ) )
```

Read outside-in, this is literally the SQL semantics: form the join, filter it, project columns.

### Stage 5 — Relational Algebra → Initial Logical Plan

Built by the canonical order. Deliberately naive:

```
#1 Project [u.name, o.amount]          rels={R0,R1}   est 120,000 rows
└── #2 Filter [o.amount > 100]         rels={R0,R1}   est 120,000 rows
    └── #3 Join INNER [u.id=o.user_id] rels={R0,R1}   est 200,000 rows
        ├── #4 Scan users AS u         rels={R0}      est  10,000 rows
        └── #5 Scan orders AS o        rels={R1}      est 200,000 rows
```

Cardinality math for node #3:
```
|users ⋈ orders| = 10,000 × 200,000 × (1 / max(NDV(u.id), NDV(o.user_id)))
                 = 10,000 × 200,000 × (1 / 10,000)
                 = 200,000
```
Then #2 applies `sel(amount > 100) = (250 − 100)/(250 − 0) = 0.60` → 120,000 rows.

The plan is correct but wasteful: 200,000 tuples flow through the join only for 80,000 to be discarded immediately above it.

### Stage 6 — Optimization

**Rule 1: Predicate Pushdown.**

Driver walks the plan, finds `Filter #2` directly above `Join #3`. For each conjunct of the predicate:

```
conjunct: o.amount > 100      relations = {R1}
  left child  #4 covers {R0} :  {R1} ⊄ {R0}  → cannot push left
  right child #5 covers {R1} :  {R1} ⊆ {R1}  → PUSH RIGHT ✓
```

The test is `(predicateRels & ~childRels) == 0`. Node #2 keeps its ID and relocates.

```
#1 Project [u.name, o.amount]              est 120,000
└── #3 Join INNER [u.id=o.user_id]         est 120,000
    ├── #4 Scan users AS u                 est  10,000
    └── #2 Filter [o.amount > 100]         est 120,000
        └── #5 Scan orders AS o            est 200,000
```

Join cardinality is now `10,000 × 120,000 × (1/10,000) = 120,000`. **Same final row count — that's the correctness invariant** — but 80,000 fewer tuples enter the join.

Emitted event:
```json
{ "sequence": 1, "ruleName": "PredicatePushdown", "affectedNodes": [2, 3, 5],
  "reason": "Predicate `o.amount > 100` references only columns from relation `orders` (o), so it can be evaluated before the join without changing the result. Applying it earlier reduces the tuples entering the join from 200,000 to 120,000.",
  "costImpact": { "rowsBefore": 200000, "rowsAfter": 120000 } }
```

**Why it's valid, stated precisely:** for an inner or theta join, σ_p(R ⋈_θ S) ≡ R ⋈_θ σ_p(S) when p references only attributes of S. Inner join is a filtered cross product, and conjunctive predicates commute with it. Conjunctions are split on `AND` first, so each conjunct is pushed to the deepest relation supplying all its attributes: σ_{p∧q}(R ⋈ S) ≡ σ_p(R) ⋈ σ_q(S) when p is R-only and q is S-only.

**Outer joins: the four cases.** "Refuse on outer joins" is too blunt and it's where a database interviewer will push hardest. The correct rule depends on *both* where the predicate came from and which side it targets:

| Predicate origin | Target side | Push? | Why |
|---|---|---|---|
| WHERE | **preserved** (left) | **Yes** | Filtering the preserved side early can't change null-extension of surviving rows |
| WHERE | null-supplying (right) | **No** — but see below | Changes which left rows find a match |
| ON | null-supplying (right) | **Yes** | Filtering the right input pre-join gives identical null-extension behavior |
| ON | **preserved** (left) | **No** | Would wrongly drop or null-extend left rows; must stay in the join |

Note the symmetry trap: ON-clause predicates push to the *null-supplying* side but not the preserved side — exactly the opposite of WHERE-clause predicates. Most implementations get one of these two backwards.

**Outer-join simplification (the resolution of case 2).** If a WHERE predicate on the null-supplying side is **null-rejecting** — it evaluates to FALSE or UNKNOWN when that side's columns are NULL — then every null-extended row is guaranteed to be filtered out, so the LEFT JOIN can be rewritten as an INNER JOIN, after which ordinary pushdown applies:

```sql
SELECT * FROM t1 LEFT JOIN t2 ON t1.c1 = t2.c1 WHERE t2.c2 = 5;
-- equivalent to:
SELECT * FROM t1 JOIN t2 ON t1.c1 = t2.c1 WHERE t2.c2 = 5;
```

**The predicate must be null-rejecting, and this is where real systems have shipped bugs.** `WHERE t2.c2 IS NULL` is *not* null-rejecting — it specifically selects the null-extended rows (the anti-join idiom), and converting that to an inner join returns the empty set instead of the intended answer. `t2.c2 = 5 OR t2.c2 IS NULL` is likewise not null-rejecting. Presto shipped a fix for exactly this class of bug (PR #28502). Our implementation tests null-rejection explicitly and defaults to *not* converting when unsure.

**Rule 2: Projection Pruning.**

Top-down pass computes required columns:

| Node | Required from below | Derivation |
|---|---|---|
| #1 Project | `{u.name, o.amount}` | the SELECT list |
| #3 Join | `+ {u.id, o.user_id}` | needed by the join condition |
| #4 Scan users | `{id, name}` | 2 of 6 columns |
| #2 Filter | `+ {o.amount}` | already required |
| #5 Scan orders | `{user_id, amount}` | 2 of 6 columns |

```
#1 Project [u.name, o.amount]                       est 120,000
└── #3 Join INNER [u.id=o.user_id]                  est 120,000
    ├── #6 Project [u.id, u.name]        ← new node est  10,000
    │   └── #4 Scan users AS u                      est  10,000
    └── #2 Filter [o.amount > 100]                  est 120,000
        └── #7 Project [o.user_id, o.amount] ← new  est 200,000
            └── #5 Scan orders AS o                 est 200,000
```

Row counts are unchanged — under SQL's **bag (multiset) semantics** projection narrows tuples without removing them. (In *pure* relational algebra π is set-valued and implicitly dedupes, which would reduce cardinality; SQL only dedupes on explicit `DISTINCT`. Worth preempting, since a pedantic interviewer will raise it.) The win is in *width*: the hash table built on users holds 2 columns instead of 6, roughly a 3× reduction in hash-table memory. **This is why cardinality alone is an insufficient cost metric, and a good thing to say out loud in an interview.**

**Correctness condition:** a column may be pruned only if no ancestor references it — including join conditions, ORDER BY, GROUP BY, and HAVING, not just the SELECT list. Computing requirements top-down as a union over *all* ancestor expressions is what makes this safe.

### Stage 7 — Logical → Physical Plan

| Logical | Physical chosen | Reasoning recorded |
|---|---|---|
| Scan | `SeqScan` | no index metadata in catalog v1 |
| Filter | `FilterExec` | per-tuple predicate evaluation |
| Project | `ProjectExec` | column reordering, no computation |
| Join | `HashJoin` (build on users) | equijoin + smaller side fits memory; build on the 10,000-row side, probe with 120,000 |

Nested loop was rejected and the rejection is recorded: estimated cost ≈ 45,000,000 versus ≈ 7,500 for hash join, because without an index the inner relation is rescanned per outer tuple.

```
PhysicalPlan
└── ProjectExec [u.name, o.amount]                startup 325    total 7,525
    └── HashJoin (build:users, probe:orders)      startup 325    total 7,525
        ├── [build] ProjectExec [id, name]        startup   0    total   400
        │   └── SeqScan users                     startup   0    total   200
        └── [probe] FilterExec [amount > 100]     startup   0    total 4,500
            └── ProjectExec [user_id, amount]     startup   0    total 4,200
                └── SeqScan orders                startup   0    total 4,000
```

### Stage 8 — Cost Estimation

Constants (PostgreSQL-inspired, deliberately simple):
```
seq_page_cost = 1.0    cpu_tuple_cost = 0.01    cpu_operator_cost = 0.0025
tuples_per_page = 100
```

```
SeqScan(users)   = (10,000/100)×1.0  + 10,000×0.01  =   200
SeqScan(orders)  = (200,000/100)×1.0 + 200,000×0.01 = 4,000
Filter(orders)   = 4,000 + 200,000×0.0025           = 4,500
HashJoin startup = build_input + 10,000×(0.01+0.0025) =  325
HashJoin total   = 325 + 4,500 + 120,000×0.0125 + 120,000×0.01 ≈ 7,525
```

Side-by-side:

| | Unoptimized | Optimized |
|---|---|---|
| Rows into join | 200,000 | 120,000 |
| Join output rows | 200,000 | 120,000 |
| Final rows | 120,000 | 120,000 ✓ |
| Total cost | ≈ 9,325 | ≈ 7,525 |
| Improvement | — | **1.24×** |

**Be honest about this number.** 1.24× is real but modest, because `amount > 100` is a 60%-selective predicate — pushing down a predicate that removes only 40% of rows can't produce a dramatic win. Set `amount > 240` (selectivity 0.04) and the improvement is roughly 4×. The UI should let the user edit statistics and watch this change; that interactivity is more educational than any fixed demo, and *explaining why the win is small here* demonstrates you understand the cost model rather than having memorized a number.

### Stage 9 — Visualization payload

One JSON document carries everything: tokens, AST, RA string, logical plan, optimized plan, physical plan, and the event list. The UI renders before/after trees side by side, highlights `affectedNodes` per event, and steps through the timeline. Because node IDs are stable, node #2 visibly *moves* down the tree rather than vanishing and reappearing.

---

## 5. Repository Structure

```
query-plan-explainer/
├── README.md
├── ARCHITECTURE.md                  ← this document
├── CMakeLists.txt                   top-level, options: QPE_BUILD_WASM/TESTS/BENCH
├── .clang-format  .clang-tidy  .gitignore
├── docker-compose.yml               postgres + (optional) pg-service
│
├── core/                            ══ THE ENGINE — pure C++, no I/O ══
│   ├── CMakeLists.txt
│   ├── include/qpe/                 public headers (what api/ exposes)
│   │   ├── explain.hpp              the single entry point
│   │   └── version.hpp
│   └── src/
│       ├── common/     result.hpp  source_location.hpp  id_generator.hpp
│       ├── sql/        lexer.{hpp,cpp}  parser.{hpp,cpp}  keywords.hpp
│       ├── ast/        ast.hpp  expression.hpp  ast_printer.cpp
│       ├── catalog/    schema.hpp  statistics.hpp  catalog.{hpp,cpp}
│       ├── binder/     binder.{hpp,cpp}  scope.hpp  bound_expression.hpp
│       ├── algebra/    operators.hpp  relational_algebra_printer.cpp
│       ├── plan/       plan_node.hpp  logical_plan.{hpp,cpp}  planner.{hpp,cpp}
│       ├── opt/
│       │   ├── rule.hpp                     OptimizationRule interface
│       │   ├── optimizer.{hpp,cpp}          fixpoint driver
│       │   ├── rules/predicate_pushdown.cpp
│       │   ├── rules/projection_pruning.cpp
│       │   ├── rules/constant_folding.cpp
│       │   └── join/join_enumerator.{hpp,cpp}   DP + greedy fallback
│       ├── cost/       selectivity.cpp  cardinality.cpp  cost_model.{hpp,cpp}
│       ├── phys/       physical_plan.hpp  physical_planner.cpp
│       ├── json/       json_writer.hpp  serialize_*.cpp
│       └── api/        explain.cpp
│
├── wasm/                            ══ WASM BINDING ONLY ══
│   ├── CMakeLists.txt
│   ├── bindings.cpp                 ~30 lines of Embind. No logic.
│   └── build.sh                     emcmake wrapper
│
├── cli/                             ══ NATIVE CLI ══
│   └── main.cpp                     qpe --sql "..." --catalog f.json --format json|text
│
├── frontend/                        ══ REACT + TS ══
│   ├── package.json  vite.config.ts  tsconfig.json
│   ├── public/engine.wasm  engine.js       (build output, gitignored)
│   └── src/
│       ├── main.tsx  App.tsx
│       ├── engine/
│       │   ├── engineClient.ts      loads WASM, calls explain()
│       │   ├── schema.ts            zod schemas = the contract, validated at runtime
│       │   └── types.ts             generated/mirrored TS types
│       ├── components/
│       │   ├── SqlEditor.tsx
│       │   ├── PlanTree.tsx         d3-hierarchy layout + SVG render
│       │   ├── PlanComparison.tsx   before | after
│       │   ├── OptimizationTimeline.tsx
│       │   ├── AstView.tsx  TokenView.tsx  AlgebraView.tsx
│       │   ├── CatalogEditor.tsx    edit stats, watch costs change
│       │   └── PostgresPanel.tsx
│       ├── hooks/useEngine.ts  usePostgres.ts
│       └── lib/planLayout.ts        PlanNode JSON -> layout coords (viz-lib isolated HERE)
│
├── pg-service/                      ══ POSTGRES BRIDGE ══
│   ├── package.json
│   └── src/index.ts                 POST /api/explain -> EXPLAIN (FORMAT JSON) + ANALYZE
│                                    normalizes PG's plan into our PlanNode shape
│
├── db/
│   ├── Dockerfile
│   ├── init/01_schema.sql  02_seed.sql  03_analyze.sql
│   └── export_catalog.sql           dumps pg_stats -> our catalog.json format
│
├── tests/                           ══ C++ TESTS (GoogleTest) ══
│   ├── CMakeLists.txt
│   ├── unit/       lexer_test.cpp  parser_test.cpp  binder_test.cpp
│   │               pushdown_test.cpp  pruning_test.cpp  join_order_test.cpp
│   │               cost_model_test.cpp  cardinality_test.cpp
│   ├── golden/     queries/*.sql  expected/*.json      snapshot tests
│   └── integration/ end_to_end_test.cpp
│
├── bench/
│   ├── CMakeLists.txt
│   ├── bench_parser.cpp  bench_optimizer.cpp  bench_join_order.cpp
│   └── queries/                     generated N-way join queries
│
└── docs/
    ├── architecture.md              (symlink / copy of ARCHITECTURE.md)
    ├── sql-subset.md                THE GRAMMAR WE SUPPORT — written before coding
    ├── cost-model.md                every formula, with derivation
    ├── optimization-rules.md        each rule: precondition, transformation, proof sketch
    └── interview-notes.md           Q&A prep, honest limitations
```

**Structural decisions worth defending:**

- `core/` has zero dependencies beyond the standard library. Not GoogleTest (that's in `tests/`), not a JSON library (we hand-write a 200-line writer — we only ever *emit* JSON from C++, and a serializer is far simpler than a parser).
- `wasm/` contains bindings and nothing else. If a line of query logic appears there, the layering is broken.
- `lib/planLayout.ts` is the *only* file that touches the visualization library. Swapping d3 for something else means editing one file — this is your "plan representation independent of viz library" requirement, made structural rather than aspirational.
- `docs/sql-subset.md` is written **before** the parser. An unwritten grammar is an infinitely growing grammar.

---

## 6. API & Interface Boundaries

### 6.1 The C++ public surface

```cpp
namespace qpe {
  // Sole entry point. Never throws. Always returns valid JSON.
  std::string explain(std::string_view sql, std::string_view catalogJson);
}
```

### 6.2 WASM binding

```cpp
#include <emscripten/bind.h>
#include "qpe/explain.hpp"

EMSCRIPTEN_BINDINGS(qpe) {
    emscripten::function("explain", &qpe::explain);
}
```

That's the whole file. No classes crossing the boundary, no pointers, no manual memory management, no `_malloc`/`_free` dance in JS. Strings in, string out.

**Why strings and not structured Embind objects:** exposing C++ classes via Embind creates JS objects that must be explicitly `.delete()`-ed, because WASM has no GC integration for them. Forgetting one leaks linear memory. Every plan node exposed that way is a leak waiting to happen. A JSON string is copied into JS memory and garbage-collected normally. The serialization cost is microseconds for our plan sizes — irrelevant next to the robustness gain.

### 6.3 The JSON contract

**Engine input — catalog:**
```json
{
  "tables": [{
    "name": "users",
    "columns": [
      {"name": "id",   "type": "INTEGER", "nullable": false},
      {"name": "name", "type": "TEXT",    "nullable": false}
    ],
    "statistics": {
      "rowCount": 10000,
      "columns": {
        "id":   {"distinctCount": 10000, "nullFraction": 0.0, "min": 1, "max": 10000},
        "name": {"distinctCount": 9850,  "nullFraction": 0.0}
      }
    }
  }]
}
```

**Engine output — `ExplainResult`:**
```json
{
  "ok": true,
  "errors": [],
  "sql": "SELECT u.name, o.amount FROM users u JOIN orders o ...",
  "stages": {
    "tokens":  [{"kind":"Keyword","text":"SELECT","line":1,"column":1}],
    "ast":     { "type": "SelectStmt", "...": "..." },
    "algebra": "π_{u.name, o.amount}(σ_{o.amount > 100}(users ⋈_{u.id=o.user_id} orders))",
    "logicalPlan":   { "root": { "...PlanNode..." } },
    "optimizedPlan": { "root": { "...PlanNode..." } },
    "physicalPlan":  { "root": { "...PhysicalNode..." } }
  },
  "optimizationEvents": [ { "sequence": 1, "ruleName": "PredicatePushdown", "...": "..." } ],
  "summary": {
    "originalCost": 9325.0, "optimizedCost": 7525.0, "improvementFactor": 1.24,
    "originalRows": 120000, "optimizedRows": 120000,
    "rulesApplied": ["PredicatePushdown", "ProjectionPruning"]
  }
}
```

**The `PlanNode` wire shape** (one shape for logical, optimized, and PostgreSQL-normalized plans — this is what lets the UI render all three with one component):
```json
{
  "id": 3,
  "operator": "Join",
  "label": "Hash Join",
  "details": { "joinType": "INNER", "condition": "u.id = o.user_id" },
  "outputSchema": [{"name":"name","type":"TEXT"},{"name":"amount","type":"NUMERIC"}],
  "estimate": { "rows": 120000, "startupCost": 325.0, "totalCost": 7525.0 },
  "actual":   null,
  "children": [ /* nested PlanNode */ ]
}
```

`actual` is null for our engine and populated from EXPLAIN ANALYZE for PostgreSQL plans. Same shape, so the comparison view is a diff of two identical structures rather than two bespoke renderers.

**Error output:**
```json
{
  "ok": false,
  "errors": [{
    "stage": "parser",
    "message": "Expected column name after '.', found keyword 'FROM'",
    "location": { "line": 1, "column": 16, "length": 4 },
    "hint": "Did you mean to write a column after the table alias?"
  }],
  "stages": { "tokens": [ /* still returned! */ ] }
}
```

Partial results on failure are deliberate: if parsing fails, the token list is still useful to display, and it teaches the user where the pipeline broke.

### 6.4 Frontend contract enforcement

`frontend/src/engine/schema.ts` defines zod schemas mirroring the JSON above, and `engineClient.ts` validates every engine response through them. When the C++ output shape drifts, the failure is a clear validation error at the boundary rather than `undefined is not an object` three components deep. This is the practical mechanism behind "don't couple the frontend to C++ internals."

### 6.5 PostgreSQL boundary

```
POST /api/explain   { "sql": "SELECT ..." }
  → { "pgPlan": <PlanNode>, "pgPlanAnalyzed": <PlanNode>,
      "planningTimeMs": 0.3, "executionTimeMs": 45.2 }
```

pg-service runs `EXPLAIN (FORMAT JSON)` and `EXPLAIN (ANALYZE, FORMAT JSON)`, then **normalizes** PostgreSQL's node names into ours (`Seq Scan`→`Scan`, `Hash Join`→`Join`, `Bitmap Heap Scan`→`Scan`, etc.), preserving PG's own numbers in `estimate` and `actual`.

Normalization is lossy and that's fine — the goal is an apples-to-apples visual comparison, and the *differences* are the lesson. When PostgreSQL picks a Merge Join and we pick a Hash Join, explaining why is exactly the kind of thing that lands well in an interview.

Safety: the service only accepts single `SELECT` statements (rejects semicolons beyond the terminator, rejects DDL/DML), connects as a read-only role, and sets `statement_timeout`. It is a demo service, not a production API, and the README says so.

---

## 7. Technology Decisions

### C++17
**Why:** `std::variant`/`std::optional`/`string_view`/structured bindings make the AST and plan code substantially cleaner. Universal toolchain support including Emscripten.
**Alternative — C++20:** concepts and ranges would be pleasant, but Emscripten support for some C++20 library features lags, and this is a portfolio project where "it doesn't build on my machine" is fatal.
**Advantage:** rock-solid tooling.
**Disadvantage:** no ranges; a few more explicit loops. Worth it.

### CMake
**Why:** the only realistic option for a project building both native and WASM targets from one source tree. Emscripten ships `emcmake`.
**Alternative — Bazel/Meson:** Bazel is overkill and its Emscripten story is poor; Meson is nice but less familiar to interviewers.
**Disadvantage:** CMake is unpleasant to write. Mitigated by keeping it simple — flat targets, no custom functions.

### GoogleTest
**Why:** parameterized tests (`TEST_P`) are ideal for table-driven parser cases; death tests and rich matchers help.
**Alternative — Catch2:** header-only, simpler setup, but slower compiles at scale and weaker parameterization.
**Disadvantage:** heavier dependency. Contained in `tests/` and never linked into `core/`.

### Hand-written lexer + recursive descent / Pratt parser
**Why:** this is the *point* of the project. A generated parser means you cannot answer "how does your parser handle operator precedence?" with anything but "Bison did it."
**Alternative — Bison/ANTLR:** faster to a working parser, far better error recovery.
**Advantage of hand-writing:** total control over error messages (which are a headline feature here), no build-time codegen, and genuine understanding.
**Disadvantage:** more code, and you must implement precedence yourself. Accepted deliberately.

### Hand-written JSON writer (no nlohmann/json)
**Why:** the engine only ever *writes* JSON. A writer with correct string escaping is ~200 lines. nlohmann/json is a 25k-line header that noticeably slows compiles and adds WASM size.
**Alternative:** nlohmann/json, or RapidJSON.
**Caveat:** we *do* need to read the catalog JSON. Options: (a) a minimal recursive-descent JSON parser, ~250 lines, and you've already written a parser so it's cheap; (b) accept the catalog pre-parsed from JS. **Decision: (a)** — self-contained, and symmetric with the SQL parser.
**Disadvantage:** hand-rolled parsers have bugs. Mitigated by a focused test file with malformed-input cases.

### Emscripten
**Why:** the only mature C++→WASM toolchain, and Embind removes all the manual memory plumbing.
**Alternative — raw clang + WASI:** smaller output, but you hand-marshal every string.
**Disadvantage:** large toolchain install; opaque errors. Mitigated by pinning the version in a `.emscripten-version` file and documenting the exact build command, because "works on my machine" WASM builds are a real risk.

### React + TypeScript + Vite
**Why:** React because plan trees are naturally recursive components. TypeScript because a JSON contract this structured is unusable untyped. Vite because its WASM/asset handling is straightforward and dev-server startup is instant.
**Alternative — Svelte/Solid:** smaller and arguably nicer, but React is what the target companies use.
**Disadvantage:** React re-render cost on large trees. Irrelevant — our trees have tens of nodes.

### d3-hierarchy (only the layout module, not all of d3)
**Why:** tree layout is a solved problem (Reingold–Tilford); `d3-hierarchy` computes coordinates and nothing else — we render the SVG ourselves with React.
**Alternative — React Flow:** much more built-in (pan, zoom, edges) but heavy and it wants to own your data model, which fights the "plan representation independent of viz library" constraint. **Alternative — Cytoscape.js:** built for graphs, not trees; overkill.
**Advantage:** ~5KB, gives us numbers not DOM, so React stays in control and the animation between before/after trees is ours to define.
**Disadvantage:** we implement pan/zoom ourselves (~50 lines of SVG transform).

### CodeMirror 6
**Why:** SQL syntax highlighting and error underlining in the editor; genuinely hard to hand-roll.
**Alternative — Monaco:** better, but a very large bundle. **Alternative — plain `<textarea>`:** viable for v1 and a legitimate fallback if time is short.
**Decision:** start with `<textarea>`, upgrade to CodeMirror in Milestone 10 if time permits. Not on the critical path.

### zod
**Why:** runtime validation at the WASM boundary. TypeScript types vanish at runtime; the C++ side can't be type-checked by `tsc`.
**Alternative:** hand-written type guards, or trust the contract.
**Disadvantage:** ~12KB. Buys real debugging time.

### PostgreSQL 16 + Docker Compose
**Why:** PG's `EXPLAIN (FORMAT JSON)` is the reference implementation to compare against, and Docker makes the setup reproducible for anyone reviewing the repo.
**Alternative — SQLite:** trivial setup, but `EXPLAIN QUERY PLAN` output is far less informative and its optimizer is much simpler — a weaker comparison.
**Disadvantage:** reviewers need Docker. Mitigated by the frontend working fully without Postgres; the comparison panel simply shows "not connected."

### Deliberately rejected

| Rejected | Why |
|---|---|
| Boost | Enormous dependency for utilities C++17 already provides. |
| protobuf / flatbuffers for the WASM boundary | Our payload is small and human-readable JSON is a debugging asset here. Binary serialization is premature optimization. |
| An ORM in pg-service | We issue two raw EXPLAIN queries. |
| Redux / Zustand | Component state plus one context is sufficient. |
| A custom execution engine | Out of scope. Postgres executes; we plan. Building a half-executor would consume the entire budget. |

---

## 8. Development Plan — 10 Milestones

Each milestone ends with a **working, demoable, committed** system. No milestone leaves the repo broken.

---

### Milestone 1 — Architecture & Foundation
**Objective.** A skeleton that builds, tests, and runs end-to-end with a trivial pipeline, so every later milestone plugs into working infrastructure.

**Components.** Top-level `CMakeLists.txt` with `core`/`tests`/`cli` targets; `common/` (Result, SourceLocation, IdGenerator); the hand-written JSON writer; `api/explain.cpp` returning a stub `ExplainResult`; `cli/main.cpp`; one passing GoogleTest; `docs/sql-subset.md` with the complete target grammar in EBNF.

**Algorithms.** None. This is plumbing.

**Result.** `./qpe --sql "SELECT 1"` prints valid JSON. `ctest` passes.

**Tests.** JSON writer escaping (quotes, backslashes, newlines, unicode); `Result<T>` propagation.

**Depends on.** Nothing.

**Do not skip the grammar document.** Writing the EBNF first is what stops the parser from growing forever. Thirty minutes here saves a day in Milestone 2.

---

### Milestone 2 — SQL Lexer & Parser
**Objective.** SQL text → validated AST, with error messages that point at the problem.

**Components.** `sql/lexer.*`, `sql/parser.*`, `ast/*`, `json/serialize_ast.cpp`.

**Algorithms.**
- Lexing: single-pass character scan, one-char lookahead; case-insensitive keyword lookup via a static map.
- Statement parsing: recursive descent mirroring the EBNF.
- **Expression parsing: Pratt / precedence climbing.** Precedence table: `OR`(1) < `AND`(2) < `NOT`(3) < comparison `= != < > <= >=`(4) < `+ -`(5) < `* / %`(6) < unary(7). A single `parseExpr(minBindingPower)` loop consulting the table replaces a cascade of ~8 chained functions, one per precedence level.
  Two details that make this sound expert rather than memorized: **associativity is encoded as asymmetric binding powers** — left-associative uses `(bp, bp+1)`, right-associative `(bp+1, bp)`; and Pratt parsing unifies **prefix and infix** handling (`nud`/`led`), so adding an operator is a table entry rather than a new function.
- Error recovery: on a parse error, record it and skip to the next statement boundary so multiple errors surface per run.

**Result.** The full example query parses; AST renders as JSON; `SELECT u. FROM users u` produces `Expected column name after '.', found 'FROM' at 1:11`.

**Tests.** Table-driven: ~40 valid queries covering every grammar production; ~20 invalid queries asserting error message *and* location; precedence tests (`a OR b AND c` must parse as `a OR (b AND c)`); associativity (`a - b - c` → `(a-b)-c`); a golden-file AST snapshot per query.

**Depends on.** M1.

---

### Milestone 3 — Binder, Relational Algebra & Logical Planner
**Objective.** AST → bound AST → initial logical plan with schemas and cardinalities.

**Components.** `catalog/*`, `binder/*`, `algebra/*`, `plan/*`, `json/serialize_plan.cpp`, catalog JSON parser.

**Algorithms.**
- Scope construction and name resolution, with alias handling and ambiguity detection.
- RelationId assignment (one per FROM entry — this is what makes self-joins work).
- `RelationSet` computation as a bottom-up bitwise OR over expression trees.
- Canonical plan construction in SQL evaluation order.
- Bottom-up schema propagation.

**Result.** The example query produces the five-node plan from Section 4, Stage 5, serialized as JSON. Relational algebra string rendered.

**Tests.** Alias resolution (`u.name` ≡ `users.name`); **self-join binding** (`orders o1 JOIN orders o2` must yield distinct RelationIds); ambiguous column → error; unknown column → error with location; schema propagation through each operator; `RelationSet` correctness for compound expressions.

**Depends on.** M2.

**This is the highest-risk milestone for correctness.** Everything downstream assumes binding is right.

---

### Milestone 4 — Rule-Based Optimizer
**Objective.** Predicate pushdown and projection pruning, each emitting explanation events.

**Components.** `opt/rule.hpp`, `opt/optimizer.cpp`, `opt/rules/*`, `OptimizationEvent` serialization.

**Algorithms.**
- Rule driver: apply rules to fixpoint, capped at 20 iterations.
- **Predicate pushdown:** split the WHERE predicate into conjuncts on `AND`; for each, compute its `RelationSet`; descend while `(predRels & ~childRels) == 0`; **refuse to push into the null-supplying side of an outer join**; refuse to push through Aggregate unless every column the predicate references is a grouping key of **every** grouping set the aggregate produces (see the aggregate caveats below).
- **Projection pruning:** top-down required-column computation as the union of columns referenced by *all* ancestors (SELECT list, join conditions, WHERE, GROUP BY, ORDER BY, HAVING); insert Project nodes above scans.
- Node-ID preservation on relocation.

**Result.** The optimized plan from Section 4, Stage 6, plus a JSON event list with generated explanations.

**Tests.**
- Pushdown: single-relation predicate pushes; **`WHERE a.x > 1 OR b.y > 2` must NOT push** (spans both sides — this is the case that breaks naive implementations); conjunct splitting pushes each part independently; the four outer-join cases from Section 4 each tested separately; outer-to-inner conversion happens for null-rejecting predicates and is **refused for `IS NULL`**; pushdown through Aggregate only when the column is a grouping key of every grouping set; **no pushdown below an empty-grouping-set aggregate**.

**Aggregate caveats worth stating explicitly**, because the simple rule is insufficient:
- With `GROUPING SETS` / `CUBE` / `ROLLUP`, a column may be a grouping key in some sets and NULL-substituted in others. The predicate's columns must appear in *every* grouping set. Apache Calcite carries a fix for precisely this (CALCITE-7779).
- An aggregate with **no** grouping columns emits exactly one row even on empty input (`SELECT COUNT(*) FROM t` returns 0, not nothing). Pushing any filter below it can turn one row into zero. Presto PR #11297 fixes this exact bug.
- The payoff corollary: **HAVING predicates referencing only grouping keys can be demoted to WHERE**, and then pushed normally.
- Pruning: unused columns removed; join-condition columns retained; ORDER BY columns retained even when not in SELECT.
- **Invariant test (most important): optimized output schema and estimated cardinality equal the unoptimized ones for every test query.** An optimizer that changes results is worse than no optimizer.
- Fixpoint termination on adversarial plans.

**Depends on.** M3.

---

### Milestone 5 — Join Order Optimizer
**Objective.** Cost-based reordering of inner joins.

**Components.** `opt/join/join_enumerator.*`; optimizer driver extended to run cost-based rules after heuristic ones.

**Algorithms.**
- Extract the maximal connected inner-join subtree into a set of relations plus a set of join predicates.
- Build a join graph; identify connected subsets.
- **Selinger-style bottom-up DP over subsets (the DPsub formulation)**: `bestPlan[S]` for each relation subset `S`, built by combining `bestPlan[L]` and `bestPlan[S\L]` over all splits.
  **Complexity, stated precisely:** the DP table has `2ⁿ` entries; the *split enumeration* costs `Σₖ C(n,k)·2ᵏ = 3ⁿ` by the binomial theorem — 59,049 at n=10, instant. Keep those two numbers distinct; conflating them is a common error. The naive **DPsize** formulation is `O(4ⁿ)`; **DPsub** is `O(3ⁿ)`. The `3ⁿ` bound is worst-case (clique query graphs); for chain queries DPccp achieves `O(n³)`. PostgreSQL switches to GEQO, a genetic algorithm, above `geqo_threshold` (default 12). We cap at 10 relations.
- **Greedy fallback beyond the cap:** repeatedly join the pair with the smallest estimated result, `O(n³)`.
- Cartesian products avoided unless the graph is disconnected.

**Result.** For a 4-way join with skewed table sizes, the optimizer reorders to join small relations first, with an event explaining the cost difference.

**Tests.** A 3-way join with a known-optimal order; left-deep vs bushy comparison; DP and greedy agree on small inputs; the cap triggers correctly at 11 relations; disconnected graph handled; **output cardinality is order-invariant** (reordering must not change the result size).

**Depends on.** M4, M6's cost model. **Sequencing note:** implement a minimal cardinality estimator (Milestone 6's first half) *before* this, since DP is meaningless without one. In practice M5 and M6 interleave.

---

### Milestone 6 — Cost & Cardinality Engine
**Objective.** Defensible estimates for every operator.

**Components.** `cost/selectivity.cpp`, `cost/cardinality.cpp`, `cost/cost_model.cpp`.

**Algorithms.**
- **Selectivity** (Selinger / System R formulas — these are what PostgreSQL falls back to *when statistics are unavailable*, not what it primarily does; see the cost-model caveats): equality `1/NDV`; range `(max−value)/(max−min)` **clamped to [0,1]** for out-of-range constants; `AND` → `s₁·s₂` (independence assumption, documented as a known weakness); `OR` → `s₁+s₂−s₁·s₂` (inclusion–exclusion under independence, equivalently `1−(1−s₁)(1−s₂)` — better than the cruder `min(s₁+s₂, 1)` some texts use); `NOT` → `1−s−nullFraction`, since SQL's three-valued logic means `NOT p` does not select rows where p is UNKNOWN; unknown predicate → 0.1 default. System R's historical fallback for inequalities was the magic constant 1/3.
- **Join cardinality:** `|R|·|S|/max(NDV(R.a), NDV(S.b))` for equijoins; `|R|·|S|·0.1` otherwise.
  **Why `max` and not `min` — expect this follow-up.** Under the *containment of value sets* assumption, each R tuple joins with `|S|/NDV(S.b)` S tuples on average, giving `|R|·|S|/NDV(S.b)`; by symmetry the other side gives `|R|·|S|/NDV(R.a)`. The two disagree, and the convention is to take the **more conservative (smaller) estimate**, which means dividing by the **larger** NDV. Using `min` would systematically overestimate. PostgreSQL's real `eqjoinsel` does better still by matching MCV lists on both sides and applying this formula only to the non-MCV remainder.
- **Aggregate cardinality:** product of grouping-column NDVs, capped at input rows.
- **Costs:** SeqScan `pages·seq_page_cost + rows·cpu_tuple_cost`; Filter adds `rows·cpu_operator_cost`; HashJoin `build + probe + rows·cpu_tuple_cost` with startup = build cost; NestedLoop `outer + outer_rows·inner_cost`; Sort `2·cpu_operator_cost·rows·log₂(rows)` — the factor of 2 matches PostgreSQL's `cost_sort`, whose default `comparison_cost` is `2.0 × cpu_operator_cost` — with the **entire cost charged as startup**, because sort is a blocking operator: nothing can be emitted until the last input row is consumed. **This is why `LIMIT` cannot cheapen a sort the way it cheapens a scan**, which is a good concrete answer to "why split startup from total?" (Real PostgreSQL switches to an external merge model beyond `work_mem`; we assume in-memory.)

**Result.** Every plan node carries `{rows, startupCost, totalCost}`; `summary.improvementFactor` computed.

**Tests.** Each selectivity formula against hand-computed values; boundary cases (value below min → 1.0, above max → 0.0, NDV=0, empty table); monotonicity (a more selective predicate never increases estimated rows); startup ≤ total for every operator; cost ordering matches intuition on known cases.

**Depends on.** M3 (catalog), M4 (plan structure).

**Document the independence assumption honestly.** `WHERE city='NYC' AND state='NY'` is badly *under*estimated under independence: city functionally determines state, so the true selectivity is `sel(city='NYC')`, but the model computes `sel(city)·sel(state)`.

This is the PostgreSQL documentation's own worked example. For `(Washington, DC)` in their `zipcodes` table, the actual frequency is **0.35%** against an independence-computed **0.0027%** — a ~130× underestimate. Underestimated cardinality makes the planner choose a nested loop where a hash join was correct, which is how a query goes from seconds to hours. PostgreSQL's fix is opt-in multivariate statistics: `CREATE STATISTICS ... (dependencies, mcv) ON city, state FROM zipcodes`.

Knowing and naming your model's failure mode — with a real number attached — is what a senior engineer does, and it's an excellent thing to volunteer in an interview.

---

### Milestone 7 — PostgreSQL + WebAssembly Integration
**Objective.** Engine runs in the browser; Postgres comparison available.

**Components.** `wasm/bindings.cpp`, `wasm/build.sh`, `docker-compose.yml`, `db/init/*`, `pg-service/src/index.ts`, `frontend/src/engine/engineClient.ts`.

**Algorithms.** PostgreSQL plan normalization: recursive walk of PG's `FORMAT JSON` output mapping node types into our `PlanNode` shape. The exact key names, since guessing them wastes an afternoon:
- Top level is an **array**; index `[0]` first.
- That object has **`"Plan"`** (singular) holding the root, plus `"Planning Time"` / `"Execution Time"` siblings under ANALYZE.
- Each node has **`"Node Type"`** (two words, title case). Children live in **`"Plans"`** (plural, an array) which is **absent on leaf nodes** — handle absence, don't assume an empty array.
- Costs: `"Startup Cost"`, `"Total Cost"`, `"Plan Rows"`, `"Plan Width"`; with ANALYZE also `"Actual Startup Time"`, `"Actual Total Time"`, `"Actual Rows"`, `"Actual Loops"`.
- `"Join Type"` is `"Inner"`/`"Left"`/`"Full"`/`"Right"`/`"Semi"`/`"Anti"`. **`"Parent Relationship"`** (`"Outer"`/`"Inner"`) is what tells build side from probe side.
- Two gotchas: `"Nested Loop"` has no `"Join"` suffix unlike `"Hash Join"`/`"Merge Join"`; and `"Hash Join"` has an intermediate `"Hash"` child wrapping the build side, so PG's tree is deeper than the logical join tree.

**Result.** `explain()` callable from browser JS; `docker compose up` gives a seeded database; `/api/explain` returns normalized PG plans; `db/export_catalog.sql` generates a catalog from real `pg_stats`.

**Tests.** WASM smoke test in Node (`node test-wasm.js` asserting identical output to the native CLI for the same input — **this catches WASM-specific bugs like differing `size_t` width**); pg-service integration tests against a Dockerized PG; normalization tests on captured PG plan JSON fixtures.

**Depends on.** M4 (something worth exposing).

**Budget a full day for Emscripten.** It is the most likely place to lose time to environment problems rather than logic.

---

### Milestone 8 — React UI + Interactive Visualization
**Objective.** The product surface.

**Components.** All of `frontend/src/`.

**Algorithms.** Reingold–Tilford tree layout via `d3-hierarchy`; before/after node matching by stable ID; SVG transform-based pan/zoom.

**Result.** Type a query → see tokens, AST, algebra, both plans side by side, physical plan, the optimization timeline with per-step explanations, and PG's plan when connected. Editing catalog statistics re-runs the engine live.

**Tests.** Vitest component tests for PlanTree rendering from fixture JSON; zod schema validation tests; a snapshot of the rendered tree structure.

**Depends on.** M7.

---

### Milestone 9 — Testing & Benchmarking
**Objective.** Evidence of engineering rigor.

**Components.** `tests/golden/`, `tests/integration/`, `bench/*`, CI workflow.

**Algorithms.** Golden-file snapshot testing with an `--update-golden` flag; query generation for N-way joins.

**Result.** 100+ tests; a benchmark table (parse time vs query length, optimization time vs join count, DP vs greedy crossover); GitHub Actions running build + tests on every push.

**Tests.** The infrastructure itself: coverage report; a deliberately mutated rule must fail at least one test (this validates that your tests actually have teeth).

**Depends on.** M4–M6.

---

### Milestone 10 — Production Polish & Interview Hardening
**Objective.** Make it defensible and presentable.

**Components.** `README.md` with architecture diagram and GIF; `docs/interview-notes.md`; `docs/cost-model.md`; error-message polish; CodeMirror upgrade if time allows.

**Result.** A repo a reviewer can understand in five minutes and you can discuss for forty.

**`docs/interview-notes.md` should contain**, written out in full:
- Why binding must precede optimization
- The four outer-join pushdown cases, and why ON-clause and WHERE-clause predicates push to *opposite* sides
- Why outer-to-inner conversion requires a null-rejecting predicate, and why `IS NULL` breaks it
- Why nothing pushes below an empty-grouping-set aggregate
- Why `RelationSet` is a bitset
- Why the independence assumption breaks on correlated columns (with the ~130× PostgreSQL zipcodes number)
- Why equijoin cardinality divides by max(NDV) rather than min(NDV)
- Where our estimates diverge from PostgreSQL's, and why: PG has per-column **histograms** and **MCV lists** (in `pg_statistic`, visible through `pg_stats`, sized by `default_statistics_target`, default 100), and *optionally* **multivariate statistics** — note these are opt-in, collected only when a DBA runs `CREATE STATISTICS`, so PostgreSQL does not automatically account for column correlation either
- What you would build next and why

**Depends on.** Everything.

---

## 9. Testing Strategy

### Layers

| Layer | Tool | What it proves | Count |
|---|---|---|---|
| Unit — lexer | GoogleTest | Every token kind, locations, edge cases | ~25 |
| Unit — parser | GoogleTest `TEST_P` | Grammar coverage, precedence, error messages | ~60 |
| Unit — binder | GoogleTest | Aliases, self-joins, ambiguity, type errors | ~25 |
| Unit — rules | GoogleTest | Each rule's precondition and transformation | ~40 |
| Unit — cost | GoogleTest | Every formula against hand-computed values | ~30 |
| Property/invariant | GoogleTest | Optimization preserves schema and cardinality | ~10 |
| Golden snapshot | Custom | Full-pipeline JSON per query | ~30 |
| Integration | GoogleTest | SQL string → final JSON | ~15 |
| WASM parity | Node | WASM output ≡ native output | ~10 |
| Frontend | Vitest + RTL | Components render from fixtures | ~20 |
| E2E | Playwright | Type query → see plan | ~5 |
| Benchmark | Google Benchmark | Performance characteristics | ~6 |

### The invariant tests matter most

```
For every test query Q and catalog C:
  schema(optimize(plan(Q,C)))      == schema(plan(Q,C))
  cardinality(optimize(plan(Q,C))) == cardinality(plan(Q,C))
  optimize(optimize(P))            == optimize(P)        // idempotence
  optimize terminates within 20 iterations
```

These catch the class of bug that unit tests miss: a rule that is individually correct but wrong in combination with another.

### The adversarial test list

Write these *first*, before the implementations they target. Each corresponds to a real failure mode:

```sql
-- pushdown must NOT happen (predicate spans both relations)
SELECT * FROM a JOIN b ON a.id=b.a_id WHERE a.x > 1 OR b.y > 2;

-- WHERE on null-supplying side: must NOT push, but SHOULD convert to inner join
SELECT * FROM a LEFT JOIN b ON a.id=b.a_id WHERE b.y > 2;

-- IS NULL is NOT null-rejecting: must NOT convert to inner join (anti-join idiom)
SELECT * FROM a LEFT JOIN b ON a.id=b.a_id WHERE b.y IS NULL;

-- WHERE on preserved side of LEFT JOIN: pushing IS valid
SELECT * FROM a LEFT JOIN b ON a.id=b.a_id WHERE a.x > 1;

-- ON-clause predicate on null-supplying side: pushing IS valid
SELECT * FROM a LEFT JOIN b ON a.id=b.a_id AND b.y > 2;

-- empty grouping set: nothing may be pushed below it
SELECT COUNT(*) FROM orders;

-- self-join: aliases must bind to distinct relations
SELECT o1.amount FROM orders o1 JOIN orders o2 ON o1.user_id=o2.user_id;

-- pruning must keep ORDER BY columns not in SELECT
SELECT name FROM users ORDER BY created_at;

-- pruning must keep join-condition columns
SELECT u.name FROM users u JOIN orders o ON u.id=o.user_id;

-- pushdown through aggregate: only on grouping keys
SELECT user_id, SUM(amount) FROM orders GROUP BY user_id HAVING SUM(amount) > 100;

-- ambiguous column must error
SELECT name FROM users, accounts;

-- precedence
SELECT * FROM t WHERE a = 1 OR b = 2 AND c = 3;   -- => a=1 OR (b=2 AND c=3)
```

### CI

GitHub Actions: build native → run ctest → build WASM → run WASM parity test → build frontend → run vitest. Fail on any step. Green badge in the README.

---

## 10. Technical Risks

| # | Risk | Severity | Mitigation |
|---|---|---|---|
| 1 | **SQL parsing scope creep** — SQL is effectively unbounded; subqueries, CTEs, window functions all beckon | High | Freeze the grammar in `docs/sql-subset.md` at Milestone 1 and treat it as a contract. Anything outside it returns a clear "unsupported" error, not a crash. **A well-defined subset is a design decision to state proudly, not a limitation to apologize for.** |
| 2 | **AST design churn** — discovering mid-project that the AST can't express something | Medium | Write the AST *after* the EBNF, so every production has a node. Use `variant` over inheritance so adding a kind is a compile error at every switch — the compiler finds all the places to update. |
| 3 | **Schema propagation bugs** — wrong schema after an optimization | High | Cache schemas on nodes, recompute through one centralized helper on every mutation, and assert schema equality before/after optimization in tests. This is the invariant test above. |
| 4 | **Predicate pushdown correctness** — outer joins, aggregates, disjunctions | **Highest** | Bitset `RelationSet` makes the core check one line. Explicit join-type guard. Write the negative tests before the rule. Document the proof sketch in `docs/optimization-rules.md`. |
| 5 | **Projection pruning correctness** — dropping a column some ancestor needs | High | Compute required columns as a union over *all* ancestor expression sources, never just the SELECT list. Test with ORDER BY and join-condition columns absent from SELECT. |
| 6 | **Join ordering blowup** — `O(3^n)` DP | Medium | Hard cap at 10 relations (59,049 splits — instant), greedy `O(n³)` fallback beyond. Benchmark the crossover and put the graph in the README. |
| 7 | **Cardinality estimation error compounding** — errors multiply through join levels | Medium | Accept it; this is a real database problem, not a flaw in your implementation. Document the independence assumption. Add a UI feature comparing our estimate against PG's `EXPLAIN ANALYZE` actuals — **turning the weakness into the most educational feature in the product.** |
| 8 | **Cost model is not real** — our numbers don't predict wall-clock time | Medium | Be explicit in README and UI that costs are relative, unitless, and educational. Never claim milliseconds. The PG comparison panel makes the gap visible and honest. |
| 9 | **C++ ↔ WASM serialization** — memory leaks, type mismatches, opaque build errors | Medium | Strings only across the boundary; no Embind class instances. Pin the Emscripten version. The WASM-vs-native parity test catches width/endianness surprises. Budget a full day. |
| 10 | **PostgreSQL integration fragility** — Docker, connection failures, plan format drift | Low | The app must work fully without Postgres; the comparison panel degrades to "not connected." Pin the PG major version. Store captured plan JSON as test fixtures so normalization tests don't need a live database. |
| 11 | **Visualizing changing plans** — before/after diffs are confusing if nodes jump around | Medium | Stable node IDs (designed in from Section 3.5). Animate transitions rather than swapping trees. Step through the timeline one event at a time rather than showing only the final state. |
| 12 | **Time overrun** | **Highest, given a 3-day target** | The Milestone 1–4 core in Section 11. Ship a complete small thing. |

---

## 11. The 3-Day Interview-Ready Core

Given a 3-day budget, build **Milestones 1–4 plus a text plan printer**. Skip WASM, Postgres, and React entirely for now.

### Day 1 — Foundation + Lexer + Parser
CMake skeleton, `common/`, JSON writer, one test. `docs/sql-subset.md` EBNF (30 min, non-negotiable). Lexer with locations, fully tested. Recursive-descent statement parser, Pratt expression parser, AST, error messages with carets.
**End state:** `qpe --sql "SELECT u.name FROM users u WHERE u.id > 5"` prints an AST.

### Day 2 — Binder + Logical Planner
Catalog from JSON. Binder with scopes, aliases, RelationIds, `RelationSet`. Ambiguity and unknown-column errors. Canonical logical plan with bottom-up schema propagation. Simple cardinality (equality + range selectivity only).
**End state:** the example query prints the five-node plan with row estimates.

### Day 3 — Optimizer + Explanations + Polish
Rule interface and fixpoint driver. Predicate pushdown **with the outer-join guard and the OR negative test**. Projection pruning. `OptimizationEvent` with generated reasons. Before/after text trees side by side. The invariant test. README with a terminal-output example.
**End state:** a CLI that shows the transformation and explains it.

### What this gets you in an interview

You can confidently discuss: lexing, recursive descent vs Pratt parsing, AST design, name binding and why it precedes optimization, SQL → relational algebra, logical plans, predicate pushdown *including when it's invalid*, projection pruning, selectivity estimation, and the independence assumption's failure mode.

You cannot yet discuss: WASM, PG comparison, or cost-based join ordering. **Say so plainly** — "the join-order DP is next; I've specified it but haven't implemented it" is a strong answer that shows planning. Claiming something you haven't built is the one thing that actually damages you.

### What to say when asked "is it finished?"

> "It's a working subset. The parser, binder, logical planner and rule-based optimizer are complete and tested — including the cases where pushdown is *invalid*, which is where most implementations get it wrong. Join-order DP and the WASM/React frontend are specified in my architecture doc and are the next two milestones."

That answer is better than a finished-looking system you can't defend.

---

## Architecture Decisions We Are Locking In

These do not change in later milestones without an explicit, documented revision of this file.

1. **The C++ engine is pure.** No I/O, no sockets, no filesystem, no global mutable state. Catalog data is passed in by the caller.
2. **One public function: `explain(sql, catalogJson) → jsonString`.** The engine is stateless; every call is independent.
3. **Only strings cross the WASM boundary.** No Embind class instances, no raw pointers, no manual memory management in JS.
4. **Binding is a mandatory, separate phase between parsing and planning.** No optimizer rule ever resolves a name or inspects an alias string.
5. **`RelationSet` is a 64-bit bitset.** It is the basis of pushdown validity and join-order DP enumeration.
6. **Plan node IDs are stable across optimization.** Rules preserve IDs when relocating nodes and mint new IDs only for genuinely new nodes.
7. **Output schema and `RelationSet` are cached on plan nodes**, recomputed through one centralized helper after any mutation.
8. **Expressions are tagged unions (`variant`), not a virtual class hierarchy.**
9. **Optimization must preserve output schema and estimated cardinality.** Enforced by an invariant test on every query in the suite.
10. **Every transformation emits an `OptimizationEvent` with a structurally generated reason.** No hardcoded explanation strings.
11. **The supported SQL subset is frozen in `docs/sql-subset.md`.** Unsupported constructs produce a clear error, never a crash or silent misparse.
12. **Heuristic rules run to fixpoint first; cost-based join reordering runs after**, with an iteration cap of 20.
13. **PostgreSQL is never consulted for optimization decisions.** It executes queries, supplies real statistics, and provides a plan to compare against. Our optimizer is ours.
14. **The frontend never sees C++ internals.** It consumes the JSON contract, validated by zod at the boundary.
15. **The visualization library is confined to `frontend/src/lib/planLayout.ts`.** No other file imports d3.
16. **`core/` depends on the C++ standard library and nothing else.** Test and binding dependencies live outside it.
17. **The application must function with Postgres unavailable.** The comparison panel degrades; nothing else does.
18. **Costs are unitless and relative.** We never present them as time, and the README says so.
19. **Negative tests are written before the rule they constrain.** The OR-spanning-both-sides case, the four outer-join cases, and the `IS NULL` anti-join case exist before pushdown does.
20. **Outer-join pushdown follows the four-case table in Section 4**, not a blanket refusal. Outer-to-inner conversion requires a demonstrably null-rejecting predicate; when null-rejection cannot be proven, we do not convert.
21. **Selectivity formulas are documented as Selinger/System R fallbacks, not as "what PostgreSQL does."** The README and UI state that our estimates are educational and that PostgreSQL uses histograms and MCV lists.
22. **Every milestone ends with a building, passing, committed repository.**

---

*End of architecture document.*
