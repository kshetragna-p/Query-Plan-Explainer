#pragma once
#include <string>

namespace qpe {

/// How much of an estimate rests on real statistics.
///
/// This is not decoration. An estimate of "35,000 rows" derived from a measured
/// row count and a measured NDV is a different object from "35,000 rows" derived
/// from two defaults that happen to multiply out the same way, and a user
/// reading a plan needs to be able to tell them apart. The enum is ordered by
/// decreasing trustworthiness so that combining two estimates is `std::max`.
enum class EstimateConfidence {
    FromStatistics = 0,      ///< every input came from the statistics catalog
    PartiallyDefaulted = 1,  ///< at least one input was missing, a default was used
    Defaulted = 2,           ///< no usable statistics; the number is a convention
};

const char* toString(EstimateConfidence c);

/// Combine the confidence of several inputs: the result is only as trustworthy
/// as its least trustworthy input.
inline EstimateConfidence combine(EstimateConfidence a, EstimateConfidence b) {
    return (a > b) ? a : b;
}

/// An estimated row count, with its provenance.
struct CardinalityEstimate {
    double             rows       = 0.0;
    EstimateConfidence confidence = EstimateConfidence::Defaulted;

    /// One line saying where the number came from, e.g.
    /// `100000 rows x 0.0136 selectivity`. Assembled as the estimate is built so
    /// the UI can show a derivation instead of a bare figure.
    std::string derivation;

    CardinalityEstimate() = default;
    CardinalityEstimate(double r, EstimateConfidence c, std::string d = {})
        : rows(r), confidence(c), derivation(std::move(d)) {}
};

/// An estimated cost, in **cost units**.
///
/// The units are internal to this model and correspond to nothing in the
/// physical world: not milliseconds, not I/O operations, not CPU cycles. They
/// exist only so two plans can be compared with each other. Comparing them with
/// another system's cost numbers (PostgreSQL's, say) is meaningless, and
/// Milestone 7 will compare *plan shapes and actual row counts*, never these
/// figures against PostgreSQL's.
///
/// `startup` is the cost paid before the first row can be emitted; `total` is
/// the cost of producing every row. The split is what makes LIMIT modellable:
/// a pipelined operator has `startup << total` and can stop early, while a
/// blocking one (sort, hash aggregate) has `startup == total` and cannot.
struct CostEstimate {
    double startup = 0.0;
    double total   = 0.0;

    CostEstimate() = default;
    CostEstimate(double s, double t) : startup(s), total(t) {}
};

/// One named contributor to an operator's cost, for the breakdown display.
struct CostComponent {
    std::string label;
    double      value = 0.0;
    /// How this number was arrived at, e.g. `1000000 rows x 0.025 per row`.
    std::string formula;
};

}  // namespace qpe
