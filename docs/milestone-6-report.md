# Milestone 6 — Completion Record: Cardinality Estimation, Cost Model & Physical Planning

**Scope delivered:** an external statistics layer, selectivity estimation,
cardinality propagation, a configurable cost model, physical operators, and
cost-based physical planning — with join ordering from Milestone 5 now ranked by
the same cost model.

**Scope explicitly not delivered:** PostgreSQL, `EXPLAIN ANALYZE`, actual row
counts, WebAssembly, React.

**Statement up front, because it is the one that matters:** this milestone produces
**estimates in cost units**, not measurements. Nothing has been executed. The units
are internal to this model and are not comparable with PostgreSQL's cost numbers or
with any measure of time. Every number the system prints says so, and §11 is about
nothing else.

---

## 1. Files

### Added

| File | Lines | Purpose |
|---|---|---|
| `core/src/stats/statistics.hpp/.cpp` | 300 | `ColumnStatistics`, `TableStatistics`, `DatabaseStatistics`, `StatisticsCatalog` interface, in-memory and empty implementations, fixture, renderer |
| `core/src/stats/statistics_json.hpp/.cpp` | 230 | Load and write statistics JSON, with validation |
| `core/src/json/json_value.hpp` | 80 | `JsonValue` tagged union with typed optional accessors |
| `core/src/json/json_parser.cpp` | 310 | Recursive-descent JSON parser with depth cap and located diagnostics |
| `core/src/cost/estimate.hpp` | 80 | `EstimateConfidence`, `CardinalityEstimate`, `CostEstimate`, `CostComponent` |
| `core/src/cost/selectivity.hpp/.cpp` | 480 | `EstimationConfig` (documented defaults), `SelectivityEstimator` |
| `core/src/cost/cardinality_estimator.hpp/.cpp` | 320 | Per-operator cardinality rules and propagation |
| `core/src/cost/cost_model.hpp/.cpp` | 400 | `CostModelConfig` and every cost formula |
| `core/src/cost/statistics_cost_estimator.hpp/.cpp` | 260 | The real `CostEstimator`: composes the two above |
| `core/src/physical/physical_node.hpp/.cpp` | 480 | `PhysicalOperatorType`, `PhysicalNode`, `PhysicalPlan`, tree and breakdown renderers |
| `core/src/physical/physical_planner.hpp/.cpp` | 420 | Candidate generation, costing, selection, events |
| `core/src/json/serialize_physical.hpp/.cpp` | 230 | Physical plan, estimates, breakdowns and statistics to JSON |
| `tests/unit/statistics_test.cpp` | 19 tests | Statistics structures, JSON parser, loader validation, round trip |
| `tests/unit/selectivity_test.cpp` | 30 tests | Equality, range, AND/OR/NOT, boundaries, NDV capping, no-statistics |
| `tests/unit/cardinality_test.cpp` | 25 tests | Per-operator rules, propagation, clamping, confidence |
| `tests/unit/cost_model_test.cpp` | 32 tests | Every formula, degenerate inputs, config sensitivity, invariants |
| `tests/unit/physical_planner_test.cpp` | 31 tests | Mapping, candidates, selection, determinism, breakdowns, events |

### Modified

| File | Change | Why |
|---|---|---|
| `core/src/cost/cost_estimator.hpp/.cpp` | Added `estimateSort`, `estimateAggregate`, `estimateLimit` as pure virtual; `estimateSubtree` now dispatches to them | Milestone 5 needed only the four operators that appear inside a join region. A full plan has three more, and `estimateSubtree` used to pass their input straight through. Pure virtual rather than defaulted, so a new estimator cannot silently inherit "a sort is free". |
| `core/src/common/diagnostic.hpp/.cpp` | Added `DiagnosticStage::Statistics` | A malformed statistics file reports through the same channel as malformed SQL, with a line, column and caret. `-Werror=switch` located the one switch that needed the new case. |
| `core/src/opt/optimization_event.hpp/.cpp` | Added `EventOutcome::PhysicalOperatorSelected`; documented `CostDelta` | Reuses the existing event framework rather than inventing a parallel one for physical choices. |
| `core/src/opt/join_enumerator.cpp` | Trace labels figures as "est. rows" or "nominal rows" depending on `providesRealCosts()` | Calling real estimates "nominal" would be as misleading as the reverse was in Milestone 5. |
| `cli/main.cpp` | `--physical`, `--stats`, `--breakdown`, `--alternatives`, `--confidence`, `--stats-file`, `--no-stats`; the real estimator drives optimization | — |
| `tests/unit/opt_helpers.hpp` | Added `optimizeSqlWithStatistics` | See §11 on why `optimizeSql` deliberately keeps the placeholder. |
| `tests/unit/pushdown_property_test.cpp` | Added `CostModelProperty`: 600 differential queries planned by the real cost model, plus physical planning on each | The existing property test pins the enumerator to a statistics-independent ranking; this one checks the orders a real cost model prefers are also correct. |
| `README.md` | New chapters: Statistics, Selectivity, Cardinality Estimation, Cost Model, Physical Planning, worked example, limitations | ~610 lines |

Nothing in the lexer, parser, AST, binder, algebra layer, planner, pushdown rule,
pruning rule, join graph or join enumerator was redesigned. **`join_enumerator.cpp`
and `join_reordering.cpp` required no logic changes at all** — which was the point
of the Milestone 5 interface.

---

## 2. Statistics architecture

```
                      ┌──────────────────────────┐
   JSON file  ────────▶│  parseStatisticsJson     │
   (external)          └────────────┬─────────────┘
                                    ▼
                          DatabaseStatistics
                          └─ TableStatistics   rowCount?, pageCount?
                             └─ ColumnStatistics  distinctValues?, nullFraction?,
                                                  min?, max?
                                    │
                      ┌─────────────▼──────────────┐
                      │   StatisticsCatalog        │  (interface)
                      ├────────────────────────────┤
                      │ InMemoryStatisticsCatalog  │
                      │ EmptyStatisticsCatalog     │
                      │ (M7: PostgresStatistics)   │
                      └─────────────┬──────────────┘
                                    │  read-only
             CardinalityEstimator ──┴── SelectivityEstimator
```

Three decisions worth defending.

**D1 — Statistics are an interface, and the engine is given them.** Architecture
Decision 1 says the engine never fetches its inputs. Milestone 7 adds an
implementation backed by `pg_class` / `pg_stats` and nothing above it changes.

**D2 — Statistics are NOT part of `Catalog`.** A catalog says what exists and what
type it has; it is required for a query to be *valid*. Statistics say how big things
are; they are required only for a plan to be *costed*. Merging them would make a
missing row count look like a missing table, and would make an un-ANALYZEd database
unqueryable.

**D3 — Every field is `std::optional`, and the loader never defaults.**
`nullFraction = 0` means *no NULLs*; `nullopt` means *nobody told us*. If the loader
substituted a default, the estimator could never mark an estimate as defaulted —
the information would already be gone. Defaulting belongs to the estimator, which
has to know it is defaulting in order to report confidence. There is a test named
after exactly this (`AbsentFieldsStayAbsentRatherThanBeingDefaultedAtLoadTime`).

A JSON **reader** had to be written for this (Milestones 2–5 only ever emitted
JSON). Hand-written for the same reason as the writer — `core/` depends on the
standard library and nothing else — and it reports through `Diagnostic`, so a
malformed statistics file gets a caret exactly like a malformed query. It has a
nesting depth cap, because a recursive-descent parser reading a user-supplied file
must reject deep input rather than overflow its stack.

The fixture deliberately gives `accounts` a row count and **no column statistics**,
so the partially-defaulted path is exercised by ordinary queries rather than only by
tests that go looking for it.

---

## 3. Cardinality estimation formulas

| Operator | Output rows | Exact or estimated |
|---|---|---|
| `Scan` | `rowCount` from statistics, else `defaultTableRowCount` | as given |
| `Filter` | `childRows x selectivity(predicate)` | estimated |
| `Join` (equi) | `|A| x |B| / max(NDV(A.key), NDV(B.key))` per conjunct | estimated |
| `Join` (cross) | `|A| x |B|` | **exact** |
| `Project` | `childRows` | **exact** — bag semantics, no implicit DISTINCT |
| `Sort` | `childRows` | **exact** — a sort permutes rows |
| `Limit` | `min(childRows, limitCount)` | exact given the child |
| `Aggregate`, no GROUP BY | `1` | **exact** |
| `Aggregate`, grouped | `prod(NDV(key))`, capped at `childRows` | estimated |

The join formula is the **containment assumption**: every value of the less diverse
key is assumed to appear in the more diverse one, so each row of A finds
`|B| / NDV(B.key)` matches. Taking the max of the two NDVs makes it symmetric.
Several equality conjuncts multiply their reductions (independence). A non-equality
condition does not fit the formula and contributes its ordinary selectivity over the
product instead.

**NDV is capped by the input row count.** Above `WHERE u.id = 42` there is one row,
so `u.id` has one distinct value there, not 100,000. Feeding an uncapped base-table
NDV into a join formula above a selective filter is a classic way to be wrong by
orders of magnitude. A mutation that removed the cap is caught by four tests.

**Every estimate is floored at one row.** Not zero: a zero-row estimate propagates
zero cost to everything above it and makes an arbitrarily bad plan look free.
PostgreSQL clamps identically.

Two upper clamps (`filter <= childRows`, `join <= crossProduct`) are **provably
unreachable** given that selectivity is in [0, 1] and NDV >= 1. Mutation testing
proved it (§10), and the code now says so and names the invariant and the test that
enforces it. They are retained as defence in depth: a future selectivity path that
forgot to clamp would otherwise produce a filter that invents rows, which is a
wrong-answer bug rather than a cost bug.

---

## 4. Selectivity formulas

```
equality        (1 - nullFraction) / NDV(col)
not equal       1 - equality
range  > v      (max - v) / (max - min) x (1 - nullFraction)
range  < v      (v - min) / (max - min) x (1 - nullFraction)
>= / <=         as above, plus one NDV step for the boundary value
AND             P(A) x P(B)
OR              P(A) + P(B) - P(A) x P(B)
NOT             1 - P(A)
col = col       1 / max(NDV(left), NDV(right))
```

Every result is clamped to [0, 1].

Assumptions, stated once and then relied on everywhere:

1. **Uniformity.** Values are spread evenly over their range and over their distinct
   values. Real data is skewed; modelling skew needs histograms.
2. **Independence.** `P(A AND B) = P(A) x P(B)`. `city = 'Paris' AND
   country = 'France'` is badly underestimated. Same blind spot as PostgreSQL
   without extended statistics.
3. **NULLs satisfy no comparison.** Scaled by `(1 - nullFraction)` where known.

Cases handled explicitly rather than by luck:

* A literal outside the known `[min, max]` **cannot** match: selectivity exactly 0.
  The one place uniformity is not an assumption but a certainty.
* `col = NULL` is never true (three-valued logic), so 0 — not `1/NDV`.
* `min == max` would divide by zero; the comparison becomes a yes/no question.
* `50 < u.age` is mirrored to `u.age > 50`. Without it, half of every predicate shape
  would fall through to the unknown default.
* A constant `TRUE`/`FALSE` predicate is 1.0 / 0.0 exactly.
* A predicate the model cannot read gets **1/3, not 1.0** — a predicate we cannot
  parse still filters something, and assuming otherwise would systematically
  overestimate every plan containing one.

Defaults, all in `EstimationConfig`: 1,000 rows for an unknown table; 0.005 for
equality without NDV (PostgreSQL's `DEFAULT_EQ_SEL`); 1/3 for a range without
min/max (`DEFAULT_INEQ_SEL`); 10% of rows for an unknown NDV. Where a value matches
a PostgreSQL convention the code says so — not because we reproduce PostgreSQL, but
because "0.005" is otherwise an unexplained magic number and borrowing a known
convention is more honest than inventing a fresh one.

---

## 5. Cost model formulas

```
seqScan     pages x seqScanCostPerPage + rows x seqScanCostPerRow
            startup 0                                        (pipelined)

filter      childTotal + childRows x predicateCostPerRow x conjunctCount
            startup = childStartup

project     childTotal + outputRows x projectionCostPerRow

nestedLoop  outerTotal
          + outerRows x innerTotal            <- the inner side is re-read per outer row
          + outerRows x innerRows x nestedLoopComparisonCost
          + outputRows x outputCostPerRow

hashJoin    startup = buildTotal + buildRows x hashBuildCostPerRow + probeStartup
            total   = startup + probeTotal + probeRows x hashProbeCostPerRow
                              + outputRows x outputCostPerRow

sort        childTotal + n x log2(n) x sortCostFactor      (0 for n <= 1)
            startup = total                                (blocking)

aggregate   childTotal + childRows x aggregateCostPerRow
                       + groups x aggregateCostPerGroup
            startup = total                                (blocking)

limit       childStartup + (childTotal - childStartup) x (outputRows / childRows)
```

Three of these deserve comment.

**The scan has two terms** because a scan does two things: reads pages (I/O) and
hands up tuples (CPU). Collapsing them into one per-row constant would make a narrow
and a wide table of equal row count cost the same, and the page count is exactly
that distinction.

**The nested loop join's `outerRows x innerTotal` term** is the one people leave
out. A nested loop join does not read its inner input once; it reads it again for
every outer row. That single term is why it is catastrophic for two large inputs and
perfectly good when the outer side is one row — and therefore why operator selection
is a real decision. Removing it is a mutation caught by four tests.

**LIMIT is the interesting one**, and §18 of the spec was explicit about the mistake
to avoid. A `LIMIT` does not mean its child costs only what producing *n* rows
costs. What it means is that a *pipelined* child can stop early, so the fraction of
the child's **post-startup** work that gets paid is the fraction of rows consumed. A
*blocking* child has `startup == total`, and the formula then charges all of it:

> `LIMIT 10` over a sort of a million rows still sorts a million rows.

That falls out of tracking startup and total separately rather than needing a special
case, which is the nicest property in the model. Its limitation: a real executor can
abandon a scan mid-page, and an index scan under a LIMIT is far cheaper than a linear
interpolation suggests. We have no index operators, so that case does not arise.

`n <= 1` in the sort is handled explicitly: `log2(1) = 0` is correct, `log2(0) =
-inf` would poison every cost above it.

---

## 6. Cost configuration

Every constant is in `CostModelConfig`; there is **not one bare numeric literal** in
`cost_model.cpp`.

```cpp
seqScanCostPerPage = 1.0      seqScanCostPerRow      = 0.01
rowsPerPage        = 100.0    predicateCostPerRow    = 0.0025
projectionCostPerRow = 0.0025 outputCostPerRow       = 0.005
hashBuildCostPerRow  = 0.025  hashProbeCostPerRow    = 0.01
nestedLoopComparisonCost = 0.0025
sortCostFactor       = 0.01   aggregateCostPerRow    = 0.01
aggregateCostPerGroup= 0.01
```

Estimation defaults live separately in `EstimationConfig`, because the spec asked
for statistics to be independent of the cost formulas and that separation should be
structural rather than intended. `CostModel` takes row counts as inputs and **cannot
reach a statistics catalog** even if a future change wanted it to.

`CostModel.EveryConstantIsReachableThroughTheConfig` doubles each constant in turn
and asserts the cost changes. If a formula ignored its config value — a bare literal
left behind — one of those twelve assertions would not move.

The units are **cost units**: not milliseconds, not I/O operations, not cycles. The
*ratios* between the constants are the model; the absolute scale is arbitrary. The
relative ordering is borrowed in spirit from PostgreSQL's planner (a page read costs
far more than a tuple's CPU work, which costs more than one operator evaluation)
because that ordering is what makes the model produce sensible plans. The numbers are
ours and reproduce nothing.

---

## 7. Physical operator architecture

```
PhysicalSeqScan   PhysicalFilter   PhysicalProject   PhysicalAggregate
PhysicalSort      PhysicalLimit    PhysicalHashJoin  PhysicalNestedLoopJoin
```

Each node carries: a fresh `id`, the `logicalId` it implements (provenance, so the
UI can line the two plans up), children, output schema, relation set, a
`CardinalityEstimate` **with its confidence**, a cumulative `CostEstimate` with
startup and total, the named `costComponents` behind that cost, and the
`RejectedAlternative`s that lost.

The logical-to-physical map is one-to-one except for the join, which is
one-to-two — and that row is why the two plans cannot be one tree. A hash join and a
nested loop join over the same inputs produce the same rows by entirely different
means at entirely different costs. If the join node carried an algorithm, then
"this plan is equivalent to that one" and "this plan is cheaper than that one" would
be statements about the same field.

Rejected alternatives are kept **on the node** rather than discarded, because "why
this operator?" is only answerable if the options that lost are still available with
their costs.

Extension points that need no redesign: index scans and bitmap scans (more scan
alternatives), merge joins (needs interesting orders — see §14), sort-based
aggregation, gather/parallel nodes.

---

## 8. Physical planning algorithm

```
build(node):
    children = [build(c) for c in node.children]     # bottom-up
    if node is a join:
        hash = makeHashJoin(children)   cost it
        nl   = makeNestedLoopJoin(children)  cost it
        chosen = cheaper(hash, nl);  loser recorded on chosen; event emitted
    else:
        chosen = the single physical counterpart, costed
    return chosen
```

Deterministic tie-breaking, a **total order**:

1. lower total cost
2. lower startup cost
3. operator name, lexicographically

Criterion 3 means an exact tie always resolves the same way whatever order the
candidates were generated in. `PhysicalHash…` sorts before `PhysicalNested…`, so a
tie selects the hash join — a documented consequence of a total order, not a
preference written into the code.

Two genuinely physical sub-decisions:

* **Hash build side** = the **smaller** input, because its size is what must fit in
  memory. (Not the cheaper input: cost and size are different questions.)
* **Nested loop outer side**: both orientations are costed and the cheaper kept,
  because the outer row count multiplies the inner side's total cost. A mutation that
  always used the left input as outer survived the first mutation run — every
  existing test happened to have the small relation on the left — and is now closed.

**Why bottom-up is correct here.** None of this milestone's operators changes what
its parent can do: a hash join and a nested loop join produce the same rows in the
same (unspecified) order, so the parent's options and costs are unaffected by which
was chosen. It stops being correct the moment **physical properties** matter — a
merge join wants sorted inputs, so a more expensive sorted child could enable a
cheaper parent. Greedy bottom-up selection cannot see that; the fix is one plan per
`(node, required property)` pair rather than per node. We have no order-sensitive
operator, so the simpler algorithm is exactly right today, and that is the documented
seam where it would change.

---

## 9. Join-order integration

The flow the spec asked for:

```
Join Graph  ->  Candidate Join Orders  ->  Cardinality  ->  Cost  ->  Best Order
```

is now live, and **there is exactly one cost calculation in the system**. When the
Milestone 5 enumerator asks what a candidate join costs, `StatisticsCostEstimator::
estimateJoin` prices **the cheaper of a hash join and a nested loop join** using the
same `CostModel` the physical planner uses. So the order chosen and the operators
later selected agree by construction.

`join_enumerator.cpp` and `join_reordering.cpp` needed **no logic changes**. The only
edit to either was a display label: the trace now says "est. rows" instead of
"nominal rows" when `providesRealCosts()` is true.

Real cardinalities change real decisions. On a three-relation query with a selective
filter on `users`:

```
candidate {o} |><| {p}   est. rows=1e+06    cost=40100      (orders x products)
candidate {o} |><| {u}   est. rows=171875   cost=38487.5    <- selected
```

The optimizer joins `orders` to the filtered `users` first, because that keeps the
intermediate six times smaller. Under Milestone 5's placeholder estimator this
decision was not available at all: every relation had the same nominal size.

On a four-relation query the placeholder chose a **bushy** plan; with real statistics
the same query chooses a **left-deep** one, with a 4.7x spread between the best and
worst order. Both are the DP working correctly on different inputs — which is the
clearest demonstration that the cost model, not the enumerator, decides.

`Optimizer::withDefaultRules()` with no argument still uses `NominalCostEstimator`,
and that is deliberate — see §11.

---

## 10. Optimization events added

`EventOutcome::PhysicalOperatorSelected`, in the existing event framework.

```
Rule:      PhysicalOperatorSelection  [PhysicalOperatorSelected]
Condition: (u.id = o.user_id)
Before:    LogicalJoin #3 over 89375 x 980196 rows
After:     PhysicalHashJoin, estimated cost 46861.24 for an estimated 980196 output rows
Reason:    Two physical implementations were generated and costed.
           PhysicalHashJoin = 46861.24; PhysicalNestedLoopJoin = 2.643e+09.
           PhysicalHashJoin was selected because it has the lower estimated total
           cost under the current cost model, building the hash table on the left
           input (89375 rows, the smaller of the two). These are ESTIMATES in cost
           units derived from the supplied statistics, not measurements: no
           execution has taken place.
```

Composed from structural facts — the two candidate costs, the row counts that
produced them, which side was built on and why — never hand-written per query, the
same contract as every earlier rule (Architecture Decision 10). When the row estimate
driving the choice is defaulted, the reason says that too.

`CostDelta` is now populated for these events: `costBefore` is the alternative that
was rejected, `costAfter` the one selected, so a UI can show what the choice avoided.
The JSON emits `confidence` on every cardinality and a `units` string on every cost
that says "cost units (internal to this model; not time, not comparable across
systems)" — stated on every cost object rather than once at the top, so a consumer
rendering a single node cannot lose the caveat.

---

## 11. Honesty about what these numbers are

**What is claimed:** every estimate follows from a documented formula over supplied
statistics; the formulas are unit-tested against hand-computed values; the cost model
orders plans self-consistently; physical operator selection follows the costs.

**What is not claimed:** that the numbers are seconds, that they predict runtime,
that they are accurate, or that they are comparable with any other system's.

How that is enforced rather than merely promised:

* `CostEstimator::providesRealCosts()` is part of the interface. It now returns
  `true` for `StatisticsCostEstimator` — but "real" means *derived from documented
  formulas over supplied statistics*, not "measured".
* Every estimate carries `EstimateConfidence`, and it propagates as the worst of its
  inputs. `--confidence` shows it per node.
* `anyDefaultedEstimate` flags a whole plan whose costing rested on any default.
* Every cost object in the JSON repeats the units caveat.
* Every physical-selection event ends with "These are ESTIMATES in cost units …, not
  measurements: no execution has taken place."
* The CLI footer repeats it for every plan printed.
* **No comparison with PostgreSQL appears anywhere**, per §31.

### Why `NominalCostEstimator` survives

Milestone 5's report said the placeholder would be replaced. It is no longer the
default *path* — the CLI and every Milestone 6 test use the real estimator — but the
class is retained for two reasons, and this is a deliberate decision rather than
leftover code:

1. It is the **no-statistics baseline**. `Optimizer::withDefaultRules()` with no
   argument has no statistics catalog, and without statistics there genuinely are no
   real costs. It reports `providesRealCosts() == false`, which is the truth.
2. Milestone 5's enumeration tests assert **particular join orders**. They are
   testing the DP algorithm, not the cost model, and pinning them to a fixed,
   statistics-independent ranking is what keeps them meaningful. A change to a cost
   constant should not be able to break a test about subset enumeration.

`optimizeSqlWithStatistics` is the counterpart helper for tests that *are* about the
cost model, and `CostModelProperty` (§12) is the differential test that uses it. Both
paths are covered; neither test is weakened.

---

## 12. Tests added

**137 new tests; 525 total, all passing.**

| Group | Tests | What it covers |
|---|---|---|
| `Statistics`, `StatisticsJson`, `JsonParser` | 19 | Absent-vs-zero, ranges needing both bounds, empty catalog, fixture shape, JSON value kinds, escapes, malformed input, nesting depth cap, loader validation (11 invalid documents), string ranges refused, round trip |
| `Selectivity` | 30 | Equality with/without NDV, NULL comparison, out-of-range literal, range interpolation both directions, inclusive boundaries, clamping, degenerate `min == max`, mirrored comparisons, AND/OR/NOT, nested combinations, monotonicity, column-to-column, NDV capping, no-statistics, and a blanket [0,1] invariant over nine shapes |
| `Cardinality` | 25 | Every operator rule, the one-row floor, cross-product exactness, multi-conjunct joins, NDV capping, non-equi conditions, group capping, LIMIT bounds, full-plan propagation, `annotate` agreement, confidence combination, self-join relation naming |
| `CostModel` | 32 | Every formula with hand-computed values, derived page counts, `n <= 1` sort, blocking startup, LIMIT over pipelined vs blocking children, division-by-zero guards, config sensitivity (12 constants), monotonicity in child cost, `startup <= total`, every component explained |
| `PhysicalPlanner` | 31 | Operator mapping, provenance, unique ids, both candidates generated, **hash wins on two large inputs**, **nested loop wins on a one-row input**, selection flips when constants change, build side, outer side, total-order tie-breaking, determinism over 5 runs, cumulative cost, breakdown sums, events with both costs, no-statistics and partial-statistics plans, join ordering ranked by the real model, earlier rules still applying, JSON contents, deep clone |
| `CostModelProperty` | 1 | **600 random queries** planned by the real cost model: results compared as multisets against a reference evaluator, plus physical planning on every one, with non-vacuity assertions |
| Regression (M2–M5) | 331 | Unchanged and passing |

Three of the physical-planner tests exist **only because mutation testing found the
suite could not distinguish the code from a broken version of it**; each names the
mutation it closes (§13).

The `CostModelProperty` test needed a real design decision: statistics are generated
per seed from the actual fixture data, so the estimates describe the rows the
reference evaluator will really see. That is what makes the chosen orders vary across
seeds instead of converging on one shape. Its non-vacuity assertions demand that the
corpus actually contains reordered non-empty queries **and** that both join
algorithms are selected somewhere — if only one ever won, the test would prove much
less than it appears to.

---

## 13. Build and verification results

### Build

```
cmake -S . -B build && cmake --build build -j8
```

Clean with `-Wall -Wextra -Werror=switch`; **no warnings**.

### Tests

```
525 tests from 38 test suites ran.
[  PASSED  ] 525 tests.
```

| Group | Tests |
|---|---|
| M2/M3 (lexer, parser, precedence, errors, JSON, binder, planner) | 152 |
| M4 (pushdown, pruning, anti-optimization, interaction, optimizer, validator) | 94 |
| M5 (join graph, enumerator, reordering, cost estimator interface) | 56 |
| M6 statistics + JSON parser | 19 |
| M6 selectivity | 30 |
| M6 cardinality | 25 |
| M6 cost model | 32 |
| M6 physical planner | 31 |
| Differential property tests (2,100 queries per run) | 2 |

### Sanitizers and Valgrind

```
build-asan (-fsanitize=address,undefined):  525/525 passed
valgrind --leak-check=full, on --physical --breakdown --json,
                               --joins --json,
                               --stats --physical --alternatives
  ERROR SUMMARY: 0 errors from 0 contexts        (all three, exit 0)
```

### Hash join selected (spec step 9)

```
SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id
WHERE u.age > 25 AND o.amount > 100

PhysicalHashJoin = 46861.24;  PhysicalNestedLoopJoin = 2.643e+09   -> hash join
```

### Nested loop join selected (spec step 10)

```
SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id
WHERE u.id = 42

PhysicalHashJoin = 37250.09;  PhysicalNestedLoopJoin = 29750.06    -> nested loop
```

Same formulas, same statistics, opposite conclusion — from the cost model, not from a
rule. The differential property run selects hash joins 614 times and nested loops 275
times across its corpus, so neither is a special case.

### Cost breakdowns (spec step 11)

`--breakdown` prints every node's components with the arithmetic behind each; §5 of
the README has the full output for the worked example, and every figure in it is
reproducible from the formulas.

### Determinism (spec step 12)

```
20/20 runs byte-identical  (statistics, enumeration trace, every cost,
                            every breakdown, node ids, full JSON)
```

on a four-relation query with `--joins --physical --breakdown --alternatives --json
--ids`.

### Mutation testing

39 planted bugs across Milestones 5 and 6 (11 from M5, 28 new), each rebuilt and run,
verdict taken from the **exit code** so a crash counts as caught:

| Group | Planted | Killed |
|---|---|---|
| M5 join graph / enumerator / reordering | 11 | 11 |
| M6 selectivity | 7 | 7 |
| M6 cardinality | 6 | 4 |
| M6 cost model | 7 | 7 |
| M6 estimator seam | 3 | 3 |
| M6 physical planner | 5 | 5 |
| **Total** | **39** | **37** |

**Five M6 mutants survived the first run.** Three were real gaps, now closed:

* *`estimateJoin` always quotes the hash-join cost.* This breaks the central design
  claim of the milestone — one cost calculation, join ordering ranked by the best
  physical implementation — and the entire suite passed. Closed by
  `JoinOrderingIsCostedByTheCHEAPERAlgorithmNotAlwaysHash`.
* *The estimator builds the hash on the larger input.* Only the planner's build side
  was asserted, never the estimator's. Closed by
  `TheEstimatorChoosesTheBuildSideByInputSizeInBothDirections`.
* *The nested loop never tries the other orientation.* Every existing test happened
  to have the small relation on the left. Closed by
  `NestedLoopTriesBothOrientationsNotJustLeftOuter`, which plans without join
  reordering so the small relation is genuinely on the right.

The other two are **equivalent mutants**: the upper clamps on filter and join
cardinality are unreachable while selectivity is in [0,1] and NDV >= 1. Rather than
write a test that cannot fail or delete a guard that protects against a real
wrong-answer bug, the code now states the invariant, names the test that enforces it,
and records that the line is unreachable today. That is the honest disposition, and
it is reported here rather than rounded up to 39/39.

---

## 14. Known limitations

### Modelling limitations (deliberate)

The cost model does not model buffer/cache effects, indexes, disk vs memory or
sequential vs random I/O, CPU architecture, parallel execution, network cost, memory
pressure or hash-table spilling, data correlation, skew, histograms, predicate
correlation, or adaptive re-planning. The README has the full table with the
consequence of each.

The two that bite hardest and are worth being able to discuss:

**Independence.** `city = 'Paris' AND country = 'France'` is estimated as the product
of two selectivities when the second barely filters anything the first has not.
Correlated conjunctions are systematically underestimated. Fixing this needs
multi-column statistics.

**The containment assumption.** The join formula cannot see that a filter on one
relation removed *specific* key values. In this project's own worked example the
model estimates 980,196 output rows where the truth is nearer 876,000, because it
does not know that the 11% of users the filter removed take their orders with them.
The arithmetic is right and the assumption is wrong — which is the normal condition
of a cardinality estimator, and the reason Milestone 7's estimated-vs-actual
comparison is worth building.

### Architectural limitations (scoped, with known fixes)

| Limitation | Fix |
|---|---|
| One plan per node — no **interesting orders** | Keep the best plan per `(node, required property)` pair. Needed before merge joins mean anything. |
| No index scans, so no cheap `LIMIT` path | More scan alternatives in the planner; the candidate mechanism already supports it. |
| Outer joins are not reordered | Conflict/eligibility machinery; `JoinPushdownPolicy` is the hook. |
| String ranges refused rather than estimated | A string-to-fraction mapping, which needs histograms to be honest. |
| Statistics must be supplied by the caller | Milestone 7 populates them from `pg_class` / `pg_stats`. |
| Recursion bounded by the C stack | An explicit depth guard, as PostgreSQL's `max_stack_depth`. The JSON parser already has one; the SQL parser and plan walkers do not. |
| Events are a chronological log | An early event's explanation names the parent a node had at that moment; a later rule may have moved it. Node IDs are stable, so the two reconcile. |

---

## 15. Implemented now vs deferred

### Implemented now

| Capability | Notes |
|---|---|
| Statistics structures with absent-vs-zero distinction | Every field `std::optional` |
| `StatisticsCatalog` interface + in-memory + empty implementations | M7 adds a PostgreSQL-backed one |
| JSON parser and statistics loader with validation | 11 invalid-document cases tested; errors carry a caret |
| Statistics round-trip (read and write) | Tested as `parse(write(x)) == x` |
| Documented defaults for every missing statistic | With confidence marking, propagated as the worst input |
| Selectivity: equality, inequality, range, inclusive range, AND, OR, NOT, column-to-column, constants, bare boolean | Plus out-of-range, NULL, degenerate-range and mirrored-comparison handling |
| Cardinality propagation over all seven logical operators | With a one-row floor and documented clamps |
| Join cardinality by the containment assumption, with NDV capped by input size | Cross products exact |
| `CostModel` with every constant in `CostModelConfig` | No bare literals; twelve-constant sensitivity test |
| Startup/total cost split, with blocking vs pipelined operators | What makes LIMIT modellable |
| `StatisticsCostEstimator` filling the Milestone 5 seam | `providesRealCosts() == true`; enumerator unchanged |
| Physical operators: SeqScan, Filter, Project, NestedLoopJoin, HashJoin, Aggregate, Sort, Limit | Separate tree from the logical plan |
| `PhysicalPlanner`: candidate generation, costing, cost-based selection | Total-order deterministic tie-breaking |
| Hash build side and nested-loop outer side chosen by input size / cost | Both directions tested |
| Per-node cost breakdown with the arithmetic behind each component | `--breakdown` |
| Rejected alternatives retained with their costs | `--alternatives` |
| `PhysicalOperatorSelected` event with both candidate costs and a composed reason | In the existing event framework |
| JSON for the physical plan, estimates, confidence, breakdowns, selection events | Units caveat on every cost object |
| CLI: `--physical`, `--stats`, `--breakdown`, `--alternatives`, `--confidence`, `--stats-file`, `--no-stats` | — |
| 137 new tests; 600-query differential run under the real cost model | 525 total |
| 28 new mutants; 26 killed, 2 documented as unreachable | Three real gaps found and closed |

### Deferred to Milestone 7

| Deferred | Why |
|---|---|
| PostgreSQL connection and sample database | Milestone 7's scope |
| Schema and data loading | — |
| `EXPLAIN` / `EXPLAIN ANALYZE` | — |
| Actual row counts and actual times | The `PlanEstimates::actualRows` / `actualTimeMs` slots exist and are unset |
| Estimated-vs-actual comparison | The payoff for everything in §14's estimation limitations |
| Plan-shape comparison against PostgreSQL's planner | Shapes and cardinalities — **never** cost numbers (§11) |
| WebAssembly bridge | — |

### Deferred beyond Milestone 7

React UI, index and bitmap scans, merge joins and interesting orders, sort-based
aggregation, parallel plans, histograms and multi-column statistics, outer-join
reordering, subqueries and semi/anti joins, an explicit parser depth guard, an actual
execution engine.

---

## 16. How Milestone 7 fits

The seams are already in place, which is the test of whether this milestone's
layering was real:

* **Statistics from PostgreSQL** — implement `StatisticsCatalog` over `pg_class`
  (`reltuples`, `relpages`) and `pg_stats` (`n_distinct`, `null_frac`,
  `histogram_bounds`). Nothing above it changes. `n_distinct`'s negative convention
  (a fraction of rows rather than a count) is the one conversion to get right.
* **Actual rows** — `PlanEstimates::actualRows` and `actualTimeMs` have been in the
  struct since Milestone 3 and are still unset. `EXPLAIN ANALYZE` fills them, and
  estimated-vs-actual becomes a diff over a tree that already exists.
* **Histograms** — `ColumnStatistics` gains an optional bucket list; only
  `SelectivityEstimator::range` changes, and its assumption downgrades from
  *uniform over the whole range* to *uniform within a bucket*.
* **What not to do** — compare our cost units with PostgreSQL's. The comparison worth
  building is of **plan shapes** and **actual cardinalities**: "PostgreSQL chose a
  hash join here and so did we", "our estimate was 980,196 and the truth was
  876,431". Those are commensurable. Cost numbers are not, and §31 of the
  specification is right to forbid it.

---

## 17. Interview-ready summary

> Milestone 6 turned the optimizer from rule-based into **cost-based**, and the part
> I would defend hardest is the layering. Statistics are external data loaded from
> JSON; **cardinality** estimation answers "how many rows?"; the **cost model**
> answers "how expensive is that?"; the **physical planner** answers "which
> algorithm?". Four questions, four classes. The cost model takes row counts as
> inputs and cannot reach a statistics catalog even if a later change wanted it to —
> so the independence the spec asked for is structural, not aspirational.
>
> The selectivity and cardinality formulas are the textbook ones — `1/NDV` for
> equality, linear interpolation over `min`/`max` for ranges, independence for AND
> and OR, and `|A| x |B| / max(NDV, NDV)` for an equi-join — and I can say exactly
> where each is wrong. The one refinement I would highlight is capping NDV by the
> input row count: above `WHERE u.id = 42` there is one row, so that column has one
> distinct value there, not a hundred thousand, and using the base-table figure is a
> classic way to be wrong by orders of magnitude.
>
> The cost model's most important term is the one people leave out: a nested loop
> join re-reads its inner input **once per outer row**. That single term is why a hash
> join wins on two large tables and a nested loop wins when one side is a single row —
> and I have both outcomes from the same formulas and the same statistics, which is
> what makes it a cost model rather than a preference. Tracking startup cost
> separately from total cost is what makes `LIMIT` honest too: a pipelined child can
> stop early, a sort cannot, so `LIMIT 10` over a sort of a million rows still costs
> a million-row sort. That falls out of the model instead of needing a special case.
>
> Join ordering and operator selection are ranked by the **same** function: the
> enumerator prices a candidate join as the cheaper of its two physical
> implementations, so the order chosen and the operators selected cannot disagree.
> Mutation testing is how I know that is true rather than intended — a one-line change
> making the estimator always quote the hash-join cost passed all 521 tests, silently
> breaking exactly that property. Three of my tests exist only because mutation
> testing showed the suite couldn't tell the code from a broken version of it. Two
> mutants survive, and I report them as surviving: they are provably unreachable
> guards, and writing a test that cannot fail would be worse than saying so.
>
> And no performance claim is made. These are estimates in cost units, nothing has
> executed, and the units are not comparable with PostgreSQL's. That is wired into
> the interface, the events, the JSON and the CLI output — not left in a comment.
