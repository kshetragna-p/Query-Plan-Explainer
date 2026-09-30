#pragma once
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "../binder/bound_expression.hpp"
#include "../catalog/schema.hpp"
#include "../cost/estimate.hpp"
#include "../plan/plan_node.hpp"

namespace qpe {

class PhysicalNode;
using PhysicalNodePtr = std::unique_ptr<PhysicalNode>;

/// Physical operators: *how* to compute, as against *what* to compute.
///
/// The distinction is not bureaucratic. `LogicalJoin` says "produce the rows
/// where these predicates hold". `PhysicalHashJoin` and `PhysicalNestedLoopJoin`
/// both produce exactly those rows, by entirely different means and at entirely
/// different costs. A single tree cannot express both ideas: if the join node
/// carried an algorithm, then "this plan is equivalent to that one" and "this
/// plan is cheaper than that one" would be statements about the same field.
///
/// One-to-many is the interesting case (join -> two algorithms). Most operators
/// are one-to-one today; that is a property of this milestone's scope, not of the
/// design. Index scans, merge joins, sort-based versus hash-based aggregation and
/// gather/parallel nodes all slot in here without anything above changing.
enum class PhysicalOperatorType {
    PhysicalSeqScan,
    PhysicalFilter,
    PhysicalProject,
    PhysicalNestedLoopJoin,
    PhysicalHashJoin,
    PhysicalAggregate,
    PhysicalSort,
    PhysicalLimit,
};

const char* toString(PhysicalOperatorType t);

/// Which logical operator this physical operator implements.
LogicalOperatorType logicalCounterpart(PhysicalOperatorType t);

/// A physical alternative that was generated, costed and **not** chosen.
///
/// Kept on the node rather than discarded, because "why this operator?" is only
/// answerable if the rejected options and their costs are still available. This is
/// the data behind the `PhysicalOperatorSelection` event.
struct RejectedAlternative {
    PhysicalOperatorType type;
    CostEstimate         cost;
    std::string          reason;   ///< why it lost, in one line
};

/// A node in the physical plan.
class PhysicalNode {
public:
    /// Fresh identity in the physical plan.
    uint32_t id = 0;

    /// The logical node this implements. Provenance, not decoration: it is what
    /// lets the UI line a physical plan up against the logical plan it came from,
    /// and what lets an event name both.
    NodeId logicalId = 0;

    PhysicalOperatorType         op;
    std::vector<PhysicalNodePtr> children;

    Schema      outputSchema;
    RelationSet relations = 0;

    /// Estimated output rows, with provenance.
    CardinalityEstimate cardinality;

    /// Cost of this operator *including* its children — the cumulative figure a
    /// plan is compared by.
    CostEstimate cost;

    /// Named contributions to `cost`, in the order the model charges them. The
    /// first component is conventionally the child's cost, so
    /// `operatorOnlyCost()` is meaningful.
    std::vector<CostComponent> costComponents;

    /// Alternatives generated and rejected for this node.
    std::vector<RejectedAlternative> rejected;

    // --- PhysicalSeqScan ---
    std::string tableName;
    std::string alias;
    RelationId  relation = 0;
    /// Pages the scan expects to read. Absent when statistics gave only rows, in
    /// which case the cost model derived a figure and said so in its component.
    std::optional<double> pageCount;

    // --- PhysicalFilter / join conditions ---
    BoundExprPtr predicate;
    JoinType     joinType = JoinType::Inner;

    // --- PhysicalHashJoin ---
    /// True when the hash table is built on the right input. The build side is
    /// chosen as the smaller input, because that is what must fit in memory.
    bool buildOnRight = true;

    // --- PhysicalNestedLoopJoin ---
    /// True when the right input is the outer (driving) loop. The outer side's row
    /// count multiplies the inner side's cost, so which side drives matters
    /// enormously and is a real physical decision.
    bool rightIsOuter = false;

    // --- PhysicalProject ---
    std::vector<BoundExprPtr> projections;
    std::vector<std::string>  projectionNames;

    // --- PhysicalAggregate ---
    std::vector<BoundExprPtr> groupingKeys;
    std::vector<BoundExprPtr> aggregates;

    // --- PhysicalSort ---
    std::vector<BoundExprPtr>  sortKeys;
    std::vector<SortDirection> sortDirections;

    // --- PhysicalLimit ---
    int64_t limitCount = 0;

    explicit PhysicalNode(PhysicalOperatorType o) : op(o) {}

    PhysicalNode(const PhysicalNode&)            = delete;
    PhysicalNode& operator=(const PhysicalNode&) = delete;

    /// Cost attributable to this operator alone: cumulative cost minus the
    /// children's cumulative costs.
    double operatorOnlyCost() const;

    /// Short label, e.g. `PhysicalHashJoin [INNER, (u.id = o.user_id), build on right]`.
    std::string label() const;

    PhysicalNodePtr clone() const;
};

/// A complete physical plan.
class PhysicalPlan {
public:
    PhysicalPlan(PhysicalNodePtr root, uint32_t nextId)
        : root_(std::move(root)), nextNodeId_(nextId) {}

    const PhysicalNode& root() const { return *root_; }
    PhysicalNode&       root() { return *root_; }
    uint32_t            nextNodeId() const { return nextNodeId_; }
    size_t              nodeCount() const;

    std::unique_ptr<PhysicalPlan> clone() const {
        return std::make_unique<PhysicalPlan>(root_->clone(), nextNodeId_);
    }

private:
    PhysicalNodePtr root_;
    uint32_t        nextNodeId_ = 0;
};

using PhysicalPlanPtr = std::unique_ptr<PhysicalPlan>;

/// Render a physical plan as a tree.
///
/// `detail` controls how much is shown; the cost breakdown is off by default
/// because it is several lines per node and buries the shape of the plan.
struct PhysicalPrintOptions {
    bool showIds        = false;
    bool showRows       = true;
    bool showCosts      = true;
    bool showConfidence = false;
    bool showBreakdown  = false;
    bool showRejected   = false;
    bool showSchema     = false;
};

std::string renderPhysicalPlan(const PhysicalNode& root, const PhysicalPrintOptions& opts = {});

/// A standalone cost breakdown for one node, in the format Section 24 asks for.
std::string renderCostBreakdown(const PhysicalNode& node);

}  // namespace qpe
