# Predicate pushdown

*Part of the Query Plan Explainer internals. [Back to the README](../../README.md) · [Architecture](../../ARCHITECTURE.md)*

---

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
