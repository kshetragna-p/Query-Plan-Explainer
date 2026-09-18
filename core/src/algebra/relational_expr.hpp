#pragma once
#include <memory>
#include <string>
#include <vector>

#include "../ast/ast.hpp"        // JoinType, SortDirection — shared vocabulary
#include "../binder/bound_expression.hpp"
#include "../catalog/schema.hpp"
#include "operators.hpp"

namespace qpe {

class RelationalExpr;
using RelationalExprPtr = std::unique_ptr<RelationalExpr>;

/// A relational algebra expression: an operator applied to operand relations.
///
/// This is intentionally *thin*. It carries an operator, its operands, and the
/// parameters that operator needs — and nothing else. No node IDs, no schemas,
/// no cost slots. Those belong to the logical plan, and their absence here is
/// the point: an RA expression denotes a relation, and two expressions that
/// denote the same relation are equal regardless of how a planner labelled them.
///
/// Ownership is unique, as in the AST: an RA expression is a tree.
class RelationalExpr {
public:
    RelationalOperator op;
    std::vector<RelationalExprPtr> operands;

    // --- TableScan ---
    std::string tableName;
    std::string alias;
    RelationId  relation = 0;

    // --- Selection / Join ---
    BoundExprPtr predicate;          ///< σ's predicate, or ⋈'s condition
    JoinType     joinType = JoinType::Inner;

    // --- Projection ---
    std::vector<BoundExprPtr> projections;
    std::vector<std::string>  projectionNames;

    // --- Aggregate ---
    std::vector<BoundExprPtr> groupingKeys;
    std::vector<BoundExprPtr> aggregates;

    // --- Sort ---
    std::vector<BoundExprPtr>  sortKeys;
    std::vector<SortDirection> sortDirections;

    // --- Limit ---
    int64_t limitCount = 0;

    explicit RelationalExpr(RelationalOperator o) : op(o) {}

    RelationalExpr(const RelationalExpr&)            = delete;
    RelationalExpr& operator=(const RelationalExpr&) = delete;
};

/// Render an RA expression in standard mathematical notation, e.g.
///
///     π_{u.name, o.amount}(σ_{(o.amount > 100)}(users ⋈_{(u.id = o.user_id)} orders))
///
/// Deterministic: the same expression always renders identically, so tests can
/// compare strings and the CLI output is stable.
std::string renderRelationalAlgebra(const RelationalExpr& expr);

/// Multi-line indented rendering, easier to read for large queries.
std::string renderRelationalAlgebraTree(const RelationalExpr& expr);

}  // namespace qpe
