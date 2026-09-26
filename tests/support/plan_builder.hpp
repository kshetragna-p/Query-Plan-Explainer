#pragma once
// Builds logical plans by hand, for shapes the planner never produces today:
// stacked filters, a filter above a projection / sort / limit / aggregate, and
// joins of non-INNER type. The optimizer must handle ANY well-formed plan, not
// just the planner's current output — later milestones (HAVING, subquery
// flattening, projection pruning) will create exactly these shapes.

#include <map>
#include <string>
#include <utility>
#include <vector>

#include "catalog/schema.hpp"
#include "plan/plan_node.hpp"

namespace qpe::test {

/// Build a vector of move-only expressions: `exprs(a(), b())`. A braced list
/// cannot be used because std::initializer_list only offers const access.
template <typename... T>
std::vector<BoundExprPtr> exprs(T&&... e) {
    std::vector<BoundExprPtr> v;
    (v.push_back(std::forward<T>(e)), ...);
    return v;
}

class PlanBuilder {
public:
    // Takes the catalog BY VALUE. An earlier version stored `const Catalog&`,
    // and `PlanBuilder b(Catalog::sampleCatalog())` then bound that member to a
    // temporary destroyed at the end of the statement: a dangling reference.
    // A reference member never extends a temporary's lifetime.
    explicit PlanBuilder(Catalog catalog) : catalog_(std::move(catalog)) {}

    /// Declare a relation before building anything that references it.
    ///
    /// Needed because C++ does not specify the order in which function
    /// arguments are evaluated (GCC goes right-to-left). In
    ///     b.sort(b.scan("users", 0, "u"), b.col(0, "age"))
    /// `col(0, ...)` may run before `scan` — so column lookup cannot depend on
    /// scan() having been called first.
    void declare(RelationId rel, const std::string& table, const std::string& alias) {
        rels_[rel] = {catalog_.findTable(table), alias};
    }

    PlanNodePtr scan(const std::string& table, RelationId rel, const std::string& alias) {
        declare(rel, table, alias);
        const TableDefinition* def = rels_[rel].first;
        auto n = node(LogicalOperatorType::LogicalScan);
        n->tableName = table;
        n->alias     = alias;
        n->relation  = rel;
        std::vector<SchemaColumn> cols;
        for (size_t i = 0; i < def->columns.size(); ++i) {
            SchemaColumn c;
            c.relation = rel;
            c.columnIndex = static_cast<uint32_t>(i);
            c.name = def->columns[i].name;
            c.qualifier = alias;
            c.type = def->columns[i].type;
            cols.push_back(c);
        }
        n->outputSchema = Schema(std::move(cols));
        n->recomputeDerivedFields();
        return n;
    }

    BoundExprPtr col(RelationId rel, const std::string& column) const {
        const auto& [def, alias] = rels_.at(rel);
        const auto idx = def->indexOf(column);
        auto e = std::make_unique<BoundExpression>(BoundExprKind::ColumnRef);
        e->relation    = rel;
        e->columnIndex = *idx;
        e->columnName  = column;
        e->qualifier   = alias;
        e->type        = def->columns[*idx].type;
        e->relations   = relationSetOf(rel);
        return e;
    }

    static BoundExprPtr lit(int64_t v) {
        auto e = std::make_unique<BoundExpression>(BoundExprKind::Literal);
        e->literalKind = LiteralKind::Integer;
        e->intValue    = v;
        e->literalText = std::to_string(v);
        e->type        = DataType::Integer;
        return e;
    }

    static BoundExprPtr bin(BinaryOperator op, BoundExprPtr l, BoundExprPtr r) {
        auto e = std::make_unique<BoundExpression>(BoundExprKind::BinaryOp);
        e->binaryOp  = op;
        e->relations = l->relations | r->relations;
        const bool arith = op == BinaryOperator::Add || op == BinaryOperator::Subtract ||
                           op == BinaryOperator::Multiply || op == BinaryOperator::Divide ||
                           op == BinaryOperator::Modulo;
        e->type = arith ? arithmeticResultType(l->type, r->type) : DataType::Boolean;
        e->left  = std::move(l);
        e->right = std::move(r);
        return e;
    }
    static BoundExprPtr gt(BoundExprPtr l, BoundExprPtr r) { return bin(BinaryOperator::Greater, std::move(l), std::move(r)); }
    static BoundExprPtr lt(BoundExprPtr l, BoundExprPtr r) { return bin(BinaryOperator::Less, std::move(l), std::move(r)); }
    static BoundExprPtr eq(BoundExprPtr l, BoundExprPtr r) { return bin(BinaryOperator::Equal, std::move(l), std::move(r)); }
    static BoundExprPtr and_(BoundExprPtr l, BoundExprPtr r) { return bin(BinaryOperator::And, std::move(l), std::move(r)); }
    static BoundExprPtr or_(BoundExprPtr l, BoundExprPtr r) { return bin(BinaryOperator::Or, std::move(l), std::move(r)); }

    static BoundExprPtr countStar() {
        auto e = std::make_unique<BoundExpression>(BoundExprKind::Aggregate);
        e->aggregate = AggregateFunction::Count;
        e->countStar = true;
        e->type = DataType::Integer;
        return e;
    }

    static BoundExprPtr scalarFn(const std::string& name, BoundExprPtr arg) {
        auto e = std::make_unique<BoundExpression>(BoundExprKind::FunctionCall);
        e->functionName = name;
        e->type         = DataType::Integer;
        e->relations    = arg->relations;
        e->arguments.push_back(std::move(arg));
        return e;
    }

    PlanNodePtr filter(PlanNodePtr child, BoundExprPtr pred) {
        auto n = node(LogicalOperatorType::LogicalFilter);
        n->predicate = std::move(pred);
        n->children.push_back(std::move(child));
        n->recomputeDerivedFields();
        return n;
    }

    PlanNodePtr join(PlanNodePtr l, PlanNodePtr r, BoundExprPtr cond,
                     JoinType type = JoinType::Inner) {
        auto n = node(LogicalOperatorType::LogicalJoin);
        n->joinType  = type;
        n->predicate = std::move(cond);
        n->children.push_back(std::move(l));
        n->children.push_back(std::move(r));
        n->recomputeDerivedFields();
        return n;
    }

    PlanNodePtr project(PlanNodePtr child, std::vector<BoundExprPtr> exprs) {
        auto n = node(LogicalOperatorType::LogicalProject);
        std::vector<SchemaColumn> cols;
        for (auto& e : exprs) {
            cols.push_back(columnFor(*e));
            n->projectionNames.push_back(cols.back().displayName());
            n->projections.push_back(std::move(e));
        }
        n->outputSchema = Schema(std::move(cols));
        n->children.push_back(std::move(child));
        n->recomputeDerivedFields();
        return n;
    }

    PlanNodePtr sort(PlanNodePtr child, BoundExprPtr key) {
        auto n = node(LogicalOperatorType::LogicalSort);
        n->sortKeys.push_back(std::move(key));
        n->sortDirections.push_back(SortDirection::Ascending);
        n->children.push_back(std::move(child));
        n->recomputeDerivedFields();
        return n;
    }

    PlanNodePtr limit(PlanNodePtr child, int64_t count) {
        auto n = node(LogicalOperatorType::LogicalLimit);
        n->limitCount = count;
        n->children.push_back(std::move(child));
        n->recomputeDerivedFields();
        return n;
    }

    PlanNodePtr aggregate(PlanNodePtr child, std::vector<BoundExprPtr> keys,
                          std::vector<BoundExprPtr> aggs) {
        auto n = node(LogicalOperatorType::LogicalAggregate);
        std::vector<SchemaColumn> cols;
        for (auto& k : keys) { cols.push_back(columnFor(*k)); n->groupingKeys.push_back(std::move(k)); }
        for (auto& a : aggs) { cols.push_back(columnFor(*a)); n->aggregates.push_back(std::move(a)); }
        n->outputSchema = Schema(std::move(cols));
        n->children.push_back(std::move(child));
        n->recomputeDerivedFields();
        return n;
    }

    LogicalPlan finish(PlanNodePtr root) { return LogicalPlan(std::move(root), nextId_); }

private:
    PlanNodePtr node(LogicalOperatorType op) {
        auto n = std::make_unique<PlanNode>(op);
        n->id = nextId_++;
        return n;
    }

    static SchemaColumn columnFor(const BoundExpression& e) {
        SchemaColumn c;
        c.type = e.type;
        if (e.kind == BoundExprKind::ColumnRef) {
            c.relation = e.relation;
            c.columnIndex = e.columnIndex;
            c.name = e.columnName;
            c.qualifier = e.qualifier;
        } else {
            c.name = boundExpressionToString(e);
            c.derived = true;
        }
        return c;
    }

    Catalog catalog_;
    std::map<RelationId, std::pair<const TableDefinition*, std::string>> rels_;
    NodeId nextId_ = 1;
};

}  // namespace qpe::test
