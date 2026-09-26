# Milestone 4 — Completion Record: Rule-Based Optimizer

**Status:** Complete. 331/331 tests passing.
**Date:** 2026-09-26
**Scope:** INNER joins only; outer joins deferred with the architecture kept open
for them; the M2 parser unchanged. Two rules implemented — predicate pushdown and
projection/column pruning. No cost model, no join reordering, no physical
operators, no PostgreSQL.

## Pipeline stage reached

```
… ──▶ Logical Plan ──▶ Optimizer ──▶ { original plan, optimized plan, events }
                          ├─ PredicatePushdown
                          └─ ProjectionPruning
```

## Two M3 bugs found first — by building the validator before the rule

Before writing the optimizer I built a plan validator (every expression must be
computable from its input schema by relation + column index; IDs unique;
RelationSets consistent) and ran it over the M3 planner's output. It failed
immediately:

1. **Sort above Project.** `SELECT name FROM users ORDER BY age` produced a Sort
   whose key `age` did not exist in its input — the Project below had already
   dropped it. My M3 comment claiming Sort "sees the pre-projection columns" was
   wrong. **Fix:** Sort now sits *below* Project. Equivalent because, under bag
   semantics with no DISTINCT, projection never adds, removes or reorders rows;
   it's also what PostgreSQL does (sort-only columns become hidden "resjunk"
   entries). Four M3 tests encoded the old order and were updated; three
   regression tests were added.
2. **ORDER BY under GROUP BY was unchecked.** `… GROUP BY user_id ORDER BY
   amount` bound successfully and produced an invalid plan. **Fix:** the binder's
   "must appear in the GROUP BY clause" check now covers ORDER BY too.

Either bug would have silently corrupted pushdown results later. This is the
argument for writing the checker before the transformation.

## Files

**Created**

| Path | Purpose |
|---|---|
| `core/src/plan/plan_validator.{hpp,cpp}` | Structural well-formedness check |
| `core/src/opt/predicate_utils.{hpp,cpp}` | Conjunct split/combine, `isComputableFrom`, function detection |
| `core/src/opt/optimization_event.{hpp,cpp}` | Event + outcome (`Pushed`, `MergedIntoJoin`, `FiltersMerged`, `Blocked`) |
| `core/src/opt/join_pushdown_policy.{hpp,cpp}` | Per-join-type legality table — the outer-join extension point |
| `core/src/opt/rule.hpp` | `OptimizationRule` interface, `RuleContext`, `RuleResult` |
| `core/src/opt/rules/predicate_pushdown.{hpp,cpp}` | Rule 1 |
| `core/src/opt/required_columns.{hpp,cpp}` | Required-column set, with a reason per column |
| `core/src/opt/rules/projection_pruning.{hpp,cpp}` | Rule 2 |
| `core/src/opt/optimizer.{hpp,cpp}` | Fixpoint driver, `OptimizationResult`, safety net |
| `core/src/json/serialize_optimizer.{hpp,cpp}` | Both plans + events + summary |
| `tests/support/plan_builder.hpp` | Hand-built plans for shapes the planner does not emit |
| `tests/support/reference_evaluator.{hpp,cpp}` | **Test-only** executor for differential testing |
| `tests/unit/{predicate_utils,plan_validator,pushdown,pruning,optimizer,pushdown_property}_test.cpp` | 94 tests |

**Modified:** `plan_node.{hpp,cpp}` (added ID-preserving `clone()`),
`planner.cpp` (Sort below Project), `binder.cpp` (ORDER BY aggregation check),
`cli/main.cpp` (`--optimize`), CMake files, README, 4 M3 tests + 5 regression
tests.

## Design decisions

**1. One top-down pass with pending conjuncts, not a local "swap Filter and
Join" rewrite.** A local swap needs many fixpoint iterations to move a filter
down a deep tree and is easy to make non-terminating. Carrying pending conjuncts
down places every conjunct at its final position in a single pass; the second
pass exists only to confirm the fixpoint.

**2. Two independent guards on every move.** `RelationSet ⊆ child.relations`
(cheap, answers "could this child possibly have these columns?") **and**
`isComputableFrom(child.outputSchema)` (exact, answers "does it actually emit
them?"). The second matters as soon as projection pruning puts narrow Projects
under joins; the rule is already correct for that.

**3. A policy table instead of branching on join type.** `pushdownPolicyFor()`
returns five booleans per join type. INNER is all-true; every outer type is
all-false, so an outer join is left exactly as written. Adding LEFT JOIN means
filling in one row with the architecture's four-case table. A test builds a
LEFT OUTER plan by hand and confirms nothing moves.

**4. Both-side predicates become join conditions** (σ_p(R ⋈_θ S) ≡ R ⋈_{θ∧p} S).
Valid for INNER only — the policy encodes that. The predicate stops at the
*lowest* join where all its relations meet, which may be several levels down.

**5. Rules are an interface; expressions are a tagged union.** Deliberately
different. Expressions are a closed set pattern-matched in hot loops (switch).
Rules are an open set that grows every milestone and runs a few times per query
(virtual dispatch).

**6. Node identity is preserved.** A moved filter keeps its ID. When a filter
splits, the first piece (left side first — deterministic) keeps the ID; others
are minted from the plan's allocator. ON-clause conjuncts that become filters are
genuinely new nodes and always get new IDs.

**7. The driver owns events.** Rules append; the driver assigns sequence numbers,
keeps applied events from changing passes, and keeps `Blocked` notes only from
the final stable pass — so each "why not" note describes the final plan exactly
once instead of once per pass.

**8. The optimizer validates its own output and falls back.** If a rule ever
produces an ill-formed plan, the result carries the original plan, `fellBack =
true`, and the validator's messages. Tested with a deliberately corrupting rule.

**9. The reference evaluator lives only in `tests/`.** The engine still does not
execute queries. The evaluator exists to prove equivalence, supports no NULLs,
and is documented as such. It *drops* non-projected columns at a Project, which
is what makes over-pruning detectable: a removed-but-needed column aborts
evaluation instead of silently succeeding.

**10. Pruning inserts projections at the top of each single-relation subtree,
not directly above each scan.** This is the milestone's most consequential
decision. Directly above the scan, pushdown would immediately push the filter
below the new projection, pruning would insert another, and the plan would grow
without bound — two individually-correct rules oscillating. Inserting above the
filter chain means no filter is ever directly above an inserted projection, so
the rules cannot fight, and each rule is idempotent on its own output. The cost
is that single-relation queries get no inserted projection (their subtree root is
the final projection, which already narrows); documented as a limitation.

**11. Pruning only ever inserts; it never edits an existing projection list.**
That is what guarantees the plan's output schema is untouched — the invariant
every pruning test asserts.

**12. Required columns are `(relation, column index)` pairs with a reason
attached.** Not names: `orders o1 JOIN orders o2` has two `amount` columns and
only the relation ID separates them. The reason ("needed by the join condition of
#3") is what lets the pruning event explain itself structurally.

**13. Rule ordering: pushdown, then pruning.** Moving filters does not change
*which* columns the plan needs (the requirement is a union over all ancestors),
so pruning's analysis is unaffected by pushdown's output — but pruning inserts
nodes that pushdown would otherwise have to reason about. One pass of each
suffices; the driver's second pass is what proves convergence.

## Checklist coverage

| Requirement | Where |
|---|---|
| Single predicates | `RightOnly…`, `LeftOnly…`, `FilterAlreadyAtScanIsUnchanged` |
| AND / conjunct splitting | `ConjunctsSplitToBothSides`, `NestedAndIsFlattened`, `SameSideConjunctsStayTogether` |
| Left-only / right-only | as above, plus `SelfJoinSidesAreKeptApart` |
| Both relations | `CrossRelationPredicateMergesIntoJoinCondition`, `PredicateOnOuterRelationsStopsAtTheLowestJoinCoveringThem` |
| Cannot be pushed | `OrSpanningBothSides…`, `LimitBlocksPushdown`, `AggregateWithoutGroupByBlocksEvenAConstant`, `AggregateResultPredicate…`, `ScalarFunctionIsNotMovedAcrossAJoin`, `OuterJoinIsLeftUntouched` |
| Nested filters | `StackedFiltersOnOneTableMerge`, `StackedFiltersAboveAJoinSplitByRelation` |
| Filters above projections | `FilterAboveProjectionIsPushedBelowIt`, `…AndJoinGoesAllTheWayDown`, `FilterAboveSortIsPushedBelowIt` |
| Multiple join conditions | `MultipleEquiJoinConditionsStayInJoin`, `SingleSideOnConjunctsArePushedToTheirInputs`, `OnAndWhereConjunctsForTheSameSideMerge`, `ConstantOnlyJoinCondition…` |
| Schema/column tracking | `MovedFilterHasCorrectRelationSetAndSchema`, validator on every result, `ComputabilityIsByRelationNotByName` |
| Before/after | `DoesNotMutateItsInput`, `OriginalPlanInResultIsTheUnoptimizedPlan`, `EveryNonFilterNodeKeepsItsId` |
| Events & explanations | `EveryEventIsFullyExplained`, `ReasonsAreGeneratedFromStructure`, `BlockedNotesAppearOnce…`, `EventNodesFollowTheDocumentedContract`, JSON tests |
| **Pruning** — required-column propagation | `JoinColumnsSurvive…`, `WhereColumnsSurvive`, `OrderByColumnsSurvive…`, `GroupByColumnsSurvive`, `AggregateArgumentColumnsSurvive`, `MultipleJoinConditionColumnsSurvive`, `ThreeWayJoin…`, `SelfJoinSidesArePrunedSeparately`, `AliasedOutputColumnsStillResolve`, `ComputedExpressionColumnsSurvive` |
| **Pruning** — when not to insert | `SelectStarPrunesNothing…`, `SingleRelationQueryIsLeftAlone`, `NoProjectionWhenOnlyOneColumn…`, `ExistingProjectionsAreNeverNarrowed`, `IsIdempotent`, `RepeatedOptimizationNeverGrowsThePlan` |
| **Pruning** — anti-optimization | `JoinColumnIsNeverDropped`, `OrderByColumnIsNeverDropped`, `GroupByColumnIsNeverDropped`, `FilterColumnIsNeverDropped`, `FinalOutputSchemaIsNeverChanged` |
| **Rule interaction** | `PushdownThenPruningProduceTheExpectedShape`, `FilterColumnsAreKeptOnlyBelowTheFilter`, `BothRulesAreReportedAsApplied`, `MultipleFiltersAndJoins`, `FullPipelineIsIdempotent`, `EventsCarryStructuralExplanations` |

## Verification

**Build:** clean, zero warnings, `-Wall -Wextra -Werror=switch`.
**Tests:** 331/331 via `ctest`, clean under AddressSanitizer, UndefinedBehaviorSanitizer and Valgrind (0 leaks, 0 errors).

**Differential (execution) testing.** 1,500 generated queries per run; latest:
812 with predicates pushed, 374 with join-condition merges, 1,004 with columns
pruned, 831 returning rows, 458 both rewritten and non-empty, 6,594 result rows
compared row-for-row. The test asserts those coverage numbers so it cannot pass
vacuously.

**Mutation testing.** Every planted bug must make the suite fail:

| # | Planted bug | Result | Caught by execution? |
|---|---|---|---|
| P1 | Push filters below LIMIT | killed (2 tests) | no — hand-built plan tests |
| P2 | Push below an ungrouped aggregate | killed (1) | no — hand-built plan tests |
| P3 | Use relation-set *overlap* instead of subset | killed (44) | yes |
| P4 | Split OR as if it were AND | killed (7) | **yes, only execution** |
| P5 | Drop the volatile-function guard on ON conjuncts | killed (1) | no |
| R1 | Forget filter-predicate columns when pruning | killed (2) | no |
| R2 | Forget join-condition columns | killed (28) | yes |
| R3 | Forget ORDER BY columns | killed (3) | yes |
| R4 | Forget GROUP BY columns | killed (5) | yes |
| R5 | Insert projections inside single-relation chains | killed (26) | yes |
| R6 | Narrow existing projection lists too | killed (1) | no |

Two of these initially **survived**, which is the point of running them:

- **P5** exposed a genuine test gap: the volatile-function guard was only tested
  on the WHERE path, not the ON path. Two tests were added.
- **R6** showed the "never narrow an existing projection" guard was unreachable
  in practice and therefore untested. Rather than delete a guard that protects
  a real policy, a test now builds a plan with a wide hand-written projection
  under a join and asserts we leave it alone.

**Idempotence.** Optimizing three times over: identical printed plans, identical
node counts (7/7/7, 10/10/10, 11/11/11 for three representative queries), and
zero events after the first run.

## Bugs found and fixed during the milestone

- **Two M3 bugs** (above), found by the validator.
- **Explanation errors.** The ON-clause explanation always printed σ_p(R) even for
  the right input; the merge explanation omitted that a predicate had already
  crossed a higher join. Both fixed.
- **Dangling reference in a test helper.** `PlanBuilder b(Catalog::sampleCatalog())`
  bound a `const Catalog&` *member* to a temporary. A reference member never
  extends a temporary's lifetime. Fixed by storing the catalog by value.
- **Unspecified argument evaluation order.** In `b.sort(b.scan(…, 0, …), b.col(0, …))`,
  GCC evaluated `col(0)` before `scan` had registered relation 0. Fixed by
  declaring relations up front.
- **Tests that crashed instead of failing.** Under a planted bug, several tests
  dereferenced a null "filter above scan" and segfaulted the whole binary,
  hiding every later result — and my first mutation harness, which only read the
  summary line, reported that mutant as *surviving*. Tests now go through
  null-safe helpers, and the harness judges by exit code.
- **A weak property test.** The first generator joined unrelated integer columns
  and built deep AND trees, so only 96 of 600 queries were both rewritten and
  non-empty. Joins now use key columns with overlapping domains; the test now
  *asserts* that at least 30% of queries are both rewritten and non-empty.

## Known limitations

1. **INNER joins only** (by decision). Outer joins are left untouched — the
   policy table returns all-false, which is always correct.
2. **Single-relation queries are not pruned.** The subtree root is the final
   projection; see decision 10 for why inserting below it would let the two rules
   oscillate. A physical scan carrying a column list is the proper fix, and
   belongs with physical planning.
3. **Projection lists are never narrowed**, only inserted. A hand-written wide
   projection under a join stays wide.
4. **Multi-relation subtrees are not narrowed.** A projection is inserted only
   above single-relation subtrees, where the win is largest and the node count
   smallest.
5. **No cost model.** The rule always pushes when legal; it never asks whether
   it helps. Pushdown is almost always beneficial, but merging an OR into a join
   condition can turn a hash-joinable equality condition into a mixed one — a
   physical-planning concern for later.
6. **No NULL-aware reasoning** in the rules or the reference evaluator.
7. **Unknown scalar functions are treated as possibly volatile** and not moved
   across joins, because there is no function catalog.
8. **No predicate inference.** `u.id = o.user_id AND u.id = 5` does not derive
   `o.user_id = 5`. That transitive-closure rewrite is a natural next rule.
9. **Grouping-key matching is column-based.** A predicate on an expression that
   equals a grouping *expression* (e.g. `GROUP BY age + 1`) is conservatively
   not pushed.

## Interview-ready summary

- Pushdown is sound because an inner join is a filtered cross product and
  selections commute; the three laws are in the README.
- Split on AND, never on OR — and the differential test catches exactly that
  mistake, which the structural checks cannot.
- LIMIT and ungrouped aggregates are hard barriers; say *why* (which rows vs how
  many; one row even over empty input).
- The extension point for outer joins is a policy table, not a rewrite.
- Every correctness claim is backed by execution, not just inspection.

## How Milestone 5 (join ordering + cost model) builds on this

The optimizer framework is the part that matters, and it is done:

- **`OptimizationRule` is an open interface.** A `JoinReordering` rule is a new
  file plus one `addRule` call. Nothing in the driver changes.
- **The driver already separates heuristic from cost-based work** by rule order,
  which is where a cost-based rule belongs (Architecture Decision 12: heuristic
  rules to fixpoint first, cost-based reordering after).
- **`RelationSet` is already the join-graph primitive.** DP over subsets iterates
  bitmasks of exactly this type, and `relationSetSubsetOf` is the containment
  test the enumeration needs. The join-condition conjuncts pushdown leaves in
  place are the edges of that graph.
- **`PlanEstimates` slots exist and are null.** Filling them in changes no node
  layout and no JSON shape — `estimates` is already a stable object with null
  fields, and `CostDelta` on events is already `null` rather than absent.
- **`OptimizationEvent.costImpact` is ready** for "reordering cut the estimated
  intermediate result from N to M", which is the explanation a join reorderer
  owes the user.
- **The safety net generalizes.** Any new rule is validated by the same
  `validatePlan` and falls back to the previous plan if it misbehaves.
- **The differential test generalizes.** It executes whatever the default rule
  set produces, so adding a reordering rule immediately puts it under 1,500
  random queries with row-for-row comparison — and reordering is exactly the kind
  of rewrite where a subtle mistake changes results.
- **Mutation testing generalizes**: the harness is a shell loop over source
  edits, so new rules get the same treatment.

The one thing M5 must add on its own is a cardinality estimator, because
DP-based ordering is meaningless without one — which is why the architecture
notes M5 and M6 interleave.

---

### Implemented now

Predicate pushdown for INNER joins (all four cases from §7), conjunct splitting,
ON-clause pushdown, merging both-side predicates into join conditions, filter
merging, barriers at LIMIT / ungrouped aggregates / aggregate results / unknown
functions / non-INNER joins; required-column analysis; projection insertion;
plan validator; optimizer driver with rule ordering, convergence and a fallback;
structured optimization events with generated explanations; before/after plans;
JSON for all of it; CLI `--optimize`.

### Deferred to later milestones

Join-order optimization and cost-based enumeration (M5), cardinality and cost
estimation (M6), physical operator selection (M7), outer-join predicate movement
(policy hook in place), PostgreSQL integration (M7), React visualization (M8),
predicate inference / transitive closure, subquery flattening, and a function
catalog with volatility information.
