#pragma once
#include <string>

#include "plan_node.hpp"

namespace qpe {

/// Options for rendering a plan tree.
struct PlanPrintOptions {
    bool showNodeIds  = false;  ///< prefix each node with `#id`
    bool showSchema   = false;  ///< append the output schema
    bool showRelations = false; ///< append the RelationSet bitmask
    bool showEstimates = false; ///< append rows/cost once Milestone 6 sets them
};

/// Render a logical plan as an indented tree:
///
///     LogicalProject [u.name, o.amount]
///     └── LogicalFilter [(o.amount > 100)]
///         └── LogicalJoin [INNER, (u.id = o.user_id)]
///             ├── LogicalScan [users AS u]
///             └── LogicalScan [orders AS o]
///
/// Deterministic: children always print in operand order (left child first for
/// a join), so tests may compare output and before/after plans line up.
std::string printLogicalPlan(const PlanNode& root,
                             const PlanPrintOptions& options = {});

std::string printLogicalPlan(const LogicalPlan& plan,
                             const PlanPrintOptions& options = {});

}  // namespace qpe
