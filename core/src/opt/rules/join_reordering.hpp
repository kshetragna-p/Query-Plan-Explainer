#pragma once
#include <memory>

#include "../../cost/cost_estimator.hpp"
#include "../join_enumerator.hpp"
#include "../rule.hpp"

namespace qpe {

/// Chooses the join order for each INNER-join region by dynamic programming.
///
/// This is the first *cost-based* rule: the earlier two apply a transformation
/// whenever it is legal, while this one enumerates alternatives and asks an
/// estimator which to keep. It therefore runs after them (Architecture Decision
/// 12: heuristic rules to fixpoint first, cost-based reordering after).
///
/// It does not disturb the earlier rules. The columns each relation must supply
/// are a *union* over every ancestor, and reordering changes only which join
/// consumes which condition — never the union — so the projections pruning
/// inserted stay exactly right, and no filter is moved. Each graph node is the
/// whole single-relation subtree (`Project(Filter(Scan))` after Milestone 4), so
/// pushed-down predicates travel with their relation.
///
/// Outer joins are never descended into, so nothing about them changes.
class JoinReordering final : public OptimizationRule {
public:
    /// Takes the estimator by reference; the caller owns it. Milestone 6 swaps in
    /// the real one here and nothing else changes.
    JoinReordering(const CostEstimator& estimator, JoinEnumerator::Options options = {})
        : estimator_(estimator), options_(options) {}

    const char* name() const override { return "JoinOrderOptimization"; }
    RuleResult  apply(PlanNodePtr root, RuleContext& ctx) const override;

private:
    const CostEstimator&      estimator_;
    JoinEnumerator::Options   options_;
};

}  // namespace qpe
