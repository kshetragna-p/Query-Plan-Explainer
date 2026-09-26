#pragma once
#include <vector>

#include "../binder/bound_expression.hpp"
#include "../catalog/schema.hpp"

namespace qpe {

/// Split a predicate into its top-level conjuncts, flattening nested ANDs:
///     a AND (b AND c)  ->  [a, b, c]
///     (a OR b) AND c   ->  [(a OR b), c]      -- OR is never split
/// Returns deep copies; the input is untouched.
///
/// Why splitting matters: a predicate is pushed as a unit, so `u.age > 1 AND
/// o.amount > 2` as a whole references both sides of a join and could go
/// nowhere. Split, each conjunct references one side and can go to that side.
/// This is sound because σ_{p∧q}(R) ≡ σ_p(σ_q(R)).
std::vector<BoundExprPtr> splitConjuncts(const BoundExpression& predicate);

/// Inverse of splitConjuncts: a left-deep AND chain, or nullptr for an empty list.
BoundExprPtr combineConjuncts(std::vector<BoundExprPtr> conjuncts);

/// Can `expr` be evaluated over rows with this schema?
///
/// Every ColumnRef must match a non-derived schema column by (relation,
/// columnIndex) — not by name, which is ambiguous in a self-join. An aggregate
/// sub-expression matches a derived column with the same rendering (that is how
/// an aggregate's output is referenced above it).
///
/// This is the column-tracking check the pushdown rule uses before moving a
/// predicate below any operator, and the check the plan validator uses to prove
/// a plan is well-formed.
bool isComputableFrom(const BoundExpression& expr, const Schema& schema);

/// True if the expression calls a non-aggregate function. We have no function
/// catalog, so we cannot know whether such a function is deterministic; the
/// pushdown rule treats it conservatively.
bool containsScalarFunction(const BoundExpression& expr);

/// All ColumnRef leaves, in left-to-right order.
void collectColumnRefs(const BoundExpression& expr,
                       std::vector<const BoundExpression*>& out);

}  // namespace qpe
