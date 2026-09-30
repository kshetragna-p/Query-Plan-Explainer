#include "statistics_cost_estimator.hpp"

#include <algorithm>

#include "../opt/predicate_utils.hpp"

namespace qpe {

namespace {

/// Pack a cardinality and a cost into the `PlanEstimates` the interface uses.
PlanEstimates pack(const CardinalityEstimate& rows, const CostEstimate& cost) {
    PlanEstimates e;
    e.estimatedRows = rows.rows;
    e.startupCost   = cost.startup;
    e.totalCost     = cost.total;
    return e;
}

CostEstimate costOf(const PlanEstimates& e) {
    return CostEstimate(e.startupCost.value_or(0.0), e.totalCost.value_or(0.0));
}

}  // namespace

StatisticsCostEstimator::StatisticsCostEstimator(std::shared_ptr<const StatisticsCatalog> stats,
                                                 CostModelConfig costConfig,
                                                 EstimationConfig estimationConfig)
    : stats_(std::move(stats)),
      cardinality_(*stats_, estimationConfig),
      costModel_(std::move(costConfig)),
      label_(std::string("StatisticsCostEstimator (") + stats_->name() + ")") {}

void StatisticsCostEstimator::setRelationNames(CardinalityEstimator::RelationNames names) {
    cardinality_.setRelationNames(std::move(names));
}

// ------------------------------------------------------------------- scan ----

PlanEstimates StatisticsCostEstimator::estimateScan(const PlanNode& scan) const {
    const CardinalityEstimate rows = cardinality_.estimateScanRows(scan.tableName);

    std::optional<double> pages;
    if (const TableStatistics* t = stats_->tableStatistics(scan.tableName)) pages = t->pageCount;

    return pack(rows, costModel_.seqScan(rows.rows, pages).cost);
}

// ----------------------------------------------------------------- filter ----

PlanEstimates StatisticsCostEstimator::estimateFilter(const PlanNode& filter,
                                                      const PlanEstimates& input) const {
    const double inputRows = input.estimatedRows.value_or(0.0);
    const CardinalityEstimate in(inputRows, EstimateConfidence::FromStatistics);
    const CardinalityEstimate out = cardinality_.estimateFilterRows(in, filter.predicate.get());

    int conjuncts = 1;
    if (filter.predicate) conjuncts = static_cast<int>(splitConjuncts(*filter.predicate).size());

    return pack(out, costModel_.filter(costOf(input), inputRows, conjuncts).cost);
}

// ------------------------------------------------------------- projection ----

PlanEstimates StatisticsCostEstimator::estimateProjection(const PlanNode&,
                                                           const PlanEstimates& input) const {
    const double rows = input.estimatedRows.value_or(0.0);
    const CardinalityEstimate out(rows, EstimateConfidence::FromStatistics);
    return pack(out, costModel_.project(costOf(input), rows).cost);
}

// ------------------------------------------------------------------- join ----

StatisticsCostEstimator::JoinChoice StatisticsCostEstimator::chooseJoinAlgorithm(
    const CostEstimate& left, double leftRows, const CostEstimate& right, double rightRows,
    double outputRows) const {
    JoinChoice choice;

    // Build on the smaller input: the build side is what must be held in memory.
    // A deterministic tie-break on equal sizes keeps the choice reproducible.
    choice.buildOnRight = (rightRows <= leftRows);
    if (choice.buildOnRight) {
        choice.hashCost = costModel_.hashJoin(right, rightRows, left, leftRows, outputRows).cost;
    } else {
        choice.hashCost = costModel_.hashJoin(left, leftRows, right, rightRows, outputRows).cost;
    }

    // Nested loop: the smaller input should be the OUTER side, because the outer
    // side's row count multiplies the inner side's total cost. Trying both
    // orientations and keeping the cheaper is what lets a nested loop join be
    // genuinely competitive when one input is tiny.
    const CostModel::Costed nlLeftOuter =
        costModel_.nestedLoopJoin(left, leftRows, right, rightRows, outputRows);
    const CostModel::Costed nlRightOuter =
        costModel_.nestedLoopJoin(right, rightRows, left, leftRows, outputRows);
    choice.nestedLoopCost = (nlLeftOuter.cost.total <= nlRightOuter.cost.total)
                                ? nlLeftOuter.cost
                                : nlRightOuter.cost;

    // Ties go to the hash join. Documented rather than incidental, so the choice
    // is reproducible and so nobody has to wonder which way `<` broke.
    choice.preferHash = (choice.hashCost.total <= choice.nestedLoopCost.total);
    return choice;
}

PlanEstimates StatisticsCostEstimator::estimateJoin(const JoinCostInput& join,
                                                     const PlanEstimates& left,
                                                     const PlanEstimates& right) const {
    const double leftRows  = left.estimatedRows.value_or(0.0);
    const double rightRows = right.estimatedRows.value_or(0.0);

    const CardinalityEstimate l(leftRows, EstimateConfidence::FromStatistics);
    const CardinalityEstimate r(rightRows, EstimateConfidence::FromStatistics);
    const CardinalityEstimate out = cardinality_.estimateJoinRows(
        l, r, join.conditions, join.leftRelations, join.rightRelations);

    // Cost the join as its cheapest physical implementation, so join ordering and
    // operator selection are ranked by the same function.
    const JoinChoice choice =
        chooseJoinAlgorithm(costOf(left), leftRows, costOf(right), rightRows, out.rows);

    return pack(out, choice.chosen());
}

// ------------------------------------------------------- sort / agg / limit ---

PlanEstimates StatisticsCostEstimator::estimateSort(const PlanNode&,
                                                     const PlanEstimates& input) const {
    const double rows = input.estimatedRows.value_or(0.0);
    const CardinalityEstimate out(rows, EstimateConfidence::FromStatistics);
    return pack(out, costModel_.sort(costOf(input), rows).cost);
}

PlanEstimates StatisticsCostEstimator::estimateAggregate(const PlanNode& aggregate,
                                                          const PlanEstimates& input) const {
    const double inputRows = input.estimatedRows.value_or(0.0);
    const CardinalityEstimate in(inputRows, EstimateConfidence::FromStatistics);
    const CardinalityEstimate out =
        cardinality_.estimateAggregateRows(in, aggregate.groupingKeys);
    return pack(out, costModel_.aggregate(costOf(input), inputRows, out.rows).cost);
}

PlanEstimates StatisticsCostEstimator::estimateLimit(const PlanNode& limit,
                                                      const PlanEstimates& input) const {
    const double inputRows = input.estimatedRows.value_or(0.0);
    const CardinalityEstimate in(inputRows, EstimateConfidence::FromStatistics);
    const CardinalityEstimate out = cardinality_.estimateLimitRows(in, limit.limitCount);
    return pack(out, costModel_.limit(costOf(input), inputRows, out.rows).cost);
}

}  // namespace qpe
