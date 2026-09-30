#include "cardinality_estimator.hpp"

#include <algorithm>
#include <functional>
#include <cmath>
#include <sstream>

#include "../opt/predicate_utils.hpp"

namespace qpe {

namespace {

std::string plain(double v) {
    std::ostringstream s;
    if (v == std::floor(v) && std::abs(v) < 1e15) {
        s << static_cast<long long>(v);
    } else {
        s.setf(std::ios::fixed);
        s.precision(2);
        s << v;
    }
    return s.str();
}

std::string frac(double v) {
    std::ostringstream s;
    if (v != 0.0 && std::abs(v) < 1e-4) {
        s.setf(std::ios::scientific);
        s.precision(3);
    } else {
        s.setf(std::ios::fixed);
        s.precision(6);
    }
    s << v;
    return s.str();
}

/// Is this conjunct an equality between one column of the left input and one
/// column of the right input? That is the only shape the containment-assumption
/// join formula applies to.
struct JoinKeyPair {
    const BoundExpression* leftColumn  = nullptr;
    const BoundExpression* rightColumn = nullptr;
    bool                   valid       = false;
};

JoinKeyPair equiJoinKeys(const BoundExpression& conjunct, RelationSet leftRelations,
                         RelationSet rightRelations) {
    JoinKeyPair out;
    if (conjunct.kind != BoundExprKind::BinaryOp) return out;
    if (conjunct.binaryOp != BinaryOperator::Equal) return out;
    const BoundExpression* a = conjunct.left.get();
    const BoundExpression* b = conjunct.right.get();
    if (!a || !b) return out;
    if (a->kind != BoundExprKind::ColumnRef || b->kind != BoundExprKind::ColumnRef) return out;

    const RelationSet aSet = relationSetOf(a->relation);
    const RelationSet bSet = relationSetOf(b->relation);
    if ((aSet & leftRelations) && (bSet & rightRelations)) {
        out.leftColumn = a;
        out.rightColumn = b;
        out.valid = true;
    } else if ((aSet & rightRelations) && (bSet & leftRelations)) {
        out.leftColumn = b;
        out.rightColumn = a;
        out.valid = true;
    }
    return out;
}

}  // namespace

CardinalityEstimator::RelationNames CardinalityEstimator::collectRelationNames(
    const PlanNode& root) {
    RelationNames names;
    std::function<void(const PlanNode&)> walk = [&](const PlanNode& n) {
        if (n.op == LogicalOperatorType::LogicalScan) names[n.relation] = n.tableName;
        for (const auto& c : n.children) walk(*c);
    };
    walk(root);
    return names;
}

// ------------------------------------------------------------------- scan ----

CardinalityEstimate CardinalityEstimator::estimateScanRows(const std::string& table) const {
    if (const std::optional<double> rows = stats_.rowCount(table)) {
        return {std::max(config_.minimumRows, *rows), EstimateConfidence::FromStatistics,
                "rowCount(" + table + ") = " + plain(*rows)};
    }
    return {config_.defaultTableRowCount, EstimateConfidence::Defaulted,
            "no rowCount for " + table + "; assuming the default " +
                plain(config_.defaultTableRowCount) + " rows"};
}

// ----------------------------------------------------------------- filter ----

CardinalityEstimate CardinalityEstimator::estimateFilterRows(
    const CardinalityEstimate& input, const BoundExpression* predicate) const {
    if (!predicate) return input;

    const SelectivityEstimate sel = selectivity_.estimate(*predicate, relationNames_);
    double rows = input.rows * sel.fraction;

    // Clamp to [minimumRows, inputRows]: a filter cannot emit more rows than it
    // reads, and must not report zero (see the header).
    //
    // The upper clamp is defence in depth, not live logic: `SelectivityEstimator`
    // guarantees fraction in [0, 1] (enforced by
    // Selectivity.EveryEstimateStaysWithinZeroAndOne), so the product cannot exceed
    // the input. Mutation testing confirmed the line is unreachable today — it is
    // kept because a future selectivity path that forgot to clamp would otherwise
    // produce a filter that invents rows, which is a wrong-answer bug rather than a
    // cost bug.
    rows = std::min(rows, input.rows);
    rows = std::max(rows, config_.minimumRows);

    return {rows, combine(input.confidence, sel.confidence),
            plain(input.rows) + " rows x " + frac(sel.fraction) + " selectivity = " +
                plain(rows) + "  [" + sel.explanation + "]"};
}

// ------------------------------------------------------------------- join ----

CardinalityEstimate CardinalityEstimator::estimateJoinRows(
    const CardinalityEstimate& left, const CardinalityEstimate& right,
    const std::vector<const BoundExpression*>& conjuncts, RelationSet leftRelations,
    RelationSet rightRelations) const {
    const double product = left.rows * right.rows;

    if (conjuncts.empty()) {
        // A Cartesian product. No assumption involved: the output is exactly the
        // product of the inputs.
        return {std::max(config_.minimumRows, product),
                combine(left.confidence, right.confidence),
                "Cartesian product: " + plain(left.rows) + " x " + plain(right.rows) + " = " +
                    plain(product)};
    }

    double             selectivityProduct = 1.0;
    EstimateConfidence confidence = combine(left.confidence, right.confidence);
    std::ostringstream why;
    why << plain(left.rows) << " x " << plain(right.rows);

    for (const BoundExpression* conjunct : conjuncts) {
        const JoinKeyPair keys = equiJoinKeys(*conjunct, leftRelations, rightRelations);
        if (keys.valid) {
            const auto ndvLeft =
                selectivity_.distinctValues(*keys.leftColumn, relationNames_, left.rows);
            const auto ndvRight =
                selectivity_.distinctValues(*keys.rightColumn, relationNames_, right.rows);
            const double ndv = std::max(1.0, std::max(ndvLeft.value, ndvRight.value));
            selectivityProduct /= ndv;
            confidence = combine(confidence, combine(ndvLeft.confidence, ndvRight.confidence));
            why << " / max(NDV=" << plain(ndvLeft.value) << ", NDV=" << plain(ndvRight.value)
                << ")";
        } else {
            // Not an equi-join between the two sides: a range join condition, or
            // a condition spanning three relations. Treat it as an ordinary
            // predicate over the product.
            const SelectivityEstimate sel = selectivity_.estimate(*conjunct, relationNames_);
            selectivityProduct *= sel.fraction;
            confidence = combine(confidence, sel.confidence);
            why << " x " << frac(sel.fraction);
        }
    }

    double rows = product * selectivityProduct;
    // An inner equi-join cannot produce more rows than the cross product, and
    // must not report zero.
    //
    // As with the filter clamp above, the upper bound is unreachable today:
    // `selectivityProduct` starts at 1 and is only ever divided by an NDV >= 1 or
    // multiplied by a selectivity in [0, 1]. Kept for the same reason.
    rows = std::min(rows, product);
    rows = std::max(rows, config_.minimumRows);
    why << " = " << plain(rows);

    return {rows, confidence, why.str()};
}

// -------------------------------------------------------------- aggregate ----

CardinalityEstimate CardinalityEstimator::estimateAggregateRows(
    const CardinalityEstimate& input, const std::vector<BoundExprPtr>& groupingKeys) const {
    if (groupingKeys.empty()) {
        // An ungrouped aggregate collapses everything to a single row. Exact.
        return {1.0, EstimateConfidence::FromStatistics,
                "ungrouped aggregate produces exactly 1 row"};
    }

    // Distinct groups = product of each key's distinct count, capped at the input
    // row count. The product assumes the keys are independent, which is the same
    // assumption as everywhere else and is wrong in the same way: grouping by
    // (city, country) has far fewer groups than NDV(city) x NDV(country).
    double             groups = 1.0;
    EstimateConfidence confidence = input.confidence;
    std::ostringstream why;
    why << "groups = ";
    for (size_t i = 0; i < groupingKeys.size(); ++i) {
        const BoundExpression& key = *groupingKeys[i];
        double                 ndv;
        if (key.kind == BoundExprKind::ColumnRef) {
            const auto d = selectivity_.distinctValues(key, relationNames_, input.rows);
            ndv          = d.value;
            confidence   = combine(confidence, d.confidence);
        } else {
            // A computed grouping key (`GROUP BY age / 10`): no statistics apply.
            ndv        = std::max(1.0, input.rows * config_.defaultGroupingFraction);
            confidence = combine(confidence, EstimateConfidence::Defaulted);
        }
        if (i) why << " x ";
        why << plain(ndv);
        groups *= ndv;
    }

    groups = std::min(groups, input.rows);
    groups = std::max(groups, config_.minimumRows);
    why << " (capped at the input's " << plain(input.rows) << " rows) = " << plain(groups);
    return {groups, confidence, why.str()};
}

// ------------------------------------------------------------------ limit ----

CardinalityEstimate CardinalityEstimator::estimateLimitRows(const CardinalityEstimate& input,
                                                            int64_t limit) const {
    const double n = static_cast<double>(limit);
    if (n <= 0.0) {
        return {config_.minimumRows, input.confidence,
                "LIMIT " + std::to_string(limit) + " produces no rows"};
    }
    const double rows = std::max(config_.minimumRows, std::min(input.rows, n));
    return {rows, input.confidence,
            "min(" + plain(input.rows) + " child rows, LIMIT " + plain(n) + ") = " + plain(rows)};
}

// ------------------------------------------------------------- propagation ----

CardinalityEstimate CardinalityEstimator::estimate(const PlanNode& node) const {
    switch (node.op) {
        case LogicalOperatorType::LogicalScan:
            return estimateScanRows(node.tableName);

        case LogicalOperatorType::LogicalFilter:
            return estimateFilterRows(estimate(*node.children[0]), node.predicate.get());

        case LogicalOperatorType::LogicalProject:
            // A projection changes tuple width, not row count. Under SQL's bag
            // semantics there is no implicit DISTINCT, so this is exact.
            return estimate(*node.children[0]);

        case LogicalOperatorType::LogicalJoin: {
            std::vector<BoundExprPtr> owned;
            if (node.predicate) owned = splitConjuncts(*node.predicate);
            std::vector<const BoundExpression*> conjuncts;
            conjuncts.reserve(owned.size());
            for (const auto& c : owned) conjuncts.push_back(c.get());
            return estimateJoinRows(estimate(*node.children[0]), estimate(*node.children[1]),
                                    conjuncts, node.children[0]->relations,
                                    node.children[1]->relations);
        }

        case LogicalOperatorType::LogicalAggregate:
            return estimateAggregateRows(estimate(*node.children[0]), node.groupingKeys);

        case LogicalOperatorType::LogicalSort:
            // A sort permutes rows; it neither adds nor removes any.
            return estimate(*node.children[0]);

        case LogicalOperatorType::LogicalLimit:
            return estimateLimitRows(estimate(*node.children[0]), node.limitCount);
    }
    return {config_.defaultTableRowCount, EstimateConfidence::Defaulted, "unknown operator"};
}

CardinalityEstimate CardinalityEstimator::annotate(PlanNode& node) const {
    // Single pass: each child's estimate is computed once and reused, rather than
    // calling `estimate(node)` at every level (which would re-walk the whole
    // subtree per node and make annotation quadratic in plan size).
    std::vector<CardinalityEstimate> childEstimates;
    childEstimates.reserve(node.children.size());
    for (auto& child : node.children) childEstimates.push_back(annotate(*child));

    CardinalityEstimate e;
    switch (node.op) {
        case LogicalOperatorType::LogicalScan:
            e = estimateScanRows(node.tableName);
            break;
        case LogicalOperatorType::LogicalFilter:
            e = estimateFilterRows(childEstimates[0], node.predicate.get());
            break;
        case LogicalOperatorType::LogicalProject:
        case LogicalOperatorType::LogicalSort:
            e = childEstimates[0];
            break;
        case LogicalOperatorType::LogicalJoin: {
            std::vector<BoundExprPtr> owned;
            if (node.predicate) owned = splitConjuncts(*node.predicate);
            std::vector<const BoundExpression*> conjuncts;
            conjuncts.reserve(owned.size());
            for (const auto& c : owned) conjuncts.push_back(c.get());
            e = estimateJoinRows(childEstimates[0], childEstimates[1], conjuncts,
                                 node.children[0]->relations, node.children[1]->relations);
            break;
        }
        case LogicalOperatorType::LogicalAggregate:
            e = estimateAggregateRows(childEstimates[0], node.groupingKeys);
            break;
        case LogicalOperatorType::LogicalLimit:
            e = estimateLimitRows(childEstimates[0], node.limitCount);
            break;
    }
    node.estimates.estimatedRows = e.rows;
    return e;
}

}  // namespace qpe
