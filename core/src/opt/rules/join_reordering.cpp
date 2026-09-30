#include "join_reordering.hpp"

#include <algorithm>
#include <sstream>
#include <utility>

#include "../join_graph_extractor.hpp"
#include "../predicate_utils.hpp"

namespace qpe {

namespace {

/// Assign node IDs to the freshly built joins, reusing the region's original
/// join IDs so a reordered join keeps an identity the UI can follow. The counts
/// always match — a region over n relations has n-1 joins whichever shape it
/// takes — but mint from the allocator if that ever stops being true.
void assignJoinIds(PlanNode& node, std::vector<NodeId>& available, RuleContext& ctx) {
    if (node.op != LogicalOperatorType::LogicalJoin) return;
    // Post-order, so numbering follows the tree deterministically bottom-up.
    for (auto& child : node.children) assignJoinIds(*child, available, ctx);
    if (!available.empty()) {
        node.id = available.front();
        available.erase(available.begin());
    } else {
        node.id = ctx.mintNodeId();
    }
}

std::string renderJoinOrder(const PlanNode& node) {
    if (node.op != LogicalOperatorType::LogicalJoin) {
        // A region leaf: name it by its relation's alias via the scan below.
        const PlanNode* n = &node;
        while (n->op != LogicalOperatorType::LogicalScan && !n->children.empty()) {
            n = n->children[0].get();
        }
        if (n->op == LogicalOperatorType::LogicalScan) {
            return n->alias.empty() ? n->tableName : n->alias;
        }
        return relationSetToString(node.relations);
    }
    return "(" + renderJoinOrder(*node.children[0]) + " JOIN " +
           renderJoinOrder(*node.children[1]) + ")";
}

}  // namespace

RuleResult JoinReordering::apply(PlanNodePtr root, RuleContext& ctx) const {
    RuleResult result;
    bool changed = false;

    // Recursive walk: reorder the topmost inner-join region found on each path.
    // Regions are maximal, so there is nothing to do inside one.
    std::function<PlanNodePtr(PlanNodePtr)> visit = [&](PlanNodePtr node) -> PlanNodePtr {
        auto region = extractJoinRegion(*node);
        if (!region.has_value()) {
            for (auto& child : node->children) child = visit(std::move(child));
            node->recomputeDerivedFields();
            return node;
        }

        JoinEnumerator::Options options = options_;
        options.collectTrace = ctx.collectTrace;
        JoinEnumerator enumerator(region->graph, estimator_, options);
        JoinEnumerationResult enumeration = enumerator.enumerate();

        for (const auto& line : enumeration.trace) ctx.trace.push_back(line);

        if (!enumeration.best.has_value()) {
            // Cap hit, or no complete plan: keep what we have. Not optimizing is
            // always correct.
            if (enumeration.hitRelationCap) {
                OptimizationEvent e;
                e.ruleName = name();
                e.outcome  = EventOutcome::Blocked;
                e.fromNode = node->id;
                e.toNode   = node->id;
                e.affectedNodes = {node->id};
                e.before = "join order " + renderJoinOrder(*node);
                e.after  = "unchanged";
                e.reason = "The join region has " + std::to_string(region->graph.size()) +
                           " relations, above the enumeration cap of " +
                           std::to_string(options.maxRelations) +
                           ". Exhaustive subset enumeration costs O(3^n) split "
                           "combinations, so the original order is kept rather than "
                           "spending unbounded time; a heuristic or randomized search "
                           "for large join graphs is future work.";
                ctx.events.push_back(std::move(e));
            }
            return node;
        }

        const std::string selectedSignature = enumeration.best->signature;
        if (selectedSignature == region->originalSignature) {
            // Already the chosen order: leave the subtree exactly as it is, so no
            // node IDs churn and a second optimizer pass reports no change.
            return node;
        }

        PlanNodePtr rebuilt = std::move(enumeration.best->plan);
        std::vector<NodeId> ids = region->originalJoinIds;
        assignJoinIds(*rebuilt, ids, ctx);

        // Conjuncts that referenced fewer than two relations cannot be carried by
        // any join; re-apply them above the region so nothing is lost.
        if (!region->residualConditions.empty()) {
            std::vector<BoundExprPtr> residual;
            for (const auto& c : region->residualConditions) residual.push_back(c->clone());
            auto filter = std::make_unique<PlanNode>(LogicalOperatorType::LogicalFilter);
            filter->id        = ctx.mintNodeId();
            filter->predicate = combineConjuncts(std::move(residual));
            filter->children.push_back(std::move(rebuilt));
            filter->recomputeDerivedFields();
            rebuilt = std::move(filter);
        }

        OptimizationEvent e;
        e.ruleName = name();
        e.outcome  = EventOutcome::JoinReordered;
        e.fromNode = node->id;
        e.toNode   = rebuilt->id;
        e.affectedNodes = region->originalJoinIds;
        e.before = "join order " + renderJoinOrder(*node);
        e.after  = "join order " + renderJoinOrder(*rebuilt);

        std::ostringstream reason;
        reason << "Relations " << describeRelationSet(region->graph, region->graph.allRelations())
               << " were reordered by bottom-up dynamic programming over relation subsets: "
               << enumeration.subsetsSolved << " subsets solved, "
               << enumeration.splitsExamined << " splits examined, "
               << enumeration.candidatesBuilt << " candidate joins built. ";
        if (enumeration.requiredCrossProduct) {
            reason << "The join graph is disconnected, so no order avoids a Cartesian "
                      "product; the chosen plan minimises their number. ";
        }
        reason << "Selected according to the configured cost estimator, "
               << estimator_.name() << ".";
        if (!estimator_.providesRealCosts()) {
            reason << " That estimator is a PLACEHOLDER: its numbers are nominal units, "
                      "not cardinalities or costs, so this choice reflects join-graph "
                      "structure (constrained pairs first, Cartesian products last) "
                      "rather than measured or estimated work. Milestone 6 supplies the "
                      "real cardinality and cost model; no cost saving is claimed here.";
        }
        e.reason = reason.str();
        ctx.events.push_back(std::move(e));

        changed = true;
        return rebuilt;
    };

    result.root    = visit(std::move(root));
    result.changed = changed;
    return result;
}

}  // namespace qpe
