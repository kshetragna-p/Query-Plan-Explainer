#pragma once
#include <string>
#include <vector>

#include "../binder/bound_expression.hpp"
#include "../catalog/schema.hpp"
#include "../stats/statistics.hpp"
#include "estimate.hpp"

namespace qpe {

/// Documented fallbacks, all in one place.
///
/// Every constant here is a *convention*, not a measurement, and each one is used
/// only when the corresponding statistic is missing. Where a value matches
/// PostgreSQL's documented default we say so — not because we reproduce
/// PostgreSQL, but because "0.005" is otherwise an unexplained magic number, and
/// borrowing a well-known convention is more honest than inventing a fresh one.
struct EstimationConfig {
    /// Rows assumed for a table with no `rowCount`. PostgreSQL's planner assumes
    /// 10 pages for a never-ANALYZEd table; we state a row count directly.
    double defaultTableRowCount = 1000.0;

    /// Rows per page, used to derive a page count when statistics give only rows.
    double defaultRowsPerPage = 100.0;

    /// Equality selectivity with no NDV available. Matches PostgreSQL's
    /// `DEFAULT_EQ_SEL`.
    double defaultEqualitySelectivity = 0.005;

    /// Range selectivity with no min/max available. Matches PostgreSQL's
    /// `DEFAULT_INEQ_SEL`.
    double defaultRangeSelectivity = 1.0 / 3.0;

    /// Selectivity for a predicate whose shape the model does not understand at
    /// all (a function call, an opaque expression). Deliberately not 1.0: a
    /// predicate we cannot read still filters *something*, and assuming it filters
    /// nothing would systematically overestimate every plan that contains one.
    double defaultUnknownSelectivity = 1.0 / 3.0;

    /// NDV assumed for a column with none, expressed as a fraction of the
    /// table's rows. 0.1 means "assume 10% of rows hold distinct values".
    double defaultDistinctFraction = 0.1;

    /// Distinct groups assumed per grouping key with no NDV, as a fraction of
    /// input rows.
    double defaultGroupingFraction = 0.1;

    /// Floor for every cardinality estimate. One row, not zero: a zero-row
    /// estimate propagates zero cost to everything above it and makes an
    /// arbitrarily bad plan look free. PostgreSQL clamps the same way.
    double minimumRows = 1.0;
};

/// The result of estimating one predicate.
struct SelectivityEstimate {
    /// Fraction of input rows expected to pass, in [0, 1].
    double             fraction   = 1.0;
    EstimateConfidence confidence = EstimateConfidence::Defaulted;
    /// Human-readable derivation, e.g. `1/NDV(users.age) = 1/73 = 0.0137`.
    std::string        explanation;
};

/// Estimates what fraction of rows a predicate passes.
///
/// Split out from the cardinality estimator on purpose: selectivity is a
/// statement about a *predicate*, cardinality is a statement about an
/// *operator*, and cost is a statement about an *algorithm*. Three questions,
/// three types. It also means each can be tested in isolation, which matters
/// most for this one — a selectivity bug is invisible in a plan and obvious in a
/// unit test.
///
/// ### Assumptions, stated once
///
/// 1. **Uniformity.** Values are assumed evenly spread over their range and over
///    their distinct values. Real data is skewed; modelling skew needs
///    histograms, which this milestone does not build.
/// 2. **Independence.** `P(A AND B) = P(A) x P(B)`. Real predicates correlate
///    (`city = 'Paris' AND country = 'France'`), and this model will
///    underestimate such conjunctions badly. It is the same assumption
///    PostgreSQL makes without extended statistics.
/// 3. **NULLs never satisfy a comparison.** Every selectivity is scaled by
///    `(1 - nullFraction)` when that statistic is available.
class SelectivityEstimator {
public:
    SelectivityEstimator(const StatisticsCatalog& stats, EstimationConfig config = {})
        : stats_(stats), config_(std::move(config)) {}

    /// `relationNames` maps a RelationId to the *table* it scans, which is what
    /// the statistics catalog is keyed by. It cannot be derived from the
    /// expression alone: a ColumnRef knows its RelationId and its column name,
    /// but only the plan knows that R0 is `users`.
    using RelationNames = std::map<RelationId, std::string>;

    SelectivityEstimate estimate(const BoundExpression& predicate,
                                 const RelationNames& relationNames) const;

    /// Selectivity of a conjunction of separately-supplied predicates, under the
    /// independence assumption. Used by the join estimator, which has its
    /// conjuncts already split.
    SelectivityEstimate estimateConjunction(const std::vector<const BoundExpression*>& conjuncts,
                                            const RelationNames& relationNames) const;

    /// Effective NDV of a column, capped by a known row count.
    ///
    /// Capping matters: after `WHERE u.id = 5` the input holds one row, so the
    /// NDV of any column in it cannot exceed one. Using an uncapped base-table
    /// NDV in a join formula above a selective filter is one of the classic ways
    /// to underestimate a join by orders of magnitude.
    struct DistinctEstimate {
        double             value = 1.0;
        EstimateConfidence confidence = EstimateConfidence::Defaulted;
        bool               fromStatistics = false;
    };
    DistinctEstimate distinctValues(const BoundExpression& columnRef,
                                    const RelationNames& relationNames,
                                    double inputRows) const;

    const EstimationConfig& config() const { return config_; }

private:
    SelectivityEstimate comparison(const BoundExpression& e,
                                   const RelationNames& relationNames) const;
    SelectivityEstimate equality(const BoundExpression& column, const BoundExpression& literal,
                                 bool negated, const RelationNames& relationNames) const;
    SelectivityEstimate range(const BoundExpression& column, const BoundExpression& literal,
                              BinaryOperator op, const RelationNames& relationNames) const;
    SelectivityEstimate columnToColumn(const BoundExpression& left, const BoundExpression& right,
                                       const RelationNames& relationNames) const;

    /// The (1 - nullFraction) factor, and whether it was known.
    struct NullFactor {
        double value = 1.0;
        bool   known = false;
    };
    NullFactor nullFactor(const BoundExpression& columnRef,
                          const RelationNames& relationNames) const;

    const ColumnStatistics* columnStats(const BoundExpression& columnRef,
                                        const RelationNames& relationNames) const;

    const StatisticsCatalog& stats_;
    EstimationConfig         config_;
};

/// Numeric value of a literal, if it has one. Strings and NULL return nullopt —
/// a string bound cannot be placed on a numeric min/max axis, so the estimator
/// falls back rather than guessing.
std::optional<double> literalAsNumber(const BoundExpression& e);

}  // namespace qpe
