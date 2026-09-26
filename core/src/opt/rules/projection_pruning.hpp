#pragma once
#include "../rule.hpp"

namespace qpe {

/// Drops columns nothing above needs, by inserting narrowing Project nodes.
///
/// Two halves:
///
/// **1. Required-column analysis** (top-down). Each operator's child requirement
/// is its parent's requirement plus the columns its own expressions read:
///
///   | Operator  | child requirement                                       |
///   |-----------|---------------------------------------------------------|
///   | Project   | columns its projection list reads (it defines its output)|
///   | Filter    | parent's + columns of the predicate                      |
///   | Join      | parent's + columns of the condition, split by relation   |
///   | Aggregate | columns of the grouping keys + aggregate arguments       |
///   | Sort      | parent's + columns of the sort keys                      |
///   | Limit     | parent's (it evaluates nothing)                          |
///   | Scan      | — leaf                                                  |
///
/// The union is what matters: a column is kept if the final projection, a
/// predicate, a join condition, a grouping key, an aggregate argument or an
/// ORDER BY key needs it — not merely if it appears in SELECT.
///
/// **2. Projection insertion.** A narrowing Project is inserted at the top of
/// each single-relation subtree whose output is wider than required.
///
/// Why *there* and not directly above each Scan: a Project between a Filter and
/// its Scan is something predicate pushdown would immediately push the filter
/// below, after which pruning would insert another Project, and the two rules
/// would grow the plan forever. Inserting above the filter chain means no filter
/// is ever directly above an inserted Project, so the rules cannot oscillate and
/// the rule is idempotent by construction.
///
/// Consequence, stated honestly: a query over a single relation gets no inserted
/// Project, because the subtree root is the final projection itself — which is
/// already narrowing. Only multi-relation queries benefit.
///
/// This rule never edits an existing projection list, so the plan's output
/// schema is guaranteed unchanged.
class ProjectionPruning final : public OptimizationRule {
public:
    const char* name() const override { return "ProjectionPruning"; }
    RuleResult  apply(PlanNodePtr root, RuleContext& ctx) const override;
};

}  // namespace qpe
