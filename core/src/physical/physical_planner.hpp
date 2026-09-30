#pragma once
#include <memory>
#include <vector>

#include "../cost/statistics_cost_estimator.hpp"
#include "../opt/optimization_event.hpp"
#include "physical_node.hpp"

namespace qpe {

/// Turns an optimized logical plan into a costed physical plan.
///
/// ```
/// Logical Plan
///      |
///      v
/// Candidate Physical Operators      (one per logical node, several for a join)
///      |
///      v
/// Cost Estimation                   (the same CostModel the optimizer used)
///      |
///      v
/// Selected Physical Plan            (+ an event per choice, with the losers' costs)
/// ```
///
/// ### Why bottom-up, and what that costs us
///
/// The planner recurses bottom-up and commits to the cheapest operator at each
/// node. That is correct here because none of this milestone's physical operators
/// changes what its parent can do: a hash join and a nested loop join over the
/// same inputs produce the same rows in the same (unspecified) order, so the
/// parent's options and costs are unaffected by which one is chosen.
///
/// It stops being correct the moment **physical properties** matter. A merge join
/// wants sorted inputs, so a more expensive sorted child can make a cheaper
/// parent — the "interesting orders" problem. Greedy bottom-up selection cannot
/// see that; the fix is to keep the best plan per (node, required property) pair
/// rather than per node. We have no order-sensitive operator, so the simpler
/// algorithm is exactly right today, and this is the seam where it would change.
///
/// ### No SQL, no parsing, no rewriting
///
/// This component reads a logical plan and a cost model. It does not parse, does
/// not bind, and does not transform the logical plan — the rule-based rewrites and
/// join ordering already happened. Its only decision is which algorithm implements
/// each logical operator.
class PhysicalPlanner {
public:
    PhysicalPlanner(const StatisticsCostEstimator& estimator, uint32_t firstNodeId = 1)
        : estimator_(estimator), nextId_(firstNodeId) {}

    struct Result {
        PhysicalPlanPtr plan;
        /// One event per physical choice that had more than one candidate.
        std::vector<OptimizationEvent> events;
        /// True when at least one estimate rested on missing statistics, so a
        /// caller can caveat the whole plan rather than only the node.
        bool anyDefaultedEstimate = false;
    };

    Result plan(const LogicalPlan& logical);
    Result plan(const PlanNode& root);

    /// Deterministic ordering for two candidates:
    ///   1. lower total cost
    ///   2. lower startup cost
    ///   3. operator name, lexicographically
    ///
    /// Criterion 3 exists so that two candidates with identical costs always
    /// resolve the same way, whatever order they were generated in. `PhysicalHash…`
    /// sorts before `PhysicalNested…`, so an exact tie selects the hash join — and
    /// that is a documented consequence of a total order, not a preference for
    /// hash joins written into the code.
    static bool cheaper(PhysicalOperatorType aType, const CostEstimate& a,
                        PhysicalOperatorType bType, const CostEstimate& b);

private:
    PhysicalNodePtr build(const PlanNode& node, Result& result);
    PhysicalNodePtr buildJoin(const PlanNode& node, PhysicalNodePtr left, PhysicalNodePtr right,
                              Result& result);

    /// Assemble the two join candidates over already-built children. Both are
    /// fully costed; the loser is recorded on the winner.
    PhysicalNodePtr makeHashJoin(const PlanNode& node, const PhysicalNode& left,
                                 const PhysicalNode& right, const CardinalityEstimate& output,
                                 CostModel::Costed& costedOut) const;
    PhysicalNodePtr makeNestedLoopJoin(const PlanNode& node, const PhysicalNode& left,
                                       const PhysicalNode& right,
                                       const CardinalityEstimate& output,
                                       CostModel::Costed& costedOut) const;

    const StatisticsCostEstimator& estimator_;
    uint32_t                       nextId_ = 1;
};

}  // namespace qpe
