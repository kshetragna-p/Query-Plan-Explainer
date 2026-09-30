#pragma once
#include <memory>
#include <optional>
#include <vector>

#include "join_graph.hpp"

namespace qpe {

/// What extraction found in one join region.
struct JoinRegion {
    JoinGraph graph;
    /// Node IDs of the joins that made up the region, in pre-order. Reused when
    /// the reordered tree is built, so a reordered join keeps a stable identity
    /// instead of every join in the region getting a new number.
    std::vector<NodeId> originalJoinIds;
    /// Conjuncts that reference fewer than two relations. After Milestone 4 these
    /// should not exist (pushdown places them at a relation), but if one appears
    /// it is re-applied in a Filter above the rebuilt region rather than dropped.
    std::vector<BoundExprPtr> residualConditions;
    /// The region's original shape, for comparison against candidates.
    std::string originalSignature;
};

/// Finds the maximal INNER-join region rooted at `node`, if there is one worth
/// reordering (two or more relations).
///
/// Never mutates the input: every subtree it keeps is a clone.
///
/// Region boundaries. Descent continues through INNER joins only. Anything else
/// — an outer join, an aggregate, a sort, a limit, a filter or projection above a
/// join — terminates the region and becomes a single-relation leaf if it spans
/// one relation. A join whose child spans several relations but is not itself an
/// inner join (an outer join, say) is not descended into, so outer joins are left
/// exactly as they are.
std::optional<JoinRegion> extractJoinRegion(const PlanNode& node);

/// Canonical, id-independent signature of a join tree: shape, relation sets and
/// the conditions each join applies. Two trees with the same signature are the
/// same plan, which is how the rule tells "nothing changed" from "reordered".
std::string joinTreeSignature(const PlanNode& node);

}  // namespace qpe
