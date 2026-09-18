#pragma once
#include <memory>

#include "../algebra/relational_expr.hpp"
#include "../binder/binder.hpp"
#include "plan_node.hpp"

namespace qpe {

/// BoundQuery -> RelationalExpr, and BoundQuery -> LogicalPlan.
///
/// **Why SQL's written order is not its evaluation order.**
/// SQL is written `SELECT ... FROM ... WHERE ...` because that reads well in
/// English, but it cannot be *evaluated* in that order: `SELECT` chooses columns
/// from rows that `FROM` and `WHERE` have not produced yet. The logical order
/// is the one that makes the semantics well-defined:
///
///     FROM -> JOIN -> WHERE -> GROUP BY/Aggregate -> SELECT -> ORDER BY -> LIMIT
///
/// Two consequences follow directly, and both are common interview questions:
///  - A `SELECT` alias is not visible in `WHERE` or `GROUP BY` (they run first),
///    but *is* visible in `ORDER BY` (which runs after projection).
///  - `WHERE` cannot reference an aggregate, because aggregation happens after
///    it. That is what `HAVING` is for.
///
/// **This class performs no optimization.** It emits the naive, always-correct
/// plan: filters sit exactly where the query put them, projection happens last,
/// nothing is reordered or pruned. That plan is the *semantic reading* of the
/// SQL, which is what makes Milestone 4's rewrites provable — each one is a
/// transformation that must preserve this plan's meaning.
class Planner {
public:
    /// Build the relational algebra expression.
    RelationalExprPtr buildRelationalAlgebra(const BoundQuery& query);

    /// Build the logical plan. Node IDs are assigned depth-first from the root
    /// downward, so the root is always #1 and the numbering is deterministic.
    LogicalPlanPtr buildLogicalPlan(const BoundQuery& query);

private:
    // --- RA construction, one method per clause ---
    RelationalExprPtr raScan(const BoundRelation& rel) const;
    RelationalExprPtr raFrom(const BoundQuery& query) const;

    // --- logical plan construction ---
    PlanNodePtr planScan(const BoundRelation& rel);
    PlanNodePtr planFrom(const BoundQuery& query);

    PlanNodePtr makeNode(LogicalOperatorType op);

    /// Output schema of a Project, derived from its expression list and the
    /// names the binder chose.
    Schema projectionSchema(const std::vector<BoundExprPtr>& projections,
                            const std::vector<std::string>& names) const;

    NodeId nextNodeId_ = 1;
};

}  // namespace qpe
