#include "projection_pruning.hpp"

#include <sstream>
#include <utility>

#include "../predicate_utils.hpp"
#include "../required_columns.hpp"

namespace qpe {

namespace {

constexpr const char* kRuleName = "ProjectionPruning";

/// Exactly one relation in this subtree?
bool isSingleRelation(RelationSet set) { return set != 0 && (set & (set - 1)) == 0; }

std::string nodeRef(const PlanNode& n) {
    return std::string(toString(n.op)) + " #" + std::to_string(n.id);
}

class PruningPass {
public:
    explicit PruningPass(RuleContext& ctx) : ctx_(ctx) {}

    PlanNodePtr visit(PlanNodePtr node, const RequiredColumns& fromParent) {
        RequiredColumns childNeeds = requirementFor(*node, fromParent);

        switch (node->op) {
            case LogicalOperatorType::LogicalScan:
                return node;

            case LogicalOperatorType::LogicalJoin: {
                // A column of relation R can only come from the side containing R.
                RequiredColumns left  = childNeeds.restrictedTo(node->children[0]->relations);
                RequiredColumns right = childNeeds.restrictedTo(node->children[1]->relations);
                node->children[0] = visit(std::move(node->children[0]), left);
                node->children[1] = visit(std::move(node->children[1]), right);
                node->children[0] = maybeNarrow(std::move(node->children[0]), left, *node);
                node->children[1] = maybeNarrow(std::move(node->children[1]), right, *node);
                node->recomputeDerivedFields();
                return node;
            }

            default: {
                node->children[0] = visit(std::move(node->children[0]), childNeeds);
                node->children[0] = maybeNarrow(std::move(node->children[0]), childNeeds, *node);
                node->recomputeDerivedFields();
                return node;
            }
        }
    }

    bool changed() const { return changed_; }

private:
    /// What this node's child (or children) must provide.
    static RequiredColumns requirementFor(const PlanNode& n, const RequiredColumns& fromParent) {
        RequiredColumns req;
        switch (n.op) {
            case LogicalOperatorType::LogicalProject:
                // A projection defines its own output, so what its parent wants is
                // already covered by its expression list; it does not pass the
                // parent's requirement through.
                req.addExpressions(n.projections, "the projection list of " + nodeRef(n));
                break;

            case LogicalOperatorType::LogicalAggregate:
                // Likewise: an aggregate's output is its keys and its aggregate
                // results, and nothing else survives it.
                req.addExpressions(n.groupingKeys, "the GROUP BY of " + nodeRef(n));
                for (const auto& a : n.aggregates) {
                    req.addExpressions(a->arguments,
                                       boundExpressionToString(*a) + " in " + nodeRef(n));
                }
                break;

            case LogicalOperatorType::LogicalFilter:
                req.merge(fromParent);
                if (n.predicate) req.addExpression(*n.predicate, "the predicate of " + nodeRef(n));
                break;

            case LogicalOperatorType::LogicalJoin:
                req.merge(fromParent);
                if (n.predicate) {
                    req.addExpression(*n.predicate, "the join condition of " + nodeRef(n));
                }
                break;

            case LogicalOperatorType::LogicalSort:
                req.merge(fromParent);
                req.addExpressions(n.sortKeys, "the ORDER BY of " + nodeRef(n));
                break;

            case LogicalOperatorType::LogicalLimit:
            case LogicalOperatorType::LogicalScan:
                req.merge(fromParent);
                break;
        }
        return req;
    }

    /// Wrap `child` in a narrowing Project, if that is worthwhile and safe.
    PlanNodePtr maybeNarrow(PlanNodePtr child, const RequiredColumns& required,
                            const PlanNode& parent) {
        // Only at the top of a single-relation subtree, and only where the parent
        // spans more than the child does — that is, not in the middle of a
        // single-relation chain, where a Project would end up directly above a
        // Filter and fight predicate pushdown (see the header comment).
        if (!isSingleRelation(child->relations)) return child;
        if (parent.relations == child->relations) return child;
        // Never narrow an existing projection: on a second pass this is our own
        // node, and narrowing a hand-written one could change the output schema.
        if (child->op == LogicalOperatorType::LogicalProject) return child;
        // Nothing to gain.
        if (required.size() >= child->outputSchema.size()) return child;

        // Keep the required columns in the child's own schema order, so the
        // narrowed output is a stable projection of it rather than map order.
        std::vector<BoundExprPtr> projections;
        std::vector<std::string>  names;
        std::vector<SchemaColumn> cols;
        std::vector<std::string>  keptDescriptions;

        for (const auto& c : child->outputSchema.columns()) {
            if (c.derived || !required.contains(c.relation, c.columnIndex)) continue;

            auto ref = std::make_unique<BoundExpression>(BoundExprKind::ColumnRef);
            ref->relation    = c.relation;
            ref->columnIndex = c.columnIndex;
            ref->columnName  = c.name;
            ref->qualifier   = c.qualifier;
            ref->type        = c.type;
            ref->relations   = relationSetOf(c.relation);

            keptDescriptions.push_back("`" + c.displayName() + "` (" +
                                       required.reasonFor(c.relation, c.columnIndex) + ")");
            names.push_back(c.displayName());
            cols.push_back(c);
            projections.push_back(std::move(ref));
        }

        // A degenerate result (nothing kept, or nothing actually dropped) is not
        // worth a node. "Nothing kept" happens for e.g. COUNT(*) over a join,
        // where a side contributes only row multiplicity; narrowing to zero
        // columns is legal in relational algebra but not in our Schema, so we
        // keep the child as it is.
        if (projections.empty() || projections.size() >= child->outputSchema.size()) {
            return child;
        }

        const size_t dropped = child->outputSchema.size() - projections.size();
        const NodeId projectId = ctx_.mintNodeId();
        emitEvent(*child, keptDescriptions, dropped, parent, projectId);

        auto project = std::make_unique<PlanNode>(LogicalOperatorType::LogicalProject);
        project->id              = projectId;
        project->projections     = std::move(projections);
        project->projectionNames = std::move(names);
        project->outputSchema    = Schema(std::move(cols));
        project->children.push_back(std::move(child));
        project->recomputeDerivedFields();
        changed_ = true;
        return project;
    }

    void emitEvent(const PlanNode& child, const std::vector<std::string>& kept,
                   size_t dropped, const PlanNode& parent, NodeId projectId) {
        OptimizationEvent e;
        e.ruleName = kRuleName;
        e.outcome  = EventOutcome::ColumnsPruned;
        e.fromNode = child.id;     // narrowed node, in the optimized plan
        e.toNode   = projectId;    // the projection we are inserting
        e.affectedNodes = {projectId, child.id, parent.id};

        std::ostringstream before, after, reason;
        before << nodeRef(child) << " produces " << child.outputSchema.size()
               << " columns [" << child.outputSchema.toString() << "]";
        after << "LogicalProject #" << projectId << " keeps " << kept.size() << " of them";

        reason << "Only " << kept.size() << " of " << nodeRef(child) << "'s "
               << child.outputSchema.size() << (kept.size() == 1 ? " columns is" : " columns are")
               << " used anywhere above it: ";
        for (size_t i = 0; i < kept.size(); ++i) {
            if (i) reason << (i + 1 == kept.size() ? " and " : ", ");
            reason << kept[i];
        }
        reason << ". A projection is inserted to drop the other " << dropped
               << ", so narrower tuples flow into " << nodeRef(parent)
               << ". Row count is unaffected: under SQL's bag semantics a projection "
                  "changes tuple width, not cardinality.";

        e.before = before.str();
        e.after  = after.str();
        e.reason = reason.str();
        ctx_.events.push_back(std::move(e));
    }

    RuleContext& ctx_;
    bool         changed_ = false;
};

}  // namespace

RuleResult ProjectionPruning::apply(PlanNodePtr root, RuleContext& ctx) const {
    PruningPass pass(ctx);
    RuleResult result;
    result.root    = pass.visit(std::move(root), RequiredColumns{});
    result.changed = pass.changed();
    return result;
}

}  // namespace qpe
