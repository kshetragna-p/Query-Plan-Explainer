# Statistics, estimation and the cost model

*Part of the Query Plan Explainer internals. [Back to the README](../../README.md) · [Architecture](../../ARCHITECTURE.md)*

---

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
