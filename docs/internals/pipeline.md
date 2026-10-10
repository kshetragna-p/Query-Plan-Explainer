# The query representation pipeline

*Part of the Query Plan Explainer internals. [Back to the README](../../README.md) · [Architecture](../../ARCHITECTURE.md)*

---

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
