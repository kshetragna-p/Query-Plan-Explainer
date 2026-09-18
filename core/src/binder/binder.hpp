#pragma once
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "../ast/ast.hpp"
#include "../catalog/schema.hpp"
#include "../common/diagnostic.hpp"
#include "../common/result.hpp"
#include "bound_expression.hpp"
#include "scope.hpp"

namespace qpe {

/// One output column of the query, after binding.
struct BoundSelectItem {
    BoundExprPtr               expression;
    std::optional<std::string> alias;
    /// Display name for this output column, used to build the Project schema.
    std::string                outputName;
};

struct BoundJoin {
    JoinType     type = JoinType::Inner;
    RelationId   relation = 0;      ///< the right-hand relation being joined in
    BoundExprPtr condition;
};

struct BoundOrderByItem {
    BoundExprPtr  expression;
    SortDirection direction = SortDirection::Ascending;
};

/// A fully resolved query.
///
/// Everything here is validated: every column reference names a real column of
/// a real relation, every expression has an inferred type, and every expression
/// carries the RelationSet the optimizer needs.
struct BoundQuery {
    Scope                         scope;
    std::vector<BoundSelectItem>  selectList;
    BoundExprPtr                  whereClause;     ///< null when absent
    std::vector<BoundExprPtr>     groupBy;
    std::vector<BoundExprPtr>     aggregates;      ///< distinct aggregates found
    std::vector<BoundOrderByItem> orderBy;
    std::optional<int64_t>        limit;
    std::vector<BoundJoin>        joins;
    RelationId                    baseRelation = 0;
    bool                          hasAggregation = false;
};

using BoundQueryPtr = std::unique_ptr<BoundQuery>;

/// AST -> BoundQuery.
///
/// Architecture Decision 4: binding is a mandatory, separate phase between
/// parsing and planning. No optimizer rule ever resolves a name or inspects an
/// alias string — by the time a plan exists, every reference is a
/// (RelationId, columnIndex) pair.
///
/// Why that matters concretely: predicate pushdown must answer "which relations
/// does this predicate touch?". With strings, every rule re-resolves aliases and
/// they drift apart. With RelationSet computed once here, the question is a
/// bitmask test. The classic failure this prevents is `orders o1 JOIN orders o2`,
/// where string matching on the alias prefix cannot distinguish the two sides.
///
/// Never throws. Collects several errors where it safely can.
class Binder {
public:
    Binder(const Catalog& catalog, std::string source);

    Result<BoundQueryPtr> bind(const SelectStatement& stmt);

    const Diagnostics& errors() const { return errors_; }

private:
    // FROM/JOIN -> scope
    bool bindFromClause(const SelectStatement& stmt, BoundQuery& query);

    // Expression binding. Returns nullptr on failure (error already recorded).
    BoundExprPtr bindExpression(const Expression& expr);
    BoundExprPtr bindColumnRef(const Expression& expr);
    BoundExprPtr bindBinaryOp(const Expression& expr);
    BoundExprPtr bindUnaryOp(const Expression& expr);
    BoundExprPtr bindFunctionCall(const Expression& expr);
    BoundExprPtr bindLiteral(const Expression& expr);

    bool bindSelectList(const SelectStatement& stmt, BoundQuery& query);
    bool bindGroupBy(const SelectStatement& stmt, BoundQuery& query);
    bool bindOrderBy(const SelectStatement& stmt, BoundQuery& query);

    /// Validate that with GROUP BY present, every non-aggregate select
    /// expression is a grouping key. This is the classic
    /// "column must appear in the GROUP BY clause" check.
    bool validateAggregation(BoundQuery& query, const SelectStatement& stmt);

    /// Collect aggregates into query.aggregates, deduplicating by printed form.
    void collectAggregates(const BoundExpression& e, BoundQuery& query);

    void error(const std::string& message, const SourceLocation& loc,
               const std::string& hint = "");

    const Catalog& catalog_;
    std::string    source_;
    Scope*         scope_ = nullptr;   ///< the query being bound; non-owning
    Diagnostics    errors_;
    RelationId     nextRelationId_ = 0;
};

}  // namespace qpe
