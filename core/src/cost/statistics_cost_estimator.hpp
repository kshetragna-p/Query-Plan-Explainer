#pragma once
#include <memory>
#include <string>

#include "cardinality_estimator.hpp"
#include "cost_estimator.hpp"
#include "cost_model.hpp"

namespace qpe {

/// The real cost estimator: statistics + cardinality + cost model, behind the
/// `CostEstimator` interface Milestone 5 defined.
///
/// This class is deliberately thin. It owns no formulas of its own — it composes
/// a `CardinalityEstimator` (how many rows?) and a `CostModel` (how expensive is
/// that?) and adapts them to the interface the join enumerator already depends
/// on. That is what "design a clean cost-estimation interface Milestone 6 can
/// plug into" was for, and the measure of whether it worked is that
/// `join_enumerator.cpp` and `join_reordering.cpp` did not change at all.
///
/// ### How a join is costed during join ordering
///
/// The enumerator asks for the cost of joining two relation sets, before any
/// physical operator has been chosen. Costing that as "some abstract join" would
/// mean join ordering and operator selection disagreed — the order would be
/// picked under one cost function and the operators under another.
///
/// Instead `estimateJoin` costs **the cheaper of a hash join and a nested loop
/// join**, using the same `CostModel` the physical planner uses. So the number the
/// enumerator ranks orders by is the cost of the best way to execute that join,
/// and there is exactly one cost calculation in the system.
///
/// `providesRealCosts()` returns true: these numbers come from documented
/// formulas over supplied statistics. They are still *estimates* in **cost
/// units**, and the class says so wherever it reports them — but they are no
/// longer placeholders.
class StatisticsCostEstimator final : public CostEstimator {
public:
    StatisticsCostEstimator(std::shared_ptr<const StatisticsCatalog> stats,
                            CostModelConfig costConfig = {},
                            EstimationConfig estimationConfig = {});

    const char* name() const override { return label_.c_str(); }

    /// True. The formulas are documented and the inputs are supplied statistics.
    /// What it does NOT mean: that the units are seconds, or comparable with any
    /// other system's cost numbers.
    bool providesRealCosts() const override { return true; }

    /// Set the RelationId -> table mapping for the plan being costed. The
    /// optimizer supplies this; without it, column statistics cannot be looked up
    /// (a ColumnRef knows it is R0's `age`, not that R0 is `users`).
    void setRelationNames(CardinalityEstimator::RelationNames names);

    PlanEstimates estimateScan(const PlanNode& scan) const override;
    PlanEstimates estimateFilter(const PlanNode& filter, const PlanEstimates& input) const override;
    PlanEstimates estimateProjection(const PlanNode& projection,
                                     const PlanEstimates& input) const override;
    PlanEstimates estimateJoin(const JoinCostInput& join, const PlanEstimates& left,
                               const PlanEstimates& right) const override;
    PlanEstimates estimateSort(const PlanNode& sort, const PlanEstimates& input) const override;
    PlanEstimates estimateAggregate(const PlanNode& aggregate,
                                    const PlanEstimates& input) const override;
    PlanEstimates estimateLimit(const PlanNode& limit, const PlanEstimates& input) const override;

    const CardinalityEstimator& cardinality() const { return cardinality_; }
    const CostModel&            costModel() const { return costModel_; }
    const StatisticsCatalog&    statistics() const { return *stats_; }

    /// Which join algorithm the cost model prefers for these inputs, and what each
    /// would cost. Used both by `estimateJoin` and by the physical planner, so the
    /// two can never disagree.
    struct JoinChoice {
        CostEstimate hashCost;
        CostEstimate nestedLoopCost;
        /// True when the hash join is chosen. Ties go to the hash join, which is
        /// the documented tie-break (see `physical_planner.hpp`).
        bool         preferHash = true;
        /// True when the hash join builds on the right input. The build side is
        /// the smaller of the two, because the build side's size is what has to
        /// fit in memory.
        bool         buildOnRight = true;
        CostEstimate chosen() const { return preferHash ? hashCost : nestedLoopCost; }
    };
    JoinChoice chooseJoinAlgorithm(const CostEstimate& left, double leftRows,
                                  const CostEstimate& right, double rightRows,
                                  double outputRows) const;

private:
    std::shared_ptr<const StatisticsCatalog> stats_;
    CardinalityEstimator                     cardinality_;
    CostModel                                costModel_;
    std::string                              label_;
};

}  // namespace qpe
