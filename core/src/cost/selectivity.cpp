#include "selectivity.hpp"

#include <algorithm>
#include <cmath>
#include <sstream>

#include "../opt/predicate_utils.hpp"

namespace qpe {

const char* toString(EstimateConfidence c) {
    switch (c) {
        case EstimateConfidence::FromStatistics:     return "from statistics";
        case EstimateConfidence::PartiallyDefaulted: return "partially defaulted";
        case EstimateConfidence::Defaulted:          return "defaulted";
    }
    return "unknown";
}

namespace {

/// Format a fraction for an explanation string: enough digits to be checkable,
/// not so many that it looks like a measurement.
std::string frac(double v) {
    std::ostringstream s;
    if (v != 0.0 && std::abs(v) < 1e-4) {
        s.setf(std::ios::scientific);
        s.precision(3);
    } else {
        s.setf(std::ios::fixed);
        s.precision(6);
    }
    s << v;
    std::string out = s.str();
    // Trim trailing zeros on fixed notation so 0.500000 reads as 0.5.
    if (out.find('e') == std::string::npos && out.find('.') != std::string::npos) {
        while (out.size() > 1 && out.back() == '0') out.pop_back();
        if (!out.empty() && out.back() == '.') out.pop_back();
    }
    return out;
}

std::string plain(double v) {
    std::ostringstream s;
    if (v == std::floor(v) && std::abs(v) < 1e15) {
        s << static_cast<long long>(v);
    } else {
        s.setf(std::ios::fixed);
        s.precision(2);
        s << v;
    }
    return s.str();
}

double clamp01(double v) { return std::min(1.0, std::max(0.0, v)); }

bool isComparison(BinaryOperator op) {
    switch (op) {
        case BinaryOperator::Equal:
        case BinaryOperator::NotEqual:
        case BinaryOperator::Less:
        case BinaryOperator::Greater:
        case BinaryOperator::LessEqual:
        case BinaryOperator::GreaterEqual:
            return true;
        case BinaryOperator::Add:
        case BinaryOperator::Subtract:
        case BinaryOperator::Multiply:
        case BinaryOperator::Divide:
        case BinaryOperator::Modulo:
        case BinaryOperator::And:
        case BinaryOperator::Or:
            return false;
    }
    return false;
}

/// Mirror a comparison so the column is always on the left: `100 < o.amount`
/// becomes `o.amount > 100`. Without this, half of every predicate shape would
/// silently fall through to the unknown-selectivity default.
BinaryOperator mirror(BinaryOperator op) {
    switch (op) {
        case BinaryOperator::Less:         return BinaryOperator::Greater;
        case BinaryOperator::Greater:      return BinaryOperator::Less;
        case BinaryOperator::LessEqual:    return BinaryOperator::GreaterEqual;
        case BinaryOperator::GreaterEqual: return BinaryOperator::LessEqual;
        default:                           return op;   // = and <> are symmetric
    }
}

std::string columnLabel(const BoundExpression& c) {
    if (!c.qualifier.empty()) return c.qualifier + "." + c.columnName;
    return c.columnName;
}

}  // namespace

std::optional<double> literalAsNumber(const BoundExpression& e) {
    if (e.kind != BoundExprKind::Literal) return std::nullopt;
    switch (e.literalKind) {
        case LiteralKind::Integer: return static_cast<double>(e.intValue);
        case LiteralKind::Float:   return e.floatValue;
        case LiteralKind::Boolean: return e.boolValue ? 1.0 : 0.0;
        case LiteralKind::String:  return std::nullopt;
        case LiteralKind::Null:    return std::nullopt;
    }
    return std::nullopt;
}

// ----------------------------------------------------------- column lookup ---

const ColumnStatistics* SelectivityEstimator::columnStats(
    const BoundExpression& columnRef, const RelationNames& relationNames) const {
    if (columnRef.kind != BoundExprKind::ColumnRef) return nullptr;
    auto it = relationNames.find(columnRef.relation);
    if (it == relationNames.end()) return nullptr;
    return stats_.columnStatistics(it->second, columnRef.columnName);
}

SelectivityEstimator::NullFactor SelectivityEstimator::nullFactor(
    const BoundExpression& columnRef, const RelationNames& relationNames) const {
    const ColumnStatistics* c = columnStats(columnRef, relationNames);
    if (!c || !c->nullFraction.has_value()) return {1.0, false};
    return {1.0 - *c->nullFraction, true};
}

SelectivityEstimator::DistinctEstimate SelectivityEstimator::distinctValues(
    const BoundExpression& columnRef, const RelationNames& relationNames,
    double inputRows) const {
    DistinctEstimate out;
    const ColumnStatistics* c = columnStats(columnRef, relationNames);

    if (c && c->distinctValues.has_value() && *c->distinctValues > 0.0) {
        out.value          = *c->distinctValues;
        out.confidence     = EstimateConfidence::FromStatistics;
        out.fromStatistics = true;
    } else {
        // No NDV: assume a fraction of the input holds distinct values.
        out.value      = std::max(1.0, inputRows * config_.defaultDistinctFraction);
        out.confidence = EstimateConfidence::PartiallyDefaulted;
    }

    // Cap by the rows actually flowing in. A base-table NDV of 100,000 is
    // meaningless above a filter that leaves 3 rows.
    if (inputRows > 0.0 && out.value > inputRows) out.value = inputRows;
    out.value = std::max(1.0, out.value);
    return out;
}

// ------------------------------------------------------------- entry points --

SelectivityEstimate SelectivityEstimator::estimate(const BoundExpression& predicate,
                                                   const RelationNames& relationNames) const {
    switch (predicate.kind) {
        case BoundExprKind::Literal:
            // `WHERE TRUE` / `ON TRUE` — exact, and worth handling rather than
            // routing through the unknown default.
            if (predicate.literalKind == LiteralKind::Boolean) {
                return {predicate.boolValue ? 1.0 : 0.0, EstimateConfidence::FromStatistics,
                        predicate.boolValue ? "constant TRUE passes every row"
                                            : "constant FALSE passes no rows"};
            }
            if (predicate.literalKind == LiteralKind::Null) {
                return {0.0, EstimateConfidence::FromStatistics,
                        "constant NULL is never true, so no rows pass"};
            }
            break;

        case BoundExprKind::ColumnRef:
            // A bare boolean column used as a predicate: `WHERE u.active`. Its
            // selectivity is the fraction of TRUE values, which we do not record,
            // so it falls back to 1/NDV — for a boolean, NDV is 2, giving 0.5.
            if (predicate.type == DataType::Boolean) {
                const DistinctEstimate ndv = distinctValues(predicate, relationNames, 0.0);
                const NullFactor       nf  = nullFactor(predicate, relationNames);
                return {clamp01(nf.value / ndv.value),
                        combine(ndv.confidence, nf.known ? EstimateConfidence::FromStatistics
                                                         : EstimateConfidence::PartiallyDefaulted),
                        "bare boolean column " + columnLabel(predicate) + ": 1/NDV = 1/" +
                            plain(ndv.value) +
                            (nf.known ? ", scaled by (1 - nullFraction)" : "")};
            }
            break;

        case BoundExprKind::BinaryOp:
            if (predicate.binaryOp == BinaryOperator::And) {
                const SelectivityEstimate l = estimate(*predicate.left, relationNames);
                const SelectivityEstimate r = estimate(*predicate.right, relationNames);
                // Independence assumption, stated in the header.
                return {clamp01(l.fraction * r.fraction), combine(l.confidence, r.confidence),
                        "AND: " + frac(l.fraction) + " x " + frac(r.fraction) + " = " +
                            frac(l.fraction * r.fraction) + " (assumes independence)"};
            }
            if (predicate.binaryOp == BinaryOperator::Or) {
                const SelectivityEstimate l = estimate(*predicate.left, relationNames);
                const SelectivityEstimate r = estimate(*predicate.right, relationNames);
                // P(A or B) = P(A) + P(B) - P(A and B), with P(A and B) taken as
                // the product. Subtracting the overlap is what keeps the result
                // inside [0, 1]; adding alone would let two 0.6 predicates sum to
                // 1.2 and claim a filter emits more rows than it reads.
                const double both = l.fraction * r.fraction;
                const double sel  = l.fraction + r.fraction - both;
                return {clamp01(sel), combine(l.confidence, r.confidence),
                        "OR: " + frac(l.fraction) + " + " + frac(r.fraction) + " - " +
                            frac(both) + " = " + frac(clamp01(sel))};
            }
            if (isComparison(predicate.binaryOp)) return comparison(predicate, relationNames);
            break;

        case BoundExprKind::UnaryOp:
            if (predicate.unaryOp == UnaryOperator::Not && predicate.left) {
                const SelectivityEstimate inner = estimate(*predicate.left, relationNames);
                return {clamp01(1.0 - inner.fraction), inner.confidence,
                        "NOT: 1 - " + frac(inner.fraction) + " = " +
                            frac(clamp01(1.0 - inner.fraction))};
            }
            break;

        case BoundExprKind::FunctionCall:
        case BoundExprKind::Aggregate:
            break;
    }

    return {config_.defaultUnknownSelectivity, EstimateConfidence::Defaulted,
            "predicate shape not modelled; using the default selectivity " +
                frac(config_.defaultUnknownSelectivity)};
}

SelectivityEstimate SelectivityEstimator::estimateConjunction(
    const std::vector<const BoundExpression*>& conjuncts,
    const RelationNames& relationNames) const {
    SelectivityEstimate out;
    out.fraction   = 1.0;
    out.confidence = EstimateConfidence::FromStatistics;
    std::ostringstream why;
    for (size_t i = 0; i < conjuncts.size(); ++i) {
        const SelectivityEstimate one = estimate(*conjuncts[i], relationNames);
        out.fraction *= one.fraction;
        out.confidence = combine(out.confidence, one.confidence);
        if (i) why << " x ";
        why << frac(one.fraction);
    }
    if (conjuncts.empty()) {
        out.explanation = "no predicate: every row passes";
    } else if (conjuncts.size() == 1) {
        out.explanation = estimate(*conjuncts[0], relationNames).explanation;
    } else {
        why << " = " << frac(out.fraction) << " (assumes independence)";
        out.explanation = why.str();
    }
    out.fraction = clamp01(out.fraction);
    return out;
}

// ------------------------------------------------------------- comparisons ---

SelectivityEstimate SelectivityEstimator::comparison(const BoundExpression& e,
                                                     const RelationNames& relationNames) const {
    const BoundExpression* lhs = e.left.get();
    const BoundExpression* rhs = e.right.get();
    if (!lhs || !rhs) {
        return {config_.defaultUnknownSelectivity, EstimateConfidence::Defaulted,
                "malformed comparison; using the default selectivity"};
    }

    BinaryOperator op = e.binaryOp;

    // Normalize so a ColumnRef is on the left where possible.
    if (rhs->kind == BoundExprKind::ColumnRef && lhs->kind != BoundExprKind::ColumnRef) {
        std::swap(lhs, rhs);
        op = mirror(op);
    }

    if (lhs->kind == BoundExprKind::ColumnRef && rhs->kind == BoundExprKind::ColumnRef) {
        return columnToColumn(*lhs, *rhs, relationNames);
    }

    if (lhs->kind == BoundExprKind::ColumnRef && rhs->kind == BoundExprKind::Literal) {
        if (op == BinaryOperator::Equal) return equality(*lhs, *rhs, false, relationNames);
        if (op == BinaryOperator::NotEqual) return equality(*lhs, *rhs, true, relationNames);
        return range(*lhs, *rhs, op, relationNames);
    }

    return {config_.defaultUnknownSelectivity, EstimateConfidence::Defaulted,
            "comparison is not column-to-literal or column-to-column; using the default "
            "selectivity " +
                frac(config_.defaultUnknownSelectivity)};
}

SelectivityEstimate SelectivityEstimator::equality(const BoundExpression& column,
                                                   const BoundExpression& literal, bool negated,
                                                   const RelationNames& relationNames) const {
    // `col = NULL` is never true in SQL — that is what IS NULL exists for.
    if (literal.literalKind == LiteralKind::Null) {
        return {negated ? 0.0 : 0.0, EstimateConfidence::FromStatistics,
                "comparison with NULL is never true (SQL three-valued logic), so no rows pass"};
    }

    const ColumnStatistics* c  = columnStats(column, relationNames);
    const NullFactor        nf = nullFactor(column, relationNames);

    double             base;
    EstimateConfidence confidence;
    std::string        why;

    if (c && c->distinctValues.has_value() && *c->distinctValues > 0.0) {
        const double ndv = *c->distinctValues;
        base       = 1.0 / ndv;
        confidence = EstimateConfidence::FromStatistics;
        why        = "1/NDV(" + columnLabel(column) + ") = 1/" + plain(ndv) + " = " + frac(base);
    } else {
        base       = config_.defaultEqualitySelectivity;
        confidence = EstimateConfidence::Defaulted;
        why = "no NDV for " + columnLabel(column) + "; using the default equality selectivity " +
              frac(base);
    }

    // A literal outside the known range can never match. Worth checking: it is
    // the one case where uniformity is not an assumption but a certainty.
    if (c && c->hasRange()) {
        if (const std::optional<double> v = literalAsNumber(literal)) {
            if (*v < *c->minimumValue || *v > *c->maximumValue) {
                const double sel = negated ? 1.0 * nf.value : 0.0;
                return {clamp01(sel), confidence,
                        plain(*v) + " lies outside the known range [" +
                            plain(*c->minimumValue) + ", " + plain(*c->maximumValue) +
                            "] of " + columnLabel(column) + ", so " +
                            (negated ? "every non-NULL row passes" : "no rows match")};
            }
        }
    }

    double sel = negated ? (1.0 - base) : base;
    sel *= nf.value;
    if (nf.known) {
        why += ", scaled by (1 - nullFraction) = " + frac(nf.value);
        if (confidence == EstimateConfidence::Defaulted) {
            confidence = EstimateConfidence::PartiallyDefaulted;
        }
    }
    if (negated) why = "NOT(" + why + ")";
    return {clamp01(sel), confidence, why};
}

SelectivityEstimate SelectivityEstimator::range(const BoundExpression& column,
                                                const BoundExpression& literal,
                                                BinaryOperator op,
                                                const RelationNames& relationNames) const {
    const ColumnStatistics*        c = columnStats(column, relationNames);
    const std::optional<double>    v = literalAsNumber(literal);
    const NullFactor               nf = nullFactor(column, relationNames);

    if (!c || !c->hasRange() || !v.has_value()) {
        double sel = config_.defaultRangeSelectivity * nf.value;
        return {clamp01(sel),
                nf.known ? EstimateConfidence::PartiallyDefaulted : EstimateConfidence::Defaulted,
                "no numeric min/max for " + columnLabel(column) +
                    "; using the default range selectivity " +
                    frac(config_.defaultRangeSelectivity)};
    }

    const double lo    = *c->minimumValue;
    const double hi    = *c->maximumValue;
    const double width = hi - lo;

    // A degenerate range: every value is the same, so a range comparison is a
    // yes/no question rather than an interpolation. Dividing by zero here is the
    // obvious bug this branch exists to prevent.
    if (width <= 0.0) {
        bool passes = false;
        switch (op) {
            case BinaryOperator::Less:         passes = lo < *v;  break;
            case BinaryOperator::LessEqual:    passes = lo <= *v; break;
            case BinaryOperator::Greater:      passes = lo > *v;  break;
            case BinaryOperator::GreaterEqual: passes = lo >= *v; break;
            default:                           passes = false;    break;
        }
        return {passes ? clamp01(nf.value) : 0.0, EstimateConfidence::FromStatistics,
                columnLabel(column) + " has a single known value " + plain(lo) + ", so the "
                "comparison is " + (passes ? "always" : "never") + " true"};
    }

    // Uniform interpolation over [lo, hi].
    double fractionBelow;   // fraction of the range strictly below v
    switch (op) {
        case BinaryOperator::Less:
        case BinaryOperator::LessEqual:
            fractionBelow = (*v - lo) / width;
            break;
        case BinaryOperator::Greater:
        case BinaryOperator::GreaterEqual:
            fractionBelow = (hi - *v) / width;
            break;
        default:
            fractionBelow = config_.defaultRangeSelectivity;
            break;
    }
    double sel = clamp01(fractionBelow);

    // `<=` and `>=` additionally admit the boundary value itself. One NDV-worth
    // of rows, which matters when the range is narrow relative to the column's
    // distinct count.
    if (op == BinaryOperator::LessEqual || op == BinaryOperator::GreaterEqual) {
        const double ndv = (c->distinctValues.has_value() && *c->distinctValues > 0.0)
                               ? *c->distinctValues
                               : 0.0;
        if (ndv > 0.0) sel = clamp01(sel + 1.0 / ndv);
    }

    sel *= nf.value;
    std::ostringstream why;
    why << columnLabel(column) << " " << symbolOf(op) << " " << plain(*v)
        << ": uniform interpolation over [" << plain(lo) << ", " << plain(hi) << "] gives "
        << frac(clamp01(fractionBelow));
    if (op == BinaryOperator::LessEqual || op == BinaryOperator::GreaterEqual) {
        why << " plus one NDV step for the boundary";
    }
    if (nf.known) why << ", scaled by (1 - nullFraction) = " << frac(nf.value);

    return {clamp01(sel), EstimateConfidence::FromStatistics, why.str()};
}

SelectivityEstimate SelectivityEstimator::columnToColumn(
    const BoundExpression& left, const BoundExpression& right,
    const RelationNames& relationNames) const {
    // col = col within a single relation, or a join predicate seen in filter
    // position. The standard simplified estimate is 1 / max(NDV_left, NDV_right):
    // each value of the less-diverse column matches roughly one value of the more
    // diverse one. Taking the max (not the min) is what keeps the estimate from
    // exploding — using the min would claim more matches than either column can
    // support.
    const ColumnStatistics* lc = columnStats(left, relationNames);
    const ColumnStatistics* rc = columnStats(right, relationNames);

    const bool haveLeft  = lc && lc->distinctValues.has_value() && *lc->distinctValues > 0.0;
    const bool haveRight = rc && rc->distinctValues.has_value() && *rc->distinctValues > 0.0;

    if (!haveLeft && !haveRight) {
        return {config_.defaultEqualitySelectivity, EstimateConfidence::Defaulted,
                "no NDV for either of " + columnLabel(left) + " and " + columnLabel(right) +
                    "; using the default equality selectivity " +
                    frac(config_.defaultEqualitySelectivity)};
    }

    const double ndv = std::max(haveLeft ? *lc->distinctValues : 0.0,
                                haveRight ? *rc->distinctValues : 0.0);
    const double sel = 1.0 / std::max(1.0, ndv);
    return {clamp01(sel),
            (haveLeft && haveRight) ? EstimateConfidence::FromStatistics
                                    : EstimateConfidence::PartiallyDefaulted,
            "1/max(NDV(" + columnLabel(left) + "), NDV(" + columnLabel(right) + ")) = 1/" +
                plain(ndv) + " = " + frac(sel)};
}

}  // namespace qpe
