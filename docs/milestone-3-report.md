# Milestone 3 — Completion Record

**Status:** Complete. 232/232 tests passing (122 from Milestone 2, 110 new).
**Date:** 2026-09-18

## Pipeline stage reached

```
SQL ──▶ Lexer ──▶ Tokens ──▶ Parser ──▶ AST ──▶ Binder ──▶ Bound query
                                                              │
                                    ┌─────────────────────────┴───────────┐
                                    ▼                                     ▼
                          Relational Algebra                      Logical Plan
```

Next: Milestone 4 (predicate pushdown + projection pruning).

## The one design decision that mattered

The milestone brief asked for two separate representations — a relational
algebra layer and a logical plan layer, kept strictly apart. The locked
architecture (Decision 4, §2.2, §3.5) specified `AST → Bound AST → LogicalPlan`
with a single `PlanNode` type and no separate RA class tree.

Reconciled rather than silently picking one:

- Two parallel operator class hierarchies (`RASelection` *and* `LogicalFilter`
  with identical fields) would be duplication, not separation — every future
  change would touch both, and "what does your RA layer do that the plan
  doesn't?" would have no good answer.
- But RA and logical plans *are* genuinely different concepts, and the
  difference is worth being able to state.

What was built: three real stages — `binder/` (mandatory, per Decision 4),
`algebra/` (a thin RA expression + notation renderer: operator and operands
only), and `plan/` (nodes with IDs, schemas, RelationSet, cost slots). Both
representations are separately testable, with no duplicated hierarchy.

The distinction, stated for the interview:

| | Relational algebra | Logical plan |
|---|---|---|
| What it is | A mathematical expression | An operator tree a system manipulates |
| Carries | Operator + operands only | + node IDs, schema, RelationSet, cost |
| Equality | Denotes the same relation | Trees match node for node |
| Job | Proves a rewrite is sound | *Is* the thing being rewritten |

## Files created

| Path | Purpose |
|---|---|
| `core/src/catalog/types.{hpp,cpp}` | `DataType`, numeric widening rules |
| `core/src/catalog/schema.{hpp,cpp}` | `RelationId`, `RelationSet`, `SchemaColumn`, `Schema`, `Catalog` |
| `core/src/binder/bound_expression.{hpp,cpp}` | Resolved expression tree, aggregates |
| `core/src/binder/scope.{hpp,cpp}` | Name resolution, ambiguity detection |
| `core/src/binder/binder.{hpp,cpp}` | AST → BoundQuery, type inference, semantic checks |
| `core/src/algebra/operators.{hpp,cpp}` | RA operator vocabulary + symbols |
| `core/src/algebra/relational_expr.{hpp,cpp}` | RA expression + notation renderer |
| `core/src/plan/plan_node.{hpp,cpp}` | `PlanNode`, `LogicalPlan`, schema propagation |
| `core/src/plan/planner.{hpp,cpp}` | BoundQuery → RA and → LogicalPlan |
| `core/src/plan/plan_printer.{hpp,cpp}` | Deterministic tree printer |
| `core/src/json/serialize_plan.{hpp,cpp}` | RA + plan JSON |
| `tests/unit/{plan_helpers.hpp,binder_test,planner_test,serialize_plan_test}.cpp` | 110 tests |

**Modified:** `cli/main.cpp` (new stages/flags), `core/CMakeLists.txt`,
`tests/CMakeLists.txt`, `README.md`. **No Milestone 2 source file was changed** —
the M2 AST was reused as-is.

## Operators implemented

**Relational algebra:** TableScan, Selection (σ), Projection (π), Join (⋈),
Aggregate (γ), Sort (τ), Limit.

**Logical plan:** LogicalScan, LogicalFilter, LogicalProject, LogicalJoin,
LogicalAggregate, LogicalSort, LogicalLimit.

Sort and Limit are noted in code as *not* classical relational algebra —
classical RA is set-based, so it has no ordering or row cap. SQL is bag-based
with optional ordering, so real systems extend the algebra. Same reason SQL's π
does not deduplicate.

## Schema representation

`CatalogColumn` (a table's definition) is deliberately distinct from
`SchemaColumn` (what an operator emits). A `SchemaColumn` carries
`{relation, columnIndex, name, qualifier, type, nullable, derived, outputAlias}`.

Carrying `relation` + `columnIndex` rather than a name string is what lets
Milestone 4's projection pruning ask "is *this exact* column still needed?" —
a question string matching cannot answer in a self-join.

Propagation rules: Scan reads the catalog; Filter/Sort/Limit pass the schema
through unchanged (they remove rows, never columns); Join concatenates left then
right; Project and Aggregate define their own.

## Column resolution

- Qualified `q.c` matches the relation aliased `q`.
- **An explicit alias hides the table name** — `SELECT users.name FROM users u`
  is an error, matching PostgreSQL. Allowing both would re-introduce exactly the
  ambiguity an alias exists to remove.
- Unqualified `c` searches all relations: 0 matches → unknown column,
  ≥2 → ambiguous, with a hint naming the candidates.
- One `RelationId` per *table reference*, so `orders o1 JOIN orders o2` yields
  R0 and R1.

Errors detected: unknown column, unknown table, unknown alias, ambiguous column,
duplicate alias, type mismatches, non-boolean WHERE/ON/NOT, aggregates in
WHERE/GROUP BY, nested aggregates, `SUM(*)`, non-numeric SUM/AVG, and
"column must appear in the GROUP BY clause".

## `RelationSet` — the Milestone 4 foundation

Computed once in the binder as a bottom-up union: a column ref contributes its
own relation, every other node ORs its children. Cached on plan nodes too.

This is what makes pushdown validity a one-line test. Verified by tests:
`o.amount > 100` → `{R1}` (pushable); `u.age > 1 OR o.amount > 2` → `{R0,R1}`
(not pushable to either side); `u.age > 1 AND o.amount > 2` → top `{R0,R1}` but
each conjunct `{R0}` / `{R1}` (splittable).

## Tests — 110 new, 232 total

| Suite | Count | Covers |
|---|---|---|
| Binder | 54 | resolution, aliases, self-joins, ambiguity, types, aggregates, RelationSet |
| Planner | 39 | plan structure, clause order, schema propagation, node IDs, RA rendering |
| PlanJson / AlgebraJson | 17 | contract shape, no C++ leakage |

Assertions are structural — operator-type spines, child counts, schema contents —
not string matching, except where the printed form *is* the contract.

Three tests specifically guard against premature optimization:
`FilterIsNotPushedDown`, `ScanEmitsEveryColumnNoPruning`,
`JoinOrderMatchesWrittenOrder`.

## Build/test results

Clean build, zero warnings, `-Wall -Wextra -Werror=switch`. 232/232 via ctest.
Clean under AddressSanitizer, UndefinedBehaviorSanitizer and Valgrind
(0 leaks, 0 errors). 20-way joins and 300-conjunct predicates handled; the
64-relation limit produces a clear error rather than corrupting the bitset.

## Known limitations

1. **No function catalog.** Any `identifier(args)` binds as a scalar function
   with `Unknown` type. Arity and signature checking needs a catalog — M6.
2. **Catalog is a hardcoded fixture.** JSON loading arrives with M7's WASM
   boundary, which is the first thing that actually needs it.
3. **No HAVING.** Parser-level gap from M2; the binder has the error message
   ready.
4. **Outer joins parse-blocked.** `JoinType` carries the variants; M2's parser
   accepts only INNER until M4 implements the four-case pushdown table.
5. **No subqueries or CTEs.** `Scope` has no parent pointer yet; adding nesting
   is additive.
6. **Correlated/duplicate output names are not diagnosed.** `SELECT id, id FROM t`
   produces two columns named `id`.
7. **Aggregate validation uses printed-form comparison** for grouping-key
   matching. Correct for our expression vocabulary; a structural comparator
   would be more robust if expressions grow.
8. **`NULL` typing is permissive.** NULL binds as `Unknown` and compares with
   anything, rather than implementing full three-valued-logic typing.

## How Milestone 4 consumes this

Everything pushdown needs is already computed and cached:

- `BoundExpression::relations` and `PlanNode::relations` — the validity test is
  `relationSetSubsetOf(pred->relations, child->relations)`.
- Conjunct splitting: walk `BinaryOp` with `binaryOp == And`; each child already
  carries its own RelationSet.
- `PlanNode::id` is stable and `LogicalPlan::nextNodeId()` hands out
  collision-free IDs for genuinely new nodes.
- `PlanNode::recomputeDerivedFields()` is the single centralized place to fix
  schema and RelationSet after a rule mutates the tree.
- `LogicalAggregate` keeps `groupingKeys` separate from `aggregates`, which is
  exactly what the "push below aggregate only on grouping keys" check needs.
  An empty `groupingKeys` with non-empty `aggregates` is the empty-grouping-set
  case that must never be pushed below.
- `PlanEstimates` slots exist and are null, so M6 fills them without reshaping
  the node or the JSON contract.

The three anti-optimization tests should be *inverted* in M4 — they currently
assert the filter stays put, and M4's job is to move it.
