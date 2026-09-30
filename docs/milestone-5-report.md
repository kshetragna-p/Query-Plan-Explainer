# Milestone 5 — Completion Record: Join Graph & Join-Order Optimizer

**Scope delivered:** INNER-JOIN reordering by dynamic programming over relation
subsets, with a pluggable cost-estimation interface.

**Scope explicitly not delivered:** a real cardinality/cost model (Milestone 6),
outer-join reordering, PostgreSQL integration, WebAssembly, React.

**Headline honesty statement, up front:** this milestone ships a genuine
optimization *algorithm*. It does **not** ship a cost model, and it therefore
makes **no claim of any performance improvement**. The estimator in the box is a
labelled placeholder, every event it influences says so in its own text, and the
JSON carries `"costEstimatesAreReal": false`. See §11.

---

## 1. Pipeline stage reached

```
SQL ─▶ Lexer ─▶ Tokens ─▶ Parser ─▶ AST ─▶ Binder ─▶ Bound query
                                                         │
                                  ┌──────────────────────┴───────────┐
                                  ▼                                  ▼
                        Relational Algebra                    Logical Plan
                        (π, σ, ⋈, γ, τ)                (LogicalProject, …)
                                                                     │
                                                                     ▼
                                                    Optimizer (rule driver)
                                                      ├─ PredicatePushdown      (M4)
                                                      ├─ ProjectionPruning      (M4)
                                                      └─ JoinOrderOptimization  ◀── M5
                                                           ├─ JoinGraph
                                                           ├─ JoinEnumerator (DPsub)
                                                           └─ CostEstimator (interface)
                                                                     │
                                                                     ▼
                                          original plan + optimized plan
                                            + explained event timeline
                                            + enumeration trace (--joins)
```

Stages still ahead: real cost model (M6), physical operators, WASM bridge (M7),
React UI + PostgreSQL comparison (M8).

---

## 2. The reasoning, before the code

This section is the part of the milestone I wanted to be able to defend in an
interview without looking anything up. The full narrative version, with diagrams
and worked traces, is the new **"Join Order Optimization"** chapter in
[`README.md`](../README.md); this is the compressed argument.

### 2.1 Why reorder at all

Filters and projections make each operator cheaper. Join ordering changes *how
much data exists at each step*, which is a different order of magnitude. A join
is the only operator whose output can dwarf its inputs, so the size of the
intermediate results dominates the cost of a multi-join query, and the size of
the intermediates is exactly what the order controls.

The order the user typed is an accident of phrasing. For inner joins, `⋈` is
commutative and associative, so **any** parenthesization of **any** permutation
returns the same bag of rows — as long as every predicate lands somewhere it can
still be evaluated. That last clause is the entire engineering problem, and it
is why the implementation is built around relation *sets* rather than tree
manipulation.

Those two laws are precisely what `LEFT JOIN` lacks, which is why this milestone
is inner-join only. That is a correctness boundary, not a scheduling decision.

### 2.2 The recurrence, and why DP rather than enumeration

Enumerating join *trees* is hopeless — the number of bushy trees over *n*
relations is `(2(n-1))! / (n-1)!`, i.e. 120 at n=4 and 17 million at n=8 — and it
is also wasteful, because it re-solves the same sub-problems repeatedly.

The fix is **optimal substructure**: if the best plan for `{a,p,u,o}` joins
`{a,p}` with `{u,o}`, then its `{a,p}` side must itself be the best plan for
`{a,p}` — otherwise substituting the better one would beat the supposed optimum.
So exactly **one plan per subset** needs to be remembered, and there are only
`2ⁿ` subsets.

```
best[{r}] = the leaf subtree for relation r
best[S]   = min over splits S = L ⊎ R  (L, R ≠ ∅)  of
                Join( best[L], best[R], conditionsConnecting(L, R) )
```

The implementation is **DPsub**: visit subsets in increasing popcount, and for
each subset try every split. Because size increases monotonically, `best[L]` and
`best[R]` are already final when `best[S]` is computed — a plain bottom-up loop,
no recursion, no memo lookups that can miss.

### 2.3 How duplicate work is avoided

Two distinct mechanisms, often conflated:

* **Sub-plan reuse.** The plan for `{u,o}` is built once and read by every larger
  subset that contains it. This is what turns factorial into exponential.
* **Mirror-split elimination.** Each split of `S` is generated twice, as `(L,R)`
  and `(R,L)`; commutativity makes those the same tree. Keeping only the half
  where `L` holds the lowest-numbered relation of `S` halves the work and — more
  importantly — stops the trace from printing each candidate twice.

```cpp
const uint32_t lowestBit = s & (~s + 1);
if ((left & lowestBit) == 0) continue;   // mirror image; already seen
```

### 2.4 Tree shapes

The split is arbitrary, and that choice alone decides which shapes are reachable.
Constraining the right side to one relation gives **left-deep**; the left side,
**right-deep**; no constraint, **bushy**.

We allow bushy, because on a 4-relation cycle the bushy plan genuinely wins (§7)
and a left-deep-only enumerator could not express the right answer. The price is
`O(3ⁿ)` splits instead of `O(n·2ⁿ)`.

### 2.5 Complexity

| Quantity | Count | n = 10 | n = 12 |
|---|---|---|---|
| DP table entries | `2ⁿ` | 1,024 | 4,096 |
| `(subset, split)` pairs | `3ⁿ/2` | ~29,500 | ~266,000 |

`3ⁿ` follows from assigning each relation independently to *left*, *right* or
*outside*. It is exponential, so the enumerator takes a **relation cap**
(default 12, matching PostgreSQL's `geqo_threshold`). Above the cap, enumeration
is skipped, the written order is kept, and a `Blocked` event explains why.
Declining to optimize is always correct; spending unbounded time is not.

---

## 3. Files

### Added

| File | Lines | Purpose |
|---|---|---|
| `core/src/cost/cost_estimator.hpp/.cpp` | 210 | `CostEstimator` interface, `JoinCostInput`, `UnavailableCostEstimator`, `NominalCostEstimator` (placeholder) |
| `core/src/opt/join_graph.hpp/.cpp` | 240 | `JoinRelation`, `JoinCondition`, `JoinEdge`, `JoinGraph`, connectivity, rendering |
| `core/src/opt/join_graph_extractor.hpp/.cpp` | 190 | `JoinRegion`, non-mutating extraction from a logical plan, `joinTreeSignature` |
| `core/src/opt/join_enumerator.hpp/.cpp` | 330 | `JoinPlanCandidate`, `JoinEnumerationResult`, the DPsub loop, `isBetter` tie-breaking, trace |
| `core/src/opt/rules/join_reordering.hpp/.cpp` | 200 | The optimizer rule: extract → enumerate → rebuild or keep, node-ID reuse, event emission |
| `tests/unit/join_graph_test.cpp` | 13 tests | Graph construction, edges, connectivity, components, aliases, self-joins |
| `tests/unit/join_enumerator_test.cpp` | 20 tests | DP bookkeeping, Cartesian avoidance, bushy candidates, cap, determinism, tie-breaks |
| `tests/unit/join_reordering_test.cpp` | 23 tests | End-to-end reordering, condition preservation, residuals, no-change, regression |

### Modified

| File | Change | Why |
|---|---|---|
| `core/src/catalog/schema.cpp` | Appended `orders.product_id`; added a `products` table | A 4-relation join graph with a cycle needs a fourth table and a second edge into `orders`. Columns were **appended**, never inserted, so every existing column index stays valid. |
| `core/src/opt/optimization_event.hpp/.cpp` | Added `EventOutcome::JoinReordered` | Reuses M4's event framework rather than inventing a parallel one. |
| `core/src/opt/rule.hpp` | Added `RuleContext::collectTrace` and `trace` | Lets a rule emit a debug trace without coupling it to the CLI. |
| `core/src/opt/optimizer.hpp/.cpp` | Holds a `shared_ptr<CostEstimator>`; `withDefaultRules(estimator)`; `setCollectTrace`; surfaces `costEstimatorName` / `costEstimatesAreReal`; clears `trace` each pass | The estimator is an optimizer-level dependency, injected once. The per-pass clear means the surviving trace describes the plan actually returned. |
| `core/src/json/serialize_optimizer.cpp` | Added `joinsReordered`, `costEstimator`, `costEstimatesAreReal`, `trace` | The UI must be able to tell a real cost from a placeholder. |
| `cli/main.cpp` | Added `--joins`; banner updated to M5 | The explain/debug mode required by the spec. |
| `tests/unit/pushdown_property_test.cpp` | Multiset comparison; LIMIT removed from the generator; more relations per query; reorder statistics + non-vacuity assertion | Reordering legitimately permutes row order, so an ordered oracle would fail for a correct optimizer. See §10.2. |
| `tests/support/reference_evaluator.cpp` | `unsupported()` now throws instead of `abort()` | An `abort()` kills the whole test binary and hides every later result — which once made a mutation run report a mutant as *surviving* when it had in fact crashed the suite. See §10.4. |
| `README.md` | New "Join Order Optimization" chapter; pipeline diagram and status table updated | — |

Nothing in the lexer, parser, AST, binder, algebra layer, planner, pushdown rule
or pruning rule was redesigned. All of their tests are unchanged.

---

## 4. Design decisions

**D1 — A join graph, not a join tree.** The tree the user wrote is one point in
the search space; the graph is the space itself. Nodes are relations, an edge
exists where a conjunct references two of them. Every subsequent decision
("is this split a Cartesian product?", "which conditions does this join carry?")
becomes a set operation on bitmasks instead of a tree walk.

*Alternative rejected:* rewriting the tree by repeated commute/associate
transformations, guided by heuristics. Simpler to start, but it cannot prove
optimality, it is order-sensitive, and "why did it pick this?" has no crisp
answer. The DP has one: it is the minimum over the whole space.

**D2 — `RelationSet` bitmasks, never table names.** A `RelationId` is issued per
*table reference*, so `FROM users a JOIN users b` is two relations. String
matching would fuse them and silently produce a wrong plan. `JoinCondition::connects`
is pure set logic:

```cpp
bool connects(RelationSet left, RelationSet right) const {
    const RelationSet both = left | right;
    return relationSetSubsetOf(relations, both) &&
           !relationSetSubsetOf(relations, left) &&
           !relationSetSubsetOf(relations, right);
}
```

All three clauses are load-bearing: the condition must be *evaluable* at this
join (clause 1) and must not already have been evaluable on either side alone
(clauses 2 and 3). Deleting clause 2 or clause 3 duplicates the condition at
every level above where it first became evaluable; mutation testing confirms
both are caught (§9.6, mutants J1/J2).

**D3 — Extraction clones; the input plan is never mutated.** `extractJoinRegion`
returns an `optional<JoinRegion>` built entirely from clones. "Keep the original
order" must be a zero-cost, zero-risk outcome, and it is: we simply drop the
region. It also means a failed validation can fall back to a plan that was never
touched.

**D4 — A region leaf is a whole subtree, not a scan.** By the time reordering
runs, pushdown has put filters at the leaves and pruning has inserted
projections. Treating the leaf as `Project(Filter(Scan))` and moving it as one
unit is what makes the three rules compose instead of fighting. A design that
extracted bare scans would have thrown away the earlier rules' work every time
it reordered.

**D5 — Bushy trees are allowed.** Justified by a real example (§7.1) where the
bushy plan is priced at 37,000 nominal units against 127,000 for every left-deep
alternative. A left-deep-only search could not represent the answer at all.

**D6 — Cost estimation is an interface, injected.** `JoinEnumerator` holds a
`const CostEstimator&`. It never computes a cost itself and never assumes one
exists. `PlanEstimates` is all-`std::optional`, so *"unknown"* is representable
rather than faked, and `providesRealCosts()` is part of the interface so honesty
is a compile-time obligation rather than a comment. Milestone 6 swaps the
implementation; not one line of the enumerator changes.

*Alternative rejected:* baking a quick selectivity formula into the enumerator
"for now". It would have entangled the two concerns, and — worse — it would have
produced numbers that look like costs, which is exactly what the spec forbids.

**D7 — Cartesian products are refused unless unavoidable.** A split with no
connecting condition is skipped, with a trace line saying so. If the join graph
is genuinely disconnected, cross products are *unavoidable*; then they are
allowed, represented explicitly as a join with an empty condition, counted in
`JoinPlanCandidate::crossProducts`, minimised by tie-break criterion 1, and
reported in the event text. Structural possibility is not a reason to generate
something.

**D8 — Deterministic total order for candidate selection.** Five criteria:
fewer cross products → lower cost (only if both known) → lower cardinality (only
if both known) → fewer relations on the right input (prefer left-deep) →
lexicographically smaller plan signature. The last is a total order, so ties are
impossible and iteration order can never decide anything. The DP table is a
`std::map`, not `unordered_map`, for the same reason.

**D9 — Signature-based no-change detection.** The chosen order is compared to the
written order by an **id-independent** signature (relation sets plus sorted
condition text). If they match, the subtree is returned untouched: no node IDs
churn, and the next optimizer pass reports no change. This is the fixpoint's
termination argument for this rule.

**D10 — Rebuilt joins reuse the original joins' node IDs**, assigned post-order.
The UI can then animate a reordering as the same operators moving, rather than as
a wholesale replacement, and the event's `affectedNodes` list is meaningful.

**D11 — Residual conditions.** A conjunct in an `ON` clause that references
fewer than two relations cannot be carried by any join in the rebuilt tree — it
connects nothing. Those are collected and re-applied in a filter above the
region. Normally pushdown has already moved such a conjunct down, so this path is
a safety net; mutation testing proved it needed a test of its own (§10.5).

**D12 — The relation cap is a constructor option, not a constant in the rule.**
`JoinEnumerator::Options{maxRelations = 12}`. Nothing in the code hardcodes a
number of tables, and the cap is testable.

---

## 5. The cost-estimation interface Milestone 6 plugs into

```cpp
struct JoinCostInput {
    RelationSet leftRelations  = 0;
    RelationSet rightRelations = 0;
    std::vector<const BoundExpression*> conditions;
    bool crossProduct = false;
};

class CostEstimator {
public:
    virtual const char* name() const = 0;
    virtual bool providesRealCosts() const = 0;

    virtual PlanEstimates estimateScan(const PlanNode&) const = 0;
    virtual PlanEstimates estimateFilter(const PlanNode&, const PlanEstimates& in) const = 0;
    virtual PlanEstimates estimateProjection(const PlanNode&, const PlanEstimates& in) const = 0;
    virtual PlanEstimates estimateJoin(const JoinCostInput&,
                                       const PlanEstimates& left,
                                       const PlanEstimates& right) const = 0;

    PlanEstimates estimateSubtree(const PlanNode&) const;   // non-virtual driver
};
```

Design points worth defending:

* **`PlanEstimates` is all-optional** (`rows`, `startupCost`, `totalCost`,
  `actualRows`, `actualTimeMs`). An estimator that does not know something
  returns nothing, and the enumerator's tie-breakers degrade gracefully instead
  of comparing invented numbers. `UnavailableCostEstimator` exercises exactly
  that path, and it is tested.
* **`providesRealCosts()` is in the interface**, so the placeholder cannot be
  mistaken for the real thing anywhere downstream — it reaches the event text,
  the JSON and the CLI footer.
* **`estimateJoin` takes a `JoinCostInput`, not a `PlanNode`.** During
  enumeration the candidate join does not exist yet; pricing it must not require
  materializing it. This also gives M6 exactly what selectivity estimation needs
  (the two relation sets and the conjuncts) without a tree walk.
* **`estimateScan` takes the `PlanNode`**, so M6 can read the table name and
  reach catalog statistics.
* **`estimateSubtree` is non-virtual**, so every implementation composes the same
  way and only the per-operator formulas vary.
* **The placeholder is loudly marked.** `NominalCostEstimator` carries a
  `### TEMPORARY — REPLACE IN MILESTONE 6 ###` banner and four named constants
  (1,000 nominal rows per relation, ÷3 per filter, ÷100 per equijoin, 1 CPU unit
  per row). Its output is described as *nominal units* everywhere it surfaces.

What Milestone 6 has to do: implement one class. Nothing in `JoinEnumerator`,
`JoinReordering`, the optimizer driver or the JSON layer needs to change.

---

## 6. Rule ordering, and why the fixpoint terminates

Order: `PredicatePushdown → ProjectionPruning → JoinOrderOptimization`, repeated
to a fixpoint, capped at 20 passes.

* **Pushdown first.** It reasons about the tree as written, and a conjunct that
  belongs to a single relation is easiest to recognize before the joins move.
  Afterwards every predicate that can sit at a leaf does, so it travels with its
  relation and reordering cannot separate the two.
* **Pruning second**, so the projections it inserts are likewise part of each
  leaf subtree and get carried along.
* **Reordering last**, on a tree where every predicate is already as low as it
  can go.

Termination has three independent guards:

1. **Reordering rewrites only when the signature changes** (D9), and the
   signature it selects is the DP optimum for that region — so a second pass over
   the same region selects the same order and reports no change.
2. The driver stops as soon as a whole pass reports `changed == false`, which is
   the normal exit; the observed pass count for every query in the suite is 2.
3. `maxPasses_ = 20` is a hard backstop, so even a hypothetical oscillation
   between two rules terminates with a valid plan rather than hanging.

Each pass also **clears** the enumeration trace before running, so the trace that
survives describes the plan actually returned rather than an intermediate one —
the same discipline already applied to `Blocked` events in M4.

---

## 7. Worked examples

### 7.1 Four relations, a cycle, and a bushy winner

```
FROM accounts a
JOIN products p ON p.price = a.balance
JOIN users    u ON u.id = a.id
JOIN orders   o ON o.user_id = u.id AND o.product_id = p.id
```

Graph: `a—p`, `a—u`, `p—o`, `u—o` — a 4-cycle. `a—o` and `p—u` are **not** edges,
so those two pairings are refused:

```
  {p} x {u}: no connecting condition, skipped (would be a Cartesian product)
  {a} x {o}: no connecting condition, skipped (would be a Cartesian product)
```

At the top subset, all six surviving splits are priced:

```
    candidate {a, u, o} |><| {p}   cost=127000        (left-deep)
    candidate {a, p, o} |><| {u}   cost=127000        (left-deep)
    candidate {a, p, u} |><| {o}   cost=127000        (left-deep)
    candidate {a, u} |><| {p, o}   cost= 37000        (bushy)
    candidate {a, p} |><| {u, o}   cost= 37000        (bushy)
    candidate {a} |><| {p, u, o}   cost=127000        (right-deep)
```

Every plan that carries a three-relation intermediate is priced above the two
that join small pairs; the two bushy candidates tie and criterion 5 (signature)
settles it. The written left-deep tree becomes:

```
#3 LogicalJoin [INNER, ((o.product_id = p.id) AND (u.id = a.id))]
├── #7 LogicalJoin [INNER, (p.price = a.balance)]
│   ├── #9 LogicalProject [a.id, a.balance] ─▶ #1 Scan accounts a
│   └── #2 Scan products p
└── #5 LogicalJoin [INNER, (o.user_id = u.id)]
    ├── #10 LogicalProject [u.id, u.name] ─▶ #4 Scan users u
    └── #11 LogicalProject [o.user_id, o.amount, o.product_id] ─▶ #6 Scan orders o
```

All four conjuncts survive (two migrate to the top join, the only place that can
evaluate them once the pairs are formed), the pruning projections travelled with
their relations, and node IDs #3/#5/#7 were reused.

### 7.2 Reordering away a Cartesian product the written order forced

```
FROM users u JOIN products p ON u.age > 30
JOIN orders o ON o.user_id = u.id AND o.product_id = p.id
```

The first written join has nothing connecting `u` and `p` — its only conjunct
touches one relation — so as written it is a cross product. Pushdown turns
`u.age > 30` into a filter on `users`; the DP then finds an order with no cross
product at all:

```
Before: join order ((u JOIN p) JOIN o)
After:  join order ((u JOIN o) JOIN p)
```

### 7.3 Two relations: nothing to do, and the optimizer says nothing

`FROM users u JOIN orders o ON u.id = o.user_id` has exactly one join order. The
enumerator runs, solves three subsets, finds the written order optimal, and
emits **no** `JoinReordered` event. Pruning still fires. A milestone that
reported an "optimization" here would be reporting noise.

### 7.4 Three relations forming a triangle: also nothing to do

`products ⋈ users ⋈ orders` with all three edges present: all three top-level
splits tie at 16,000 nominal units, and the tie-break chain selects the order
already written. No event. This is the anti-optimization case for join ordering,
and it is asserted in the suite rather than just observed.

### 7.5 Disconnected graph

When no order can avoid a cross product, the enumerator allows them, minimises
their count, marks `requiredCrossProduct`, represents each explicitly as a join
with an empty condition, and the event text states that the graph is disconnected
so no order avoids a Cartesian product. Tested.

---

## 8. Checklist coverage

| Spec requirement | Where |
|---|---|
| Explain motivation before implementing | §2.1, README "Why join order is the optimization that matters" |
| Explain the DP recurrence | §2.2, README "The search space" |
| Explain duplicate-work avoidance | §2.3 |
| Explain left-deep / right-deep / bushy | §2.4, README diagram + table |
| Explain complexity | §2.5, README "Complexity" |
| `JoinGraph` / `JoinRelation` / `JoinEdge` / `JoinCondition` | `core/src/opt/join_graph.hpp` |
| Reuse existing expression & schema structures | `JoinCondition` holds a `BoundExprPtr`; leaves hold `PlanNodePtr` subtrees with their schemas |
| Non-mutating extraction | D3; `JoinGraphExtractor.DoesNotMutateTheInputPlan` |
| No string-based relation matching | D2; `JoinGraph.SelfJoinKeepsTwoDistinctRelations` |
| Only semantically valid join trees | D7; `JoinEnumerator.SkipsSplitsWithNoConnectingCondition` |
| Unavoidable Cartesian products represented explicitly | §7.5; `JoinEnumerator.DisconnectedGraphProducesAnExplicitCrossProduct` |
| DP over relation subsets | `JoinEnumerator::enumerate` |
| Candidate representation with *unavailable* cost | `JoinPlanCandidate::estimates` (all-optional) + `UnavailableCostEstimator` |
| Join-condition preservation, structurally tested | `JoinReordering.AllConjunctsSurvive*` (5 tests) + §9.5 |
| Interaction with M4 pushdown / pruning | §6; `RuleInteraction.*` (6 tests, unchanged from M4) |
| Extend the existing event framework | `EventOutcome::JoinReordered`; no parallel mechanism |
| Deterministic output, defined tie-breaking | D8; §9.4 |
| Documented complexity | §2.5 |
| Tests: 2/3/4 relations | §7.1, §7.3, §7.4 + `JoinEnumerator.*Relations*` |
| Tests: aliases, self-joins | `JoinGraph.SelfJoinKeepsTwoDistinctRelations`, `AliasesAreUsedInRendering` |
| Tests: multiple predicates | `JoinReordering.MultipleConditionsOnOneJoin` |
| Tests: disconnected | §7.5 |
| Tests: enumeration, DP bookkeeping | `JoinEnumerator.SubsetsSolvedAndSplitsExaminedCounts` |
| Tests: condition preservation | as above |
| Tests: determinism | `JoinEnumerator.SelectionIsDeterministicAcrossRuns` + §9.4 |
| Tests: regression | all 331 pre-M5 tests pass unchanged |
| Enumeration debug / explain mode | `qpe --joins` |
| Do not fake performance improvements | §11 |
| README "Join Order Optimization" section | README, ~430 lines |
| No hardcoded table count | D12 |
| No PostgreSQL / WASM / React | none added |

---

## 9. Verification

### 9.1 Build

```
cmake -S . -B build && cmake --build build -j8
```

Clean with `-Wall -Wextra -Werror=switch`; no warnings.

### 9.2 Tests

```
387 tests from 30 test suites ran.
[  PASSED  ] 387 tests.
```

By group:

| Group | Tests |
|---|---|
| M2/M3 (lexer, parser, precedence, errors, JSON, binder, planner) | 147 |
| M4 (pushdown, pruning, anti-optimization, interaction, optimizer, validator) | 94 |
| M5 (join graph, enumerator, reordering, cost estimator) | 56 |
| Differential property test | 1 (1,500 queries) |
| remainder (serialization, predicate utils, helpers) | 89 |

### 9.3 Sanitizers and Valgrind

```
build-asan (-fsanitize=address,undefined):  387/387 passed
valgrind --leak-check=full ./qpe … --joins --json
  ERROR SUMMARY: 0 errors from 0 contexts
  exit 0
```

### 9.4 Determinism

The four-relation query above, run 25 times with `--joins --ids`:

```
25/25 runs byte-identical (join graph, full enumeration trace, selected plan, node IDs)
```

### 9.5 Predicate preservation

A checker walks the JSON of both plans, flattens every `AND` into conjuncts, and
compares the two as **multisets** — so a conjunct that merely moved still counts
as preserved, but one that vanished or appeared does not:

```
OK    1 conjuncts preserved exactly | two-relation join
OK    3 conjuncts preserved exactly | three relations, cross product removed
OK    4 conjuncts preserved exactly | four relations, bushy result
OK    5 conjuncts preserved exactly | three joins + three WHERE conjuncts
OK    3 conjuncts preserved exactly | self-join plus a third relation
OK    3 conjuncts preserved exactly | two-relation ON with a both-sides conjunct
OK    3 conjuncts preserved exactly | GROUP BY above three joins

RESULT: all predicates preserved
```

### 9.6 Differential execution testing

1,500 randomly generated queries per run are executed by a test-only reference
evaluator against the original plan and the optimized plan, and the results
compared as multisets:

```
1500 queries, 952 with pushes, 447 with join-condition merges, 288 grouped,
9416 result rows compared, 766 non-empty results, 469 non-empty AND rewritten,
1127 with columns pruned (514 of them non-empty),
390 with joins reordered (157 non-empty)
```

The non-vacuity assertions matter as much as the comparison: without them a
generator that produced only trivial queries would pass while testing nothing.
The suite fails if fewer than 5% of queries are reordered.

### 9.7 Mutation testing

Eleven deliberate bugs were planted in the join-order code, each rebuilt and run,
with the verdict taken from the binary's **exit code** (so a crash counts as
caught, not as survived):

| # | Mutation | Verdict |
|---|---|---|
| J1 | `connects`: drop the left-subset exclusion | killed (stack overflow — predicate duplication explodes) |
| J2 | `connects`: drop the right-subset exclusion | killed |
| J3 | `isBetter`: prefer **more** Cartesian products | killed, 4 tests |
| J4 | DP: skip the wrong half of each mirror split | killed, 16 tests |
| J5 | DP: allow gratuitous Cartesian products | killed, 4 tests |
| J6 | treat a single-relation conjunct as a graph edge | killed, 2 tests |
| J7 | never increment the cross-product count | killed, 2 tests |
| J8 | reordering: never rewrite (always report no change) | killed, 10 tests |
| J9 | reordering: drop residual conditions | killed, 2 tests |
| J10 | DP: never solve 2-relation subsets | killed, 36 tests |
| J11 | `isBetter`: remove the signature tie-break | killed, 2 tests |

**J6 survived the first run.** That is the most valuable result in this
milestone; see §10.5.

### 9.8 The `--joins` explain mode

```
qpe --sql "…" --joins
```

prints, once per enumeration: the relations with their aliases, the join edges
with their conditions, the subset-by-subset DP progress, every candidate with its
conditions and nominal cost, every split refused as a Cartesian product, the
selected plan signature, the estimator's name, and a footer stating that the
numbers are placeholders.

---

## 10. Bugs found and fixed during the milestone

### 10.1 A stale expected value that revealed the bushy win

My first version of the 4-relation test asserted that the winning bushy split was
`{p, a} |><| …`. It was not; the trace showed `{a, u} |><| {p, o}` and
`{a, p} |><| {u, o}` tying, with the signature tie-break choosing the latter. The
test was wrong, not the code — and correcting it is what surfaced the fact that
the bushy plan genuinely beats every left-deep alternative on this graph
(1.024e6 vs 1.114e6 in an earlier constant set, 37,000 vs 127,000 now). That
example became the README's worked case for allowing bushy trees.

### 10.2 The property test failed once reordering was enabled — correctly

After wiring up the rule, the differential test began failing. Inspecting the
output showed both plans returning the *same 19 rows in a different sequence*.
That is not a bug: join reordering permutes row order, and SQL without `ORDER BY`
guarantees no order. The oracle was wrong, so the oracle was fixed — results are
now compared as multisets, and `LIMIT` was removed from the generator because
`LIMIT` without `ORDER BY` makes *which* rows you get order-dependent and thus
genuinely unstable.

This is the failure mode I most wanted the suite to have: it forced me to decide
explicitly what "same result" means for a reordering optimizer, rather than
assuming.

### 10.3 The enumeration trace printed twice

Both fixpoint passes collected a trace and both were appended, so `--joins`
printed the whole enumeration twice. Fixed by clearing `result.trace` at the
start of each pass, so the surviving trace is the last pass's — the one that
describes the plan actually returned. Same discipline already used for `Blocked`
events in M4.

### 10.4 Tests that crashed instead of failing — and corrupted a mutation run

The reference evaluator called `abort()` on an unsupported node. An `abort()`
takes down the entire test binary, so every later test simply never runs. During
the first mutation run this made a mutant look like it had *survived* when in
fact it had crashed the suite before the tests that would have caught it. Now:

```cpp
/// Throw rather than abort: GoogleTest turns an escaped exception into a clean
/// failure for that one test, while abort() takes the whole binary down and hides
/// every later result — which once made a mutation-testing run report a mutant as
/// surviving when it had in fact crashed the suite.
[[noreturn]] void unsupported(const std::string& what) {
    throw std::runtime_error("reference evaluator: unsupported " + what);
}
```

The harness was also changed to judge by exit code rather than by counting
`[ FAILED ]` lines, for the same reason.

### 10.5 A real gap: the residual-condition path had no test (mutant J6)

Changing `if (touched >= 2)` to `if (touched >= 1)` in the extractor — i.e.
treating a conjunct that references only one relation as a join *edge* — passed
the entire suite. That mutation silently **loses a predicate**: such a conjunct
connects nothing, so no join in the rebuilt tree can carry it, and it is dropped.
The wrong answer would be *more* rows than the query asked for.

Every existing test happened to run pushdown first, which had already moved those
conjuncts out of the `ON` clause, so the residual path was never exercised. The
fix is a test that runs **reordering alone**, so the single-relation conjunct is
still in the `ON` clause where the extractor must notice it:

`JoinReordering.SingleRelationConjunctInAJoinConditionIsNotLost` builds a
3-relation plan with `ON u.id = o.user_id AND u.age > 30`, runs the reordering
rule by itself, and asserts no fallback, no validation errors, an identical
conjunct multiset before and after, and identical result multisets. J6 is now
killed.

This is the argument for mutation testing in one paragraph: 386 passing tests and
a clean sanitizer run did not tell me that a predicate-dropping change was
undetectable.

### 10.6 Smaller fixes

* Missing includes (`<functional>` for `std::function` in `rule.hpp`, `<set>`,
  `<cmath>`) — caught by the build.
* Catalog extension had to *append* `orders.product_id` rather than insert it;
  inserting would have shifted every later column index and silently invalidated
  dozens of existing tests that refer to columns by index.

---

## 11. Honesty about performance

The spec says: *do not fake performance improvements.* Concretely, here is what
this milestone does and does not claim.

**It does claim:** that the enumerator searches the whole space of valid join
orders for a region (up to the relation cap), that it never generates a
Cartesian product it can avoid, that it never loses or invents a predicate, that
its output is deterministic, and that its selection is the minimum of the space
*with respect to the estimator it was given*.

**It does not claim** any reduction in query cost, rows examined, or runtime. It
cannot, because:

* The estimator shipped today is `NominalCostEstimator`, a placeholder with four
  hardcoded constants. Its numbers are *nominal units*: they encode "a join with
  an equality condition is more selective than one without", nothing more.
* There is no execution engine to measure, and no PostgreSQL comparison yet
  (M8).

Rather than leave this in the documentation, it is wired into the output so it
cannot be lost:

* `CostEstimator::providesRealCosts()` is part of the interface.
* Every `JoinReordered` event produced with a placeholder estimator ends with
  *"…no cost saving is claimed here."*
* The JSON carries `"costEstimatesAreReal": false`.
* `--joins` prints `NOTE: costs above are NOMINAL PLACEHOLDER UNITS, not
  cardinalities or costs.`

What *is* a defensible statement today: on the 4-relation cycle the enumerator
selects a bushy plan whose only three-relation intermediate is eliminated, and
on the 3-relation example it removes a Cartesian product the written order
forced. Those are structural facts about the plan, verifiable by reading it, and
they are the right kind of claim to make before a cost model exists.

---

## 12. Implemented now vs deferred to Milestone 6

### Implemented now

| Capability | Notes |
|---|---|
| Join graph extraction from a logical plan | Non-mutating, inner joins only, maximal regions |
| Relations identified by `RelationId` / `RelationSet` | Self-joins and aliases correct |
| Join conditions as bound expressions on the graph | Reuses M2/M3 structures |
| Connectivity, connected components, connecting-condition lookup | Pure set logic |
| DPsub enumeration over relation subsets | Bottom-up, one plan per subset |
| Bushy, left-deep and right-deep plans all reachable | Arbitrary splits |
| Mirror-split elimination | Lowest-relation canonicalization |
| Cartesian-product avoidance, with explicit representation when unavoidable | Counted and minimised |
| Relation cap with a `Blocked` event | Default 12, configurable |
| Deterministic five-level tie-breaking ending in a total order | Byte-reproducible output |
| Node-ID-preserving rebuild | Post-order reuse of the region's join IDs |
| Residual-condition handling | No predicate can be lost |
| Signature-based no-change detection | Fixpoint termination |
| `CostEstimator` interface + two implementations | One returns nothing; one is a labelled placeholder |
| `JoinReordered` event with a full explanation | In the existing event framework |
| JSON: `joinsReordered`, `costEstimator`, `costEstimatesAreReal`, `trace` | — |
| `--joins` enumeration explain mode | Graph, subsets, candidates, refusals, selection |
| Plan validation of the rewritten plan, with fallback | Reuses M4's validator |
| 56 new structural tests; 387 total | Plus 1,500-query differential test and 11 mutants |

### Deferred to Milestone 6

| Deferred | Why it belongs to M6 |
|---|---|
| Real cardinality estimation | Needs catalog statistics: row counts, distinct values, histograms, null fractions |
| Real cost model | Needs per-operator cost formulas (sequential scan, hash join, nested loop) and a notion of I/O vs CPU |
| Selectivity estimation for conjunctions and ranges | Needs the statistics above plus independence/correlation assumptions worth discussing |
| Join-size estimation beyond a fixed ratio | The `JoinCostInput` already carries what this needs |
| Any quantitative before/after cost comparison in the UI | Meaningless until the above exists |

### Deferred beyond Milestone 6

Outer-join reordering (needs conflict/eligibility machinery; `JoinPushdownPolicy`
is the hook), interesting orders and physical plan alternatives, greedy or
genetic search above the relation cap, subqueries and semi/anti joins, an
explicit parser/walker depth guard, physical operators, WASM bridge, React UI,
PostgreSQL `EXPLAIN` comparison.

---

## 13. Known limitations

| Limitation | Consequence | What would fix it |
|---|---|---|
| Costs are nominal placeholders | Selection reflects join-graph structure, not estimated work | M6 behind the existing interface |
| Inner joins only | A region containing an outer join is simply not extracted; nothing is reordered, nothing is wrong | Conflict-detection machinery for outer joins |
| Relation cap 12 | Larger join graphs keep their written order (with a `Blocked` event) | Greedy / genetic search |
| One plan per subset — no interesting orders | Optimal only if cost is order-independent; true for logical plans, not for physical merge joins | Keep a plan per (subset, sort order) once physical planning exists |
| Events are a chronological log | An early event's explanation names the parent a node had *at that moment*; a later reordering may have moved it. Node IDs are stable, so the two are reconcilable, but the timeline should be read in order | Re-render explanations against the final plan, or link each event to a plan snapshot |
| Recursion bounded by the C stack | A pathologically deep `AND` chain can overflow the stack in the parser, plan walkers or the `BoundExpression` destructor | An explicit depth guard, as PostgreSQL's `max_stack_depth` |
| No physical operators | "Join" is still abstract — no hash vs nested-loop choice | M7+ |

---

## 14. Interview-ready summary

> I built the join-order optimizer as a **graph problem, not a tree-rewriting
> problem**. Relations are nodes, a predicate referencing two relations is an
> edge, and relations are identified by a per-table-reference id in a 64-bit
> bitmask — so self-joins work and nothing anywhere matches on table names.
>
> The search is **DPsub**: subsets of relations in increasing size, and for each
> subset every way of splitting it in two. The justification is optimal
> substructure — if the best plan for a set splits into two sides, each side must
> be the best plan for its own set — which means one plan per subset suffices,
> so `2ⁿ` table entries instead of the factorial number of join trees. Splits are
> arbitrary, so bushy plans are reachable; that costs `O(3ⁿ)` split combinations
> instead of `O(n·2ⁿ)`, and it is worth it because on a 4-relation cycle in my own
> test data the bushy plan beats every left-deep alternative. Mirror splits are
> skipped by keeping only the half whose left side contains the lowest-numbered
> relation. Above 12 relations the optimizer declines to enumerate and says so,
> which is what PostgreSQL does at `geqo_threshold`.
>
> Two things I'm most pleased with. First, **the cost model is an injected
> interface, and "I don't know" is representable**: every estimate field is
> `std::optional` and the interface has a `providesRealCosts()` method, so the
> placeholder estimator I ship today cannot be mistaken for a real one anywhere
> downstream — it says so in the event text, in the JSON and in the CLI output.
> I make no performance claim in this milestone, deliberately.
>
> Second, **mutation testing found a real bug my 386 passing tests could not
> see**. I changed a `>= 2` to a `>= 1` in the graph extractor — treating a
> conjunct that references only one relation as a join edge — and the whole suite
> still passed. That change silently drops a predicate, which means too many rows
> in the answer. Every existing test ran predicate pushdown first, which had
> already moved those conjuncts out of the `ON` clause, so the safety-net path was
> never exercised. I added a test that runs reordering in isolation, and it now
> catches it. That is the difference between tests that pass and tests that have
> teeth.

### How Milestone 6 builds on this

Implement one class deriving from `CostEstimator`, backed by catalog statistics.
`estimateJoin` already receives both relation sets and the connecting conjuncts,
which is exactly the input selectivity estimation needs. Set
`providesRealCosts()` to `true`, and the placeholder language disappears from the
events, the JSON and the CLI automatically. Tie-break criteria 2 and 3 start
doing real work, and only then does a quantitative before/after comparison become
an honest thing to show.
