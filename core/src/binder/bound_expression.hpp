#pragma once
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "../ast/expression.hpp"
#include "../catalog/schema.hpp"
#include "../common/source_location.hpp"

namespace qpe {

class BoundExpression;
using BoundExprPtr = std::unique_ptr<BoundExpression>;

/// Post-binding expression kinds. Deliberately parallel to ExprKind, minus
/// `Star`: `SELECT *` is expanded into explicit column references by the
/// binder, and `COUNT(*)` becomes an Aggregate with no arguments. Nothing
/// downstream should ever have to reason about a star again.
enum class BoundExprKind {
    Literal,
    ColumnRef,     ///< resolved: carries RelationId + column index
    BinaryOp,
    UnaryOp,
    FunctionCall,  ///< non-aggregate scalar function
    Aggregate,     ///< COUNT / SUM / AVG / MIN / MAX
};

enum class AggregateFunction { Count, Sum, Avg, Min, Max };

const char* toString(BoundExprKind k);
const char* toString(AggregateFunction f);

/// Recognize an aggregate by name, case-insensitively. nullopt if not one.
std::optional<AggregateFunction> lookupAggregate(const std::string& name);

/// A resolved expression.
///
/// Why a SEPARATE tree rather than annotating the AST in place:
///   - The AST's contract (Milestone 2) is that it is a faithful record of what
///     was written. Mutating it to hold resolution results breaks that, and
///     makes "print the AST" and "print the bound AST" the same thing.
///   - Binding *changes shape*: `SELECT *` expands to N columns, `COUNT(*)`
///     becomes an Aggregate. That is a transformation, not an annotation.
///   - The optimizer only ever sees bound expressions, so it cannot accidentally
///     depend on unresolved string qualifiers.
///
/// Same tagged-union design as the AST (Architecture Decision 8), for the same
/// reason: the optimizer pattern-matches on structure constantly.
class BoundExpression {
public:
    BoundExprKind  kind;
    SourceLocation location;
    DataType       type = DataType::Unknown;   ///< inferred during binding

    /// Which base relations this expression references, as a bitset.
    ///
    /// **This is the field Milestone 4 is built on.** Computed once here as a
    /// bottom-up union over the tree, so no optimizer rule ever re-derives it
    /// (and no two rules can derive it differently).
    RelationSet    relations = 0;

    // --- Literal ---
    LiteralKind literalKind = LiteralKind::Null;
    std::string literalText;
    int64_t     intValue    = 0;
    double      floatValue  = 0.0;
    bool        boolValue   = false;

    // --- ColumnRef (resolved) ---
    RelationId  relation    = 0;
    uint32_t    columnIndex = 0;
    std::string columnName;      ///< as defined in the catalog
    std::string qualifier;       ///< alias or table name, for display

    // --- BinaryOp / UnaryOp ---
    BinaryOperator binaryOp = BinaryOperator::Equal;
    UnaryOperator  unaryOp  = UnaryOperator::Not;
    BoundExprPtr   left;
    BoundExprPtr   right;

    // --- FunctionCall / Aggregate ---
    std::string               functionName;
    AggregateFunction         aggregate = AggregateFunction::Count;
    std::vector<BoundExprPtr> arguments;
    /// True for COUNT(*) specifically: an aggregate over rows, not a column.
    bool                      countStar = false;

    explicit BoundExpression(BoundExprKind k) : kind(k) {}

    BoundExpression(const BoundExpression&)            = delete;
    BoundExpression& operator=(const BoundExpression&) = delete;

    /// Deep copy. Milestone 4 needs this when a rule relocates a predicate.
    BoundExprPtr clone() const;

    /// True when this expression or any descendant is an aggregate. Used to
    /// split the SELECT list into grouping and aggregate parts.
    bool containsAggregate() const;
};

/// Human-readable infix form, e.g. `(o.amount > 100)`. Used by plan labels,
/// the RA renderer, and tests.
std::string boundExpressionToString(const BoundExpression& e);

}  // namespace qpe
