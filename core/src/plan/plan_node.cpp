#include "plan_node.hpp"

#include <sstream>

namespace qpe {

const char* toString(LogicalOperatorType t) {
    switch (t) {
        case LogicalOperatorType::LogicalScan:      return "LogicalScan";
        case LogicalOperatorType::LogicalFilter:    return "LogicalFilter";
        case LogicalOperatorType::LogicalProject:   return "LogicalProject";
        case LogicalOperatorType::LogicalJoin:      return "LogicalJoin";
        case LogicalOperatorType::LogicalAggregate: return "LogicalAggregate";
        case LogicalOperatorType::LogicalSort:      return "LogicalSort";
        case LogicalOperatorType::LogicalLimit:     return "LogicalLimit";
    }
    return "Unknown";
}

RelationalOperator toRelationalOperator(LogicalOperatorType t) {
    switch (t) {
        case LogicalOperatorType::LogicalScan:      return RelationalOperator::TableScan;
        case LogicalOperatorType::LogicalFilter:    return RelationalOperator::Selection;
        case LogicalOperatorType::LogicalProject:   return RelationalOperator::Projection;
        case LogicalOperatorType::LogicalJoin:      return RelationalOperator::Join;
        case LogicalOperatorType::LogicalAggregate: return RelationalOperator::Aggregate;
        case LogicalOperatorType::LogicalSort:      return RelationalOperator::Sort;
        case LogicalOperatorType::LogicalLimit:     return RelationalOperator::Limit;
    }
    return RelationalOperator::TableScan;
}

namespace {
std::string joinExprs(const std::vector<BoundExprPtr>& exprs) {
    std::ostringstream s;
    for (size_t i = 0; i < exprs.size(); ++i) {
        if (i) s << ", ";
        s << boundExpressionToString(*exprs[i]);
    }
    return s.str();
}
}  // namespace

std::string PlanNode::label() const {
    std::ostringstream s;
    s << toString(op) << " [";
    switch (op) {
        case LogicalOperatorType::LogicalScan:
            s << tableName;
            if (!alias.empty() && alias != tableName) s << " AS " << alias;
            break;
        case LogicalOperatorType::LogicalFilter:
            s << (predicate ? boundExpressionToString(*predicate) : "");
            break;
        case LogicalOperatorType::LogicalProject:
            for (size_t i = 0; i < projections.size(); ++i) {
                if (i) s << ", ";
                s << (i < projectionNames.size() && !projectionNames[i].empty()
                          ? projectionNames[i]
                          : boundExpressionToString(*projections[i]));
            }
            break;
        case LogicalOperatorType::LogicalJoin:
            s << toString(joinType);
            if (predicate) s << ", " << boundExpressionToString(*predicate);
            break;
        case LogicalOperatorType::LogicalAggregate:
            s << "group: " << joinExprs(groupingKeys)
              << "; agg: " << joinExprs(aggregates);
            break;
        case LogicalOperatorType::LogicalSort:
            for (size_t i = 0; i < sortKeys.size(); ++i) {
                if (i) s << ", ";
                s << boundExpressionToString(*sortKeys[i]);
                if (i < sortDirections.size()) s << " " << toString(sortDirections[i]);
            }
            break;
        case LogicalOperatorType::LogicalLimit:
            s << limitCount;
            break;
    }
    s << "]";
    return s.str();
}

void PlanNode::recomputeDerivedFields() {
    // relations: a scan contributes its own; everything else is the union of
    // its children.
    if (op == LogicalOperatorType::LogicalScan) {
        relations = relationSetOf(relation);
    } else {
        relations = 0;
        for (const auto& c : children) relations |= c->relations;
    }

    // outputSchema: how each operator transforms its input's column list.
    switch (op) {
        case LogicalOperatorType::LogicalScan:
            // Schema is set at construction from the catalog; nothing to derive.
            break;

        case LogicalOperatorType::LogicalFilter:
        case LogicalOperatorType::LogicalSort:
        case LogicalOperatorType::LogicalLimit:
            // These operators remove or reorder ROWS; they never change the
            // column list. (This is why `SELECT ... ORDER BY x` can sort by a
            // column the projection above will drop.)
            if (!children.empty()) outputSchema = children[0]->outputSchema;
            break;

        case LogicalOperatorType::LogicalJoin:
            // A join's output columns are the left's followed by the right's.
            if (children.size() == 2) {
                outputSchema = Schema::concat(children[0]->outputSchema,
                                              children[1]->outputSchema);
            }
            break;

        case LogicalOperatorType::LogicalProject:
        case LogicalOperatorType::LogicalAggregate:
            // These define their own output schema at construction time, from
            // the projection/aggregate expression list. Recomputing it here
            // would need the binder's naming decisions, so the builder sets it.
            break;
    }
}

PlanNodePtr PlanNode::clone() const {
    auto c = std::make_unique<PlanNode>(op);
    c->id           = id;
    c->outputSchema = outputSchema;
    c->relations    = relations;
    c->estimates    = estimates;
    c->tableName    = tableName;
    c->alias        = alias;
    c->relation     = relation;
    c->joinType     = joinType;
    c->limitCount   = limitCount;
    c->projectionNames = projectionNames;
    c->sortDirections  = sortDirections;
    if (predicate) c->predicate = predicate->clone();
    for (const auto& e : projections)  c->projections.push_back(e->clone());
    for (const auto& e : groupingKeys) c->groupingKeys.push_back(e->clone());
    for (const auto& e : aggregates)   c->aggregates.push_back(e->clone());
    for (const auto& e : sortKeys)     c->sortKeys.push_back(e->clone());
    for (const auto& ch : children)    c->children.push_back(ch->clone());
    return c;
}

size_t LogicalPlan::nodeCount() const {
    size_t count = 0;
    std::vector<const PlanNode*> stack{root_.get()};
    while (!stack.empty()) {
        const PlanNode* n = stack.back();
        stack.pop_back();
        count++;
        for (const auto& c : n->children) stack.push_back(c.get());
    }
    return count;
}

}  // namespace qpe
