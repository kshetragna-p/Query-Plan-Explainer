#pragma once
#include <map>
#include <string>
#include <vector>

#include "../plan/plan_node.hpp"
#include "../stats/statistics.hpp"
#include "estimate.hpp"
#include "selectivity.hpp"

namespace qpe {

/// Estimates how many rows each operator produces.
///
/// Answers exactly one question — "how many rows?" — and knows nothing about
/// cost. That separation is the point: cardinality depends on the *data*, cost
/// depends on the *algorithm*, and a join reordered without changing its
/// algorithm has the same cardinality and a different cost. Fusing them, which
/// is the obvious shortcut, makes it impossible to say which of the two a plan
/// choice actually turned on.
///
/// ### Per-operator rules
///
/// | Operator | Output rows |
/// |---|---|
/// | Scan      | `rowCount` from statistics, else the configured default |
/// | Filter    | `childRows x selectivity(predicate)`, floored at 1 |
/// | Join      | see `estimateJoinRows` |
/// | Project   | `childRows` — a projection changes tuple width, not row count |
/// | Sort      | `childRows` — a sort permutes rows |
/// | Limit     | `min(childRows, limitCount)` |
/// | Aggregate | distinct groups, or 1 row when there is no GROUP BY |
///
/// Every result is floored at `EstimationConfig::minimumRows` (1). A zero-row
/// estimate would make every operator above it free and so make an arbitrarily
/// bad plan look optimal.
class CardinalityEstimator {
public:
    using RelationNames = std::map<RelationId, std::string>;

    CardinalityEstimator(const StatisticsCatalog& stats, EstimationConfig config = {})
        : stats_(stats), config_(config), selectivity_(stats, config) {}

    /// Set the RelationId -> table name mapping for the plan being estimated.
    /// Collected from the plan's scans, because only the plan knows that R0 is
    /// `users` (and, in a self-join, that R1 is `users` too).
    void setRelationNames(RelationNames names) { relationNames_ = std::move(names); }
    const RelationNames& relationNames() const { return relationNames_; }

    /// Collect the mapping from a plan's scan nodes.
    static RelationNames collectRelationNames(const PlanNode& root);

    /// Bottom-up estimate for a whole subtree.
    CardinalityEstimate estimate(const PlanNode& node) const;

    /// Write estimates into every node of a plan, in place. Returns the root's
    /// estimate so the walk is a single pass rather than quadratic.
    CardinalityEstimate annotate(PlanNode& node) const;

    // --- individual operator rules, exposed so each is testable alone -------

    CardinalityEstimate estimateScanRows(const std::string& table) const;

    CardinalityEstimate estimateFilterRows(const CardinalityEstimate& input,
                                           const BoundExpression* predicate) const;

    /// Join cardinality.
    ///
    /// For each equality conjunct `A.x = B.y` between the two inputs the standard
    /// simplified estimate is
    ///
    /// ```
    /// |A join B| = |A| x |B| / max(NDV(A.x), NDV(B.y))
    /// ```
    ///
    /// which is the containment assumption: every value of the less diverse
    /// column is assumed to appear in the more diverse one. Several equality
    /// conjuncts multiply their reductions (independence again). Non-equality
    /// conjuncts contribute their ordinary selectivity.
    ///
    /// NDV is capped by each input's estimated row count, so a filter below the
    /// join correctly shrinks the key's diversity.
    ///
    /// A cross product (no conjuncts) is `|A| x |B|` exactly — the one join
    /// estimate in this model that involves no assumption at all.
    CardinalityEstimate estimateJoinRows(const CardinalityEstimate& left,
                                         const CardinalityEstimate& right,
                                         const std::vector<const BoundExpression*>& conjuncts,
                                         RelationSet leftRelations,
                                         RelationSet rightRelations) const;

    CardinalityEstimate estimateAggregateRows(const CardinalityEstimate& input,
                                              const std::vector<BoundExprPtr>& groupingKeys) const;

    CardinalityEstimate estimateLimitRows(const CardinalityEstimate& input, int64_t limit) const;

    const SelectivityEstimator& selectivity() const { return selectivity_; }
    const EstimationConfig&     config() const { return config_; }
    const StatisticsCatalog&    statistics() const { return stats_; }

private:
    const StatisticsCatalog& stats_;
    EstimationConfig         config_;
    SelectivityEstimator     selectivity_;
    RelationNames            relationNames_;
};

}  // namespace qpe
