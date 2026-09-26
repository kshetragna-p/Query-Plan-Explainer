#pragma once
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "../algebra/operators.hpp"
#include "../ast/ast.hpp"
#include "../binder/bound_expression.hpp"
#include "../catalog/schema.hpp"

namespace qpe {

class PlanNode;
using PlanNodePtr = std::unique_ptr<PlanNode>;

using NodeId = uint32_t;

/// Logical plan operators.
///
/// Named `Logical*` to keep the distinction from physical operators explicit:
/// Milestone 7 will add `HashJoin` / `NestedLoopJoin` as *physical* choices for
/// a single `LogicalJoin`. A logical operator says WHAT to compute; a physical
/// operator says HOW.
enum class LogicalOperatorType {
    LogicalScan,
    LogicalFilter,
    LogicalProject,
    LogicalJoin,
    LogicalAggregate,
    LogicalSort,
    LogicalLimit,
};

const char* toString(LogicalOperatorType t);

/// Which relational algebra operator a logical operator implements.
/// The mapping is 1:1 today; it exists so the correspondence is explicit in
/// code rather than implied by similar names.
RelationalOperator toRelationalOperator(LogicalOperatorType t);

/// Estimates attached to a plan node.
///
/// **Unset in Milestone 3.** Cost and cardinality estimation is Milestone 6;
/// the fields exist now so that adding estimates later does not reshape the
/// node or the JSON contract. `has_value() == false` means "not estimated",
/// which is different from "estimated as zero" — a distinction the UI needs.
struct PlanEstimates {
    std::optional<double> estimatedRows;
    std::optional<double> startupCost;
    std::optional<double> totalCost;

    // Populated from EXPLAIN ANALYZE in Milestone 7, for estimate-vs-actual.
    std::optional<double> actualRows;
    std::optional<double> actualTimeMs;

    bool any() const {
        return estimatedRows || startupCost || totalCost || actualRows || actualTimeMs;
    }
};

/// A node in the logical query plan.
///
/// Compare with RelationalExpr (algebra/): that type carries only operator and
/// operands, because it denotes a relation. This type additionally carries the
/// machinery a planner and optimizer need — identity, schema, relation set,
/// and estimate slots. That extra machinery is precisely the difference between
/// "relational algebra" and "logical plan".
class PlanNode {
public:
    /// Stable across optimization (Architecture Decision 6). When Milestone 4
    /// relocates a Filter below a Join, the node keeps its ID so the UI can
    /// animate the move and a diff view can match before/after nodes.
    NodeId                   id = 0;
    LogicalOperatorType      op;
    std::vector<PlanNodePtr> children;

    /// Columns this operator emits, computed bottom-up and cached
    /// (Architecture Decision 7). Cached because optimizer rules ask constantly;
    /// the obligation to recompute after a mutation is centralized in
    /// `recomputeDerivedFields`, not left to each rule.
    Schema      outputSchema;

    /// Base relations covered by this subtree: a bitwise OR over children,
    /// or the scan's own relation at a leaf.
    RelationSet relations = 0;

    PlanEstimates estimates;

    // --- LogicalScan ---
    std::string tableName;
    std::string alias;
    RelationId  relation = 0;

    // --- LogicalFilter / LogicalJoin ---
    BoundExprPtr predicate;
    JoinType     joinType = JoinType::Inner;

    // --- LogicalProject ---
    std::vector<BoundExprPtr> projections;
    std::vector<std::string>  projectionNames;

    // --- LogicalAggregate ---
    /// Grouping keys and aggregate expressions are kept SEPARATE, as the
    /// milestone requires. Milestone 4's pushdown rule needs the grouping keys
    /// on their own to decide whether a predicate may pass below the aggregate.
    std::vector<BoundExprPtr> groupingKeys;
    std::vector<BoundExprPtr> aggregates;

    // --- LogicalSort ---
    std::vector<BoundExprPtr>  sortKeys;
    std::vector<SortDirection> sortDirections;

    // --- LogicalLimit ---
    int64_t limitCount = 0;

    explicit PlanNode(LogicalOperatorType o) : op(o) {}

    PlanNode(const PlanNode&)            = delete;
    PlanNode& operator=(const PlanNode&) = delete;

    /// Short operator-specific label, e.g. `LogicalFilter [(o.amount > 100)]`.
    std::string label() const;

    /// Recompute `relations` and `outputSchema` from children.
    ///
    /// The single place schema invalidation is handled. Milestone 4 rules call
    /// this after any structural change rather than each maintaining their own
    /// version of the logic.
    void recomputeDerivedFields();

    /// Deep copy of this subtree, PRESERVING node IDs.
    ///
    /// Added in Milestone 4: the optimizer copies the original plan before
    /// rewriting so it can return both for the before/after view. Preserving IDs
    /// is what lets the UI match "node #4 before" with "node #4 after".
    PlanNodePtr clone() const;
};

/// A complete logical plan: a root node plus the id allocator that produced it.
class LogicalPlan {
public:
    explicit LogicalPlan(PlanNodePtr root, NodeId nextId)
        : root_(std::move(root)), nextNodeId_(nextId) {}

    const PlanNode& root() const { return *root_; }
    PlanNode&       root()       { return *root_; }

    /// Next unused node ID. Milestone 4 mints IDs from here for genuinely new
    /// nodes, so IDs stay unique across the optimization process.
    NodeId nextNodeId() const { return nextNodeId_; }

    size_t nodeCount() const;

    /// Deep copy, preserving node IDs and the ID allocator position.
    std::unique_ptr<LogicalPlan> clone() const {
        return std::make_unique<LogicalPlan>(root_->clone(), nextNodeId_);
    }

private:
    PlanNodePtr root_;
    NodeId      nextNodeId_ = 0;
};

using LogicalPlanPtr = std::unique_ptr<LogicalPlan>;

}  // namespace qpe
