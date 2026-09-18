#pragma once
#include <string>

namespace qpe {

/// The relational algebra operator vocabulary.
///
/// **What this layer is.** Relational algebra is the *mathematics* of queries:
/// a closed set of operators, each taking relations and producing a relation.
/// Because it is closed and each operator has precise semantics, you can
/// *prove* that one expression equals another — which is what makes
/// optimization sound rather than hopeful. Milestone 4's predicate pushdown is
/// exactly the identity
///
///     σ_p(R ⋈ S) ≡ R ⋈ σ_p(S)     when p references only attributes of S
///
/// **What this layer is not.** These are descriptions, not executors. No
/// operator here has an `execute()` method, because this project plans queries
/// and does not run them (PostgreSQL runs them, from Milestone 7). Keeping that
/// explicit is what stops the project sprawling into a storage engine.
///
/// The distinction between this and the logical plan (plan/) is the one worth
/// being able to state in an interview:
///
///   | Relational algebra        | Logical plan                          |
///   |---------------------------|---------------------------------------|
///   | A mathematical expression  | An operator tree a system manipulates |
///   | Operator + operands only   | + node IDs, schemas, RelationSet, cost|
///   | Equality = same relation   | Equality = same tree                  |
///   | Proves a rewrite is sound  | Is the thing being rewritten          |
enum class RelationalOperator {
    TableScan,   ///< a base relation:        R
    Selection,   ///< σ_predicate(R)          filters rows
    Projection,  ///< π_columns(R)            chooses/computes columns
    Join,        ///< R ⋈_condition S         combines two relations
    Aggregate,   ///< γ_{keys; aggs}(R)       grouping and aggregation
    Sort,        ///< τ_{keys}(R)             ordering (not classical RA; see below)
    Limit,       ///< limit_n(R)              row cap (not classical RA either)
};

const char* toString(RelationalOperator op);

/// The single-character mathematical symbol, where one exists.
///
/// Sort and Limit have no symbol in classical relational algebra, because
/// classical RA works on *sets*, which are unordered and unbounded. SQL works
/// on *bags* with an optional ordering, so real systems extend the algebra with
/// τ (tau, sort) and a limit operator. Being able to explain that gap is a good
/// interview answer: it is the same reason SQL's π does not deduplicate.
const char* symbolOf(RelationalOperator op);

}  // namespace qpe
