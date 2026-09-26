#pragma once
#include "../rule.hpp"

namespace qpe {

/// Moves filter predicates as close to the scans as is provably safe.
///
/// Algorithm — one top-down pass carrying *pending* conjuncts:
///   - A Filter is dissolved: its predicate is split into conjuncts that join
///     the pending list, and the Filter node itself disappears (its ID travels
///     with its conjuncts and is reused wherever they land).
///   - Every other operator decides, per pending conjunct, whether it may pass
///     below it. Those that may are handed to the child; those that may not
///     stop and are placed in a Filter directly above the operator.
///
/// Per operator:
///   Scan      — end of the line; everything is placed here.
///   Join      — asks JoinPushdownPolicy. For INNER: a conjunct using only one
///               input goes to that input; one using both becomes part of the
///               join condition. The join's own ON conjuncts that use only one
///               input are pushed down as well.
///   Project   — passes a conjunct if every column it uses exists below.
///   Sort      — passes everything (filtering commutes with ordering).
///   Aggregate — passes a conjunct only if it uses nothing but grouping-key
///               columns, and never when there are no grouping keys.
///   Limit     — passes nothing: filter-then-limit keeps different rows.
///
/// Every move is guarded by two independent checks: the conjunct's RelationSet
/// must be a subset of the child's, AND the conjunct must be computable from
/// the child's output schema (by relation + column index). The second check is
/// what keeps the rule correct once projection pruning starts placing narrow
/// Projects under joins.
///
/// Idempotent by construction: on an already-pushed plan every conjunct lands
/// exactly where it already is, and nothing is reported as changed.
class PredicatePushdown final : public OptimizationRule {
public:
    const char* name() const override { return "PredicatePushdown"; }
    RuleResult  apply(PlanNodePtr root, RuleContext& ctx) const override;
};

}  // namespace qpe
