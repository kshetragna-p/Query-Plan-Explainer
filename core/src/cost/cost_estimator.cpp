#include "cost_estimator.hpp"

#include <algorithm>

#include "../opt/predicate_utils.hpp"

namespace qpe {

PlanEstimates CostEstimator::estimateSubtree(const PlanNode& node) const {
    switch (node.op) {
        case LogicalOperatorType::LogicalScan:
            return estimateScan(node);
        case LogicalOperatorType::LogicalFilter:
            return estimateFilter(node, estimateSubtree(*node.children[0]));
        case LogicalOperatorType::LogicalProject:
            return estimateProjection(node, estimateSubtree(*node.children[0]));
        case LogicalOperatorType::LogicalJoin: {
            JoinCostInput in;
            in.leftRelations  = node.children[0]->relations;
            in.rightRelations = node.children[1]->relations;
            std::vector<BoundExprPtr> conjuncts;
            if (node.predicate) conjuncts = splitConjuncts(*node.predicate);
            for (const auto& c : conjuncts) in.conditions.push_back(c.get());
            in.crossProduct = in.conditions.empty();
            return estimateJoin(in, estimateSubtree(*node.children[0]),
                                estimateSubtree(*node.children[1]));
        }
        case LogicalOperatorType::LogicalSort:
        case LogicalOperatorType::LogicalLimit:
        case LogicalOperatorType::LogicalAggregate:
            // Not part of a join region; pass the input estimate through rather
            // than inventing a model for them here. Milestone 6 handles them.
            return node.children.empty() ? PlanEstimates{}
                                         : estimateSubtree(*node.children[0]);
    }
    return {};
}

// --------------------------------------------------------------- nominal ----

PlanEstimates NominalCostEstimator::estimateScan(const PlanNode&) const {
    PlanEstimates e;
    e.estimatedRows = kNominalRelationRows;
    e.startupCost   = 0.0;
    e.totalCost     = kNominalRelationRows * kCpuPerRow;
    return e;
}

PlanEstimates NominalCostEstimator::estimateFilter(const PlanNode&,
                                                   const PlanEstimates& input) const {
    PlanEstimates e;
    if (!input.estimatedRows.has_value()) return e;
    e.estimatedRows = *input.estimatedRows / kFilterReduction;
    e.startupCost   = input.startupCost;
    e.totalCost     = input.totalCost.value_or(0.0) + *input.estimatedRows * kCpuPerRow;
    return e;
}

PlanEstimates NominalCostEstimator::estimateProjection(const PlanNode&,
                                                       const PlanEstimates& input) const {
    // A projection changes tuple width, not row count.
    PlanEstimates e = input;
    if (input.estimatedRows.has_value()) {
        e.totalCost = input.totalCost.value_or(0.0) + *input.estimatedRows * kCpuPerRow;
    }
    return e;
}

PlanEstimates NominalCostEstimator::estimateJoin(const JoinCostInput& join,
                                                 const PlanEstimates& left,
                                                 const PlanEstimates& right) const {
    PlanEstimates e;
    if (!left.estimatedRows.has_value() || !right.estimatedRows.has_value()) return e;

    const double product = *left.estimatedRows * *right.estimatedRows;
    double reduction = 1.0;
    if (!join.crossProduct) {
        for (size_t i = 0; i < join.conditions.size(); ++i) reduction *= kEquiJoinReduction;
    }
    const double rows = std::max(1.0, product / reduction);

    e.estimatedRows = rows;
    e.startupCost   = left.startupCost;
    // Cost charged for touching both inputs and producing the result. The point
    // of the formula is that a large intermediate result is expensive, so an
    // order that keeps intermediates small wins.
    e.totalCost = left.totalCost.value_or(0.0) + right.totalCost.value_or(0.0) +
                  rows * kCpuPerRow;
    return e;
}

}  // namespace qpe
