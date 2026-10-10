# Projection and column pruning

*Part of the Query Plan Explainer internals. [Back to the README](../../README.md) · [Architecture](../../ARCHITECTURE.md)*

---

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
