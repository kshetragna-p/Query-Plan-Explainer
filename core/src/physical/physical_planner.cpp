#include "physical_planner.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <string>

#include "../opt/predicate_utils.hpp"

namespace qpe {

namespace {

std::string cost(double v) {
    std::ostringstream s;
    if (std::abs(v) >= 1e7) {
        s.setf(std::ios::scientific);
        s.precision(3);
        s << v;
        return s.str();
    }
    s.setf(std::ios::fixed);
    s.precision(2);
    s << v;
    return s.str();
}

std::string rowsOf(double v) {
    std::ostringstream s;
    if (v == std::floor(v) && std::abs(v) < 1e15) {
        s << static_cast<long long>(v);
    } else {
        s.setf(std::ios::fixed);
        s.precision(1);
        s << v;
    }
    return s.str();
}

std::vector<const BoundExpression*> conjunctPointers(const std::vector<BoundExprPtr>& owned) {
    std::vector<const BoundExpression*> out;
    out.reserve(owned.size());
    for (const auto& c : owned) out.push_back(c.get());
    return out;
}

}  // namespace

bool PhysicalPlanner::cheaper(PhysicalOperatorType aType, const CostEstimate& a,
                              PhysicalOperatorType bType, const CostEstimate& b) {
    if (a.total != b.total) return a.total < b.total;
    if (a.startup != b.startup) return a.startup < b.startup;
    return std::string(toString(aType)) < std::string(toString(bType));
}

PhysicalPlanner::Result PhysicalPlanner::plan(const LogicalPlan& logical) {
    return plan(logical.root());
}

PhysicalPlanner::Result PhysicalPlanner::plan(const PlanNode& root) {
    Result result;
    PhysicalNodePtr physicalRoot = build(root, result);
    result.plan = std::make_unique<PhysicalPlan>(std::move(physicalRoot), nextId_);
    for (size_t i = 0; i < result.events.size(); ++i) {
        result.events[i].sequence = static_cast<int>(i) + 1;
    }
    return result;
}

// ------------------------------------------------------------------ build ----

namespace {

/// The one physical operator that implements a given logical operator.
///
/// Every logical operator except a join has exactly one implementation, which is why
/// this is a total function rather than a candidate generator — `buildJoin` handles the
/// one case where there is a choice to make.
///
/// Written as a switch that RETURNS from each case rather than assigning to a local.
/// The assigning form was equivalent and warned: a `switch` over an enum can, in
/// principle, receive a value outside the enumerators, so GCC could not prove the
/// local was initialized and reported `'type' may be used uninitialized` on a clean
/// build. Returning leaves nothing to be uninitialized. Exhaustiveness is still
/// enforced by `-Werror=switch`, so adding a logical operator without handling it here
/// remains a compile error.
PhysicalOperatorType soleImplementationOf(LogicalOperatorType op) {
    switch (op) {
        case LogicalOperatorType::LogicalScan:      return PhysicalOperatorType::PhysicalSeqScan;
        case LogicalOperatorType::LogicalFilter:    return PhysicalOperatorType::PhysicalFilter;
        case LogicalOperatorType::LogicalProject:   return PhysicalOperatorType::PhysicalProject;
        case LogicalOperatorType::LogicalAggregate: return PhysicalOperatorType::PhysicalAggregate;
        case LogicalOperatorType::LogicalSort:      return PhysicalOperatorType::PhysicalSort;
        case LogicalOperatorType::LogicalLimit:     return PhysicalOperatorType::PhysicalLimit;
        // Unreachable: a join is routed to buildJoin before this is called. Named
        // anyway, because -Werror=switch requires every enumerator.
        case LogicalOperatorType::LogicalJoin:      return PhysicalOperatorType::PhysicalHashJoin;
    }
    // Only reachable if a value outside the enumerators was cast in, which is already
    // undefined behaviour. A defined answer beats falling off the end of the function.
    return PhysicalOperatorType::PhysicalSeqScan;
}

}  // namespace

PhysicalNodePtr PhysicalPlanner::build(const PlanNode& node, Result& result) {
    const CardinalityEstimator& card = estimator_.cardinality();
    const CostModel&            model = estimator_.costModel();

    std::vector<PhysicalNodePtr> children;
    children.reserve(node.children.size());
    for (const auto& c : node.children) children.push_back(build(*c, result));

    // A join is the one logical operator with more than one implementation, so it
    // gets its own routine.
    if (node.op == LogicalOperatorType::LogicalJoin) {
        return buildJoin(node, std::move(children[0]), std::move(children[1]), result);
    }

    auto out = std::make_unique<PhysicalNode>(soleImplementationOf(node.op));
    out->id           = nextId_++;
    out->logicalId    = node.id;
    out->outputSchema = node.outputSchema;
    out->relations    = node.relations;

    CostModel::Costed costed;

    // `out->op` rather than a local: the node already records which operator it is,
    // and reading it back keeps the two from drifting apart.
    switch (out->op) {
        case PhysicalOperatorType::PhysicalSeqScan: {
            out->tableName = node.tableName;
            out->alias     = node.alias;
            out->relation  = node.relation;
            if (const TableStatistics* t =
                    estimator_.statistics().tableStatistics(node.tableName)) {
                out->pageCount = t->pageCount;
            }
            out->cardinality = card.estimateScanRows(node.tableName);
            costed           = model.seqScan(out->cardinality.rows, out->pageCount);
            break;
        }
        case PhysicalOperatorType::PhysicalFilter: {
            if (node.predicate) out->predicate = node.predicate->clone();
            const PhysicalNode& child = *children[0];
            out->cardinality =
                card.estimateFilterRows(child.cardinality, node.predicate.get());
            const int conjuncts =
                node.predicate ? static_cast<int>(splitConjuncts(*node.predicate).size()) : 1;
            costed = model.filter(child.cost, child.cardinality.rows, conjuncts);
            break;
        }
        case PhysicalOperatorType::PhysicalProject: {
            for (const auto& p : node.projections) out->projections.push_back(p->clone());
            out->projectionNames = node.projectionNames;
            const PhysicalNode& child = *children[0];
            out->cardinality          = child.cardinality;
            costed = model.project(child.cost, out->cardinality.rows);
            break;
        }
        case PhysicalOperatorType::PhysicalAggregate: {
            for (const auto& g : node.groupingKeys) out->groupingKeys.push_back(g->clone());
            for (const auto& a : node.aggregates) out->aggregates.push_back(a->clone());
            const PhysicalNode& child = *children[0];
            out->cardinality = card.estimateAggregateRows(child.cardinality, node.groupingKeys);
            costed = model.aggregate(child.cost, child.cardinality.rows, out->cardinality.rows);
            break;
        }
        case PhysicalOperatorType::PhysicalSort: {
            for (const auto& k : node.sortKeys) out->sortKeys.push_back(k->clone());
            out->sortDirections = node.sortDirections;
            const PhysicalNode& child = *children[0];
            out->cardinality          = child.cardinality;
            costed = model.sort(child.cost, out->cardinality.rows);
            break;
        }
        case PhysicalOperatorType::PhysicalLimit: {
            out->limitCount           = node.limitCount;
            const PhysicalNode& child = *children[0];
            out->cardinality = card.estimateLimitRows(child.cardinality, node.limitCount);
            costed = model.limit(child.cost, child.cardinality.rows, out->cardinality.rows);
            break;
        }
        case PhysicalOperatorType::PhysicalHashJoin:
        case PhysicalOperatorType::PhysicalNestedLoopJoin:
            break;   // handled by buildJoin
    }

    out->cost           = costed.cost;
    out->costComponents = std::move(costed.components);
    out->children       = std::move(children);
    if (out->cardinality.confidence != EstimateConfidence::FromStatistics) {
        result.anyDefaultedEstimate = true;
    }
    return out;
}

// ------------------------------------------------------------------- joins ---

PhysicalNodePtr PhysicalPlanner::makeHashJoin(const PlanNode& node, const PhysicalNode& left,
                                              const PhysicalNode& right,
                                              const CardinalityEstimate& output,
                                              CostModel::Costed& costedOut) const {
    auto n = std::make_unique<PhysicalNode>(PhysicalOperatorType::PhysicalHashJoin);
    n->logicalId    = node.id;
    n->outputSchema = node.outputSchema;
    n->relations    = node.relations;
    n->joinType     = node.joinType;
    if (node.predicate) n->predicate = node.predicate->clone();
    n->cardinality = output;

    // Build on the smaller input: the build side is what has to be held in
    // memory, so its size — not its cost — decides.
    n->buildOnRight = (right.cardinality.rows <= left.cardinality.rows);
    costedOut = n->buildOnRight
                    ? estimator_.costModel().hashJoin(right.cost, right.cardinality.rows,
                                                      left.cost, left.cardinality.rows,
                                                      output.rows)
                    : estimator_.costModel().hashJoin(left.cost, left.cardinality.rows,
                                                      right.cost, right.cardinality.rows,
                                                      output.rows);
    n->cost           = costedOut.cost;
    n->costComponents = costedOut.components;
    return n;
}

PhysicalNodePtr PhysicalPlanner::makeNestedLoopJoin(const PlanNode& node,
                                                    const PhysicalNode& left,
                                                    const PhysicalNode& right,
                                                    const CardinalityEstimate& output,
                                                    CostModel::Costed& costedOut) const {
    auto n = std::make_unique<PhysicalNode>(PhysicalOperatorType::PhysicalNestedLoopJoin);
    n->logicalId    = node.id;
    n->outputSchema = node.outputSchema;
    n->relations    = node.relations;
    n->joinType     = node.joinType;
    if (node.predicate) n->predicate = node.predicate->clone();
    n->cardinality = output;

    // Which side drives the loop is a real physical decision: the outer row count
    // multiplies the inner side's total cost, so a tiny outer side is what makes
    // this operator viable at all. Try both and keep the cheaper.
    const CostModel::Costed leftOuter = estimator_.costModel().nestedLoopJoin(
        left.cost, left.cardinality.rows, right.cost, right.cardinality.rows, output.rows);
    const CostModel::Costed rightOuter = estimator_.costModel().nestedLoopJoin(
        right.cost, right.cardinality.rows, left.cost, left.cardinality.rows, output.rows);

    if (leftOuter.cost.total <= rightOuter.cost.total) {
        n->rightIsOuter = false;
        costedOut       = leftOuter;
    } else {
        n->rightIsOuter = true;
        costedOut       = rightOuter;
    }
    n->cost           = costedOut.cost;
    n->costComponents = costedOut.components;
    return n;
}

PhysicalNodePtr PhysicalPlanner::buildJoin(const PlanNode& node, PhysicalNodePtr left,
                                           PhysicalNodePtr right, Result& result) {
    std::vector<BoundExprPtr> owned;
    if (node.predicate) owned = splitConjuncts(*node.predicate);
    const std::vector<const BoundExpression*> conjuncts = conjunctPointers(owned);

    const CardinalityEstimate output = estimator_.cardinality().estimateJoinRows(
        left->cardinality, right->cardinality, conjuncts, node.children[0]->relations,
        node.children[1]->relations);

    CostModel::Costed hashCosted;
    CostModel::Costed nlCosted;
    PhysicalNodePtr   hash = makeHashJoin(node, *left, *right, output, hashCosted);
    PhysicalNodePtr   nl   = makeNestedLoopJoin(node, *left, *right, output, nlCosted);

    // Capture both totals before either node is moved, so the explanation can
    // quote each candidate by name without having to work out which one survived.
    const double hashTotal = hash->cost.total;
    const double nlTotal   = nl->cost.total;

    const bool hashWins = cheaper(hash->op, hash->cost, nl->op, nl->cost);

    PhysicalNodePtr chosen = hashWins ? std::move(hash) : std::move(nl);
    PhysicalNodePtr loser  = hashWins ? std::move(nl) : std::move(hash);

    RejectedAlternative rejected;
    rejected.type = loser->op;
    rejected.cost = loser->cost;
    {
        std::ostringstream why;
        why << "estimated total cost " << cost(loser->cost.total) << " vs "
            << cost(chosen->cost.total) << " for " << toString(chosen->op);
        rejected.reason = why.str();
    }
    chosen->rejected.push_back(std::move(rejected));

    chosen->id = nextId_++;
    chosen->children.push_back(std::move(left));
    chosen->children.push_back(std::move(right));

    // --- the explanation ----------------------------------------------------
    //
    // Composed from the structural facts (the two candidate costs, the row counts
    // that produced them, the reason the loser lost), never hand-written per
    // query. Same contract as every other optimization event.
    OptimizationEvent e;
    e.ruleName      = "PhysicalOperatorSelection";
    e.outcome       = EventOutcome::PhysicalOperatorSelected;
    e.fromNode      = node.id;
    e.toNode        = node.id;
    e.affectedNodes = {node.id};
    e.predicate     = node.predicate ? boundExpressionToString(*node.predicate) : "";

    const PhysicalNode& l = *chosen->children[0];
    const PhysicalNode& r = *chosen->children[1];

    std::ostringstream before;
    before << "LogicalJoin #" << node.id << " over " << rowsOf(l.cardinality.rows) << " x "
           << rowsOf(r.cardinality.rows) << " rows";
    e.before = before.str();

    std::ostringstream after;
    after << toString(chosen->op) << ", estimated cost " << cost(chosen->cost.total)
          << " for an estimated " << rowsOf(output.rows) << " output rows";
    e.after = after.str();

    std::ostringstream reason;
    reason << "Two physical implementations were generated and costed. "
           << toString(PhysicalOperatorType::PhysicalHashJoin) << " = " << cost(hashTotal) << "; "
           << toString(PhysicalOperatorType::PhysicalNestedLoopJoin) << " = " << cost(nlTotal)
           << ". "
           << toString(chosen->op) << " was selected because it has the lower estimated total "
           << "cost under the current cost model";
    if (chosen->op == PhysicalOperatorType::PhysicalHashJoin) {
        reason << ", building the hash table on the "
               << (chosen->buildOnRight ? "right" : "left") << " input ("
               << rowsOf(chosen->buildOnRight ? r.cardinality.rows : l.cardinality.rows)
               << " rows, the smaller of the two)";
    } else {
        reason << ", driving the loop from the "
               << (chosen->rightIsOuter ? "right" : "left") << " input ("
               << rowsOf(chosen->rightIsOuter ? r.cardinality.rows : l.cardinality.rows)
               << " rows), because the outer row count multiplies the inner side's cost";
    }
    reason << ". These are ESTIMATES in cost units derived from the supplied statistics, not "
              "measurements: no execution has taken place.";
    if (output.confidence != EstimateConfidence::FromStatistics) {
        reason << " The row estimate driving this choice is " << toString(output.confidence)
               << ", so the comparison rests on assumed rather than supplied statistics.";
    }
    e.reason = reason.str();

    // `costBefore` is the alternative that was NOT taken and `costAfter` the one
    // that was, so a UI can show what the choice avoided. Neither is a measurement.
    CostDelta delta;
    delta.rowsAfter  = output.rows;
    delta.costBefore = chosen->rejected.front().cost.total;
    delta.costAfter  = chosen->cost.total;
    e.costImpact     = delta;

    result.events.push_back(std::move(e));
    if (output.confidence != EstimateConfidence::FromStatistics) {
        result.anyDefaultedEstimate = true;
    }
    return chosen;
}

}  // namespace qpe
