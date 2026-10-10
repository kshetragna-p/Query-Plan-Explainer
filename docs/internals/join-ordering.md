# Join-order optimization

*Part of the Query Plan Explainer internals. [Back to the README](../../README.md) · [Architecture](../../ARCHITECTURE.md)*

---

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
