#include "planner.hpp"

#include <utility>

namespace qpe {

namespace {

/// Build the output schema column for one projection expression.
///
/// A direct column reference keeps its relation/columnIndex, so Milestone 4's
/// projection pruning can track it precisely. A computed expression becomes a
/// derived column with no base-relation identity.
SchemaColumn projectionColumn(const BoundExpression& e, const std::string& outputName) {
    SchemaColumn col;
    col.type = e.type;
    if (e.kind == BoundExprKind::ColumnRef) {
        col.relation    = e.relation;
        col.columnIndex = e.columnIndex;
        col.name        = e.columnName;
        col.qualifier   = e.qualifier;
        col.derived     = false;
        // Only record an alias when it actually differs from the natural name,
        // so `SELECT u.name` displays as `u.name` and not twice over.
        const std::string natural =
            e.qualifier.empty() ? e.columnName : e.qualifier + "." + e.columnName;
        if (outputName != natural) col.outputAlias = outputName;
    } else {
        col.name        = outputName;
        col.derived     = true;
        col.outputAlias = outputName;
    }
    return col;
}

}  // namespace

// ------------------------------------------------- relational algebra -------

RelationalExprPtr Planner::raScan(const BoundRelation& rel) const {
    auto e = std::make_unique<RelationalExpr>(RelationalOperator::TableScan);
    e->tableName = rel.tableName;
    e->alias     = rel.alias;
    e->relation  = rel.id;
    return e;
}

RelationalExprPtr Planner::raFrom(const BoundQuery& query) const {
    const auto& relations = query.scope.relations();
    if (relations.empty()) return nullptr;

    // Left-deep join tree: ((A ⋈ B) ⋈ C). This mirrors the order the joins were
    // written, which is the *semantic* reading. Milestone 5 is free to reshape
    // it; doing so here would be optimization, which this milestone forbids.
    RelationalExprPtr current = raScan(relations[0]);

    for (size_t i = 0; i < query.joins.size(); ++i) {
        const BoundJoin& join = query.joins[i];
        // relations[i+1] is the right-hand table: relation IDs are assigned in
        // FROM-then-JOIN order, so index i+1 is join i's table.
        auto right = raScan(relations[i + 1]);

        auto joinExpr = std::make_unique<RelationalExpr>(RelationalOperator::Join);
        joinExpr->joinType = join.type;
        if (join.condition) joinExpr->predicate = join.condition->clone();
        joinExpr->operands.push_back(std::move(current));
        joinExpr->operands.push_back(std::move(right));
        current = std::move(joinExpr);
    }
    return current;
}

RelationalExprPtr Planner::buildRelationalAlgebra(const BoundQuery& query) {
    // FROM + JOIN
    RelationalExprPtr current = raFrom(query);
    if (!current) return nullptr;

    // WHERE -> σ
    if (query.whereClause) {
        auto sel = std::make_unique<RelationalExpr>(RelationalOperator::Selection);
        sel->predicate = query.whereClause->clone();
        sel->operands.push_back(std::move(current));
        current = std::move(sel);
    }

    // GROUP BY / aggregates -> γ
    if (query.hasAggregation) {
        auto agg = std::make_unique<RelationalExpr>(RelationalOperator::Aggregate);
        for (const auto& g : query.groupBy)    agg->groupingKeys.push_back(g->clone());
        for (const auto& a : query.aggregates) agg->aggregates.push_back(a->clone());
        agg->operands.push_back(std::move(current));
        current = std::move(agg);
    }

    // ORDER BY -> τ, below π for the same reason as in the logical plan: the
    // sort may reference columns the projection does not keep.
    if (!query.orderBy.empty()) {
        auto sort = std::make_unique<RelationalExpr>(RelationalOperator::Sort);
        for (const auto& o : query.orderBy) {
            sort->sortKeys.push_back(o.expression->clone());
            sort->sortDirections.push_back(o.direction);
        }
        sort->operands.push_back(std::move(current));
        current = std::move(sort);
    }

    // SELECT -> π
    {
        auto proj = std::make_unique<RelationalExpr>(RelationalOperator::Projection);
        for (const auto& item : query.selectList) {
            proj->projections.push_back(item.expression->clone());
            proj->projectionNames.push_back(item.outputName);
        }
        proj->operands.push_back(std::move(current));
        current = std::move(proj);
    }

    // LIMIT
    if (query.limit.has_value()) {
        auto limit = std::make_unique<RelationalExpr>(RelationalOperator::Limit);
        limit->limitCount = *query.limit;
        limit->operands.push_back(std::move(current));
        current = std::move(limit);
    }

    return current;
}

// ------------------------------------------------------ logical plan --------

PlanNodePtr Planner::makeNode(LogicalOperatorType op) {
    auto n = std::make_unique<PlanNode>(op);
    n->id = nextNodeId_++;
    return n;
}

PlanNodePtr Planner::planScan(const BoundRelation& rel) {
    auto n = makeNode(LogicalOperatorType::LogicalScan);
    n->tableName = rel.tableName;
    n->alias     = rel.alias;
    n->relation  = rel.id;

    // A scan emits every column of its table, in catalog order.
    std::vector<SchemaColumn> cols;
    for (size_t i = 0; i < rel.definition->columns.size(); ++i) {
        const CatalogColumn& c = rel.definition->columns[i];
        SchemaColumn sc;
        sc.relation    = rel.id;
        sc.columnIndex = static_cast<uint32_t>(i);
        sc.name        = c.name;
        sc.qualifier   = rel.alias;
        sc.type        = c.type;
        sc.nullable    = c.nullable;
        cols.push_back(std::move(sc));
    }
    n->outputSchema = Schema(std::move(cols));
    n->recomputeDerivedFields();
    return n;
}

PlanNodePtr Planner::planFrom(const BoundQuery& query) {
    const auto& relations = query.scope.relations();
    if (relations.empty()) return nullptr;

    PlanNodePtr current = planScan(relations[0]);

    for (size_t i = 0; i < query.joins.size(); ++i) {
        const BoundJoin& join = query.joins[i];
        auto right = planScan(relations[i + 1]);

        auto joinNode = makeNode(LogicalOperatorType::LogicalJoin);
        joinNode->joinType = join.type;
        if (join.condition) joinNode->predicate = join.condition->clone();
        joinNode->children.push_back(std::move(current));
        joinNode->children.push_back(std::move(right));
        joinNode->recomputeDerivedFields();
        current = std::move(joinNode);
    }
    return current;
}

Schema Planner::projectionSchema(const std::vector<BoundExprPtr>& projections,
                                 const std::vector<std::string>& names) const {
    std::vector<SchemaColumn> cols;
    for (size_t i = 0; i < projections.size(); ++i) {
        const std::string name = (i < names.size()) ? names[i] : std::string();
        cols.push_back(projectionColumn(*projections[i], name));
    }
    return Schema(std::move(cols));
}

LogicalPlanPtr Planner::buildLogicalPlan(const BoundQuery& query) {
    // Canonical SQL evaluation order. See the class comment for why this is not
    // the order the clauses are written in.

    // 1. FROM + 2. JOIN
    PlanNodePtr current = planFrom(query);
    if (!current) return nullptr;

    // 3. WHERE
    //
    // The filter is placed exactly here — directly above the joins — because
    // that is what the SQL *means*. It is deliberately NOT pushed down; that
    // rewrite is Milestone 4's job, and the whole point of having this plan is
    // to be the correct baseline the rewrite must preserve.
    if (query.whereClause) {
        auto filter = makeNode(LogicalOperatorType::LogicalFilter);
        filter->predicate = query.whereClause->clone();
        filter->children.push_back(std::move(current));
        filter->recomputeDerivedFields();
        current = std::move(filter);
    }

    // 4. GROUP BY / aggregation
    if (query.hasAggregation) {
        auto agg = makeNode(LogicalOperatorType::LogicalAggregate);
        std::vector<SchemaColumn> cols;

        for (const auto& g : query.groupBy) {
            auto c = g->clone();
            cols.push_back(projectionColumn(*c, boundExpressionToString(*c)));
            agg->groupingKeys.push_back(std::move(c));
        }
        for (const auto& a : query.aggregates) {
            auto c = a->clone();
            SchemaColumn sc;
            sc.name        = boundExpressionToString(*c);
            sc.type        = c->type;
            sc.derived     = true;
            sc.outputAlias = sc.name;
            cols.push_back(std::move(sc));
            agg->aggregates.push_back(std::move(c));
        }

        // An aggregate's output is exactly its grouping keys plus its
        // aggregate results — nothing else survives. That is why a non-grouped
        // column in the SELECT list is an error, which the binder already checked.
        agg->outputSchema = Schema(std::move(cols));
        agg->children.push_back(std::move(current));
        agg->recomputeDerivedFields();
        current = std::move(agg);
    }

    // 5. ORDER BY — placed BELOW the projection.
    //
    // Milestone 4 fix. This used to sit above the Project, which broke any
    // query sorting by a column it does not select: in
    //     SELECT name FROM users ORDER BY age
    // the Project emits only `name`, so a Sort above it has no `age` to sort by.
    // The plan validator caught it.
    //
    // Sorting before projecting is always well-defined (every base column and
    // every aggregate result is still available) and always equivalent: under
    // SQL's bag semantics a projection never adds, removes or reorders rows, so
    // π(τ(R)) and τ(π(R)) produce the same ordered result whenever the latter
    // is even computable. PostgreSQL makes the same choice, carrying
    // sort-only columns as hidden "resjunk" entries.
    if (!query.orderBy.empty()) {
        auto sort = makeNode(LogicalOperatorType::LogicalSort);
        for (const auto& o : query.orderBy) {
            sort->sortKeys.push_back(o.expression->clone());
            sort->sortDirections.push_back(o.direction);
        }
        sort->children.push_back(std::move(current));
        sort->recomputeDerivedFields();
        current = std::move(sort);
    }

    // 6. SELECT (projection)
    //
    // Everything below still sees every column it needs. Narrowing the column
    // lists underneath is projection *pruning*, a later optimization.
    {
        auto proj = makeNode(LogicalOperatorType::LogicalProject);
        for (const auto& item : query.selectList) {
            proj->projections.push_back(item.expression->clone());
            proj->projectionNames.push_back(item.outputName);
        }
        proj->outputSchema = projectionSchema(proj->projections, proj->projectionNames);
        proj->children.push_back(std::move(current));
        // Computes `relations` from the child; leaves the Project schema alone.
        proj->recomputeDerivedFields();
        current = std::move(proj);
    }

    // 7. LIMIT
    if (query.limit.has_value()) {
        auto limit = makeNode(LogicalOperatorType::LogicalLimit);
        limit->limitCount = *query.limit;
        limit->children.push_back(std::move(current));
        limit->recomputeDerivedFields();
        current = std::move(limit);
    }

    return std::make_unique<LogicalPlan>(std::move(current), nextNodeId_);
}

}  // namespace qpe
