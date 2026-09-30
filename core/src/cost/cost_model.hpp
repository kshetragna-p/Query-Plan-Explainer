#pragma once
#include <optional>
#include <string>
#include <vector>

#include "estimate.hpp"

namespace qpe {

/// Every tunable constant in the cost model, in one struct.
///
/// Nothing in `cost_model.cpp` contains a bare numeric literal. That is not
/// tidiness for its own sake: the only way to find out whether a cost model is
/// *sensitive* to a constant is to change the constant and re-plan, and that is
/// impossible if `0.0025` is scattered across eleven functions. It also makes the
/// model's shape auditable — you can read this struct and know exactly what the
/// model charges for.
///
/// ### Units
///
/// **Cost units.** Not milliseconds, not I/O operations, not cycles. They exist
/// only to order plans relative to one another. The *ratios* between these
/// constants are the model; their absolute scale is meaningless.
///
/// The relative scale is borrowed in spirit from PostgreSQL's planner (a page
/// read costs far more than a tuple's CPU work, which costs more than evaluating
/// one operator) because that ordering is what makes the model produce sensible
/// plans. The numbers themselves are ours and reproduce nothing.
struct CostModelConfig {
    // --- sequential scan ---
    /// Cost of reading one page from storage. The dominant term for a large
    /// table, and the reason a scan is not free.
    double seqScanCostPerPage = 1.0;
    /// CPU cost of handing one tuple to the operator above.
    double seqScanCostPerRow = 0.01;
    /// Used to derive a page count when statistics supply only a row count.
    double rowsPerPage = 100.0;

    // --- per-tuple CPU ---
    /// Cost of evaluating one predicate conjunct against one row.
    double predicateCostPerRow = 0.0025;
    /// Cost of forming one output tuple in a projection.
    double projectionCostPerRow = 0.0025;
    /// Cost of forming one output tuple in a join.
    double outputCostPerRow = 0.005;

    // --- joins ---
    /// Cost of inserting one row into the hash table.
    double hashBuildCostPerRow = 0.025;
    /// Cost of probing the hash table once.
    double hashProbeCostPerRow = 0.01;
    /// Cost of one nested-loop comparison. Charged `outerRows x innerRows` times,
    /// which is what makes a nested loop join over two large inputs enormous.
    double nestedLoopComparisonCost = 0.0025;

    // --- sort / aggregate ---
    /// Multiplier on `n log2 n` comparisons.
    double sortCostFactor = 0.01;
    /// Cost of feeding one row into an aggregate.
    double aggregateCostPerRow = 0.01;
    /// Cost of emitting one aggregate group.
    double aggregateCostPerGroup = 0.01;
};

/// Per-operator cost formulas.
///
/// Takes row counts as *inputs* and knows nothing about statistics, predicates or
/// plans — it is pure arithmetic over `(rows, config)`. That is what makes the
/// spec's requirement ("keep the cost model independent from the optimizer rules,
/// keep statistics independent from the cost formulas") structurally true rather
/// than merely intended: this class cannot reach a statistics catalog even if a
/// future change wanted it to.
///
/// Every method returns a `CostEstimate` with both a startup and a total cost,
/// and a list of named components for the breakdown display.
class CostModel {
public:
    explicit CostModel(CostModelConfig config = {}) : config_(std::move(config)) {}

    const CostModelConfig& config() const { return config_; }

    /// What a cost call returns: the cost plus its derivation.
    struct Costed {
        CostEstimate               cost;
        std::vector<CostComponent> components;
    };

    /// `pages` may be absent, in which case it is derived from `rows`.
    ///
    /// ```
    /// scanCost = pages x seqScanCostPerPage + rows x seqScanCostPerRow
    /// ```
    ///
    /// Two terms because a scan does two things: it reads pages (I/O) and it
    /// hands up tuples (CPU). Collapsing them into one per-row constant would
    /// make a narrow table and a wide table with the same row count cost the
    /// same, which is exactly the distinction a page count carries.
    ///
    /// Startup is zero: a sequential scan can emit its first row immediately.
    Costed seqScan(double rows, std::optional<double> pages) const;

    /// ```
    /// total   = childTotal + childRows x predicateCostPerRow x conjunctCount
    /// startup = childStartup
    /// ```
    /// Charged over the rows that arrive, not the rows that leave — a filter
    /// evaluates its predicate on everything it reads.
    Costed filter(const CostEstimate& child, double childRows, int conjunctCount) const;

    /// ```
    /// total = childTotal + outputRows x projectionCostPerRow
    /// ```
    Costed project(const CostEstimate& child, double outputRows) const;

    /// Nested loop join.
    ///
    /// ```
    /// total = outerTotal
    ///       + outerRows x innerTotal              <- the inner side is re-read per outer row
    ///       + outerRows x innerRows x nestedLoopComparisonCost
    ///       + outputRows x outputCostPerRow
    /// ```
    ///
    /// The `outerRows x innerTotal` term is the honest part, and the one people
    /// leave out. A nested loop join does not read its inner input once; it reads
    /// it again for every outer row. That single term is why a nested loop join
    /// is catastrophic for two large inputs and perfectly good when the outer
    /// side is one row.
    ///
    /// Startup is the outer's startup: rows can flow as soon as both sides can
    /// produce their first row.
    Costed nestedLoopJoin(const CostEstimate& outer, double outerRows,
                          const CostEstimate& inner, double innerRows,
                          double outputRows) const;

    /// Hash join, building on `build` and probing with `probe`.
    ///
    /// ```
    /// startup = buildTotal + probeStartup + buildRows x hashBuildCostPerRow
    /// total   = startup + probeTotal + probeRows x hashProbeCostPerRow
    ///                   + outputRows x outputCostPerRow
    /// ```
    ///
    /// The build side is consumed *entirely* before the first output row exists,
    /// so its cost is startup cost. That is the property that lets a nested loop
    /// join win under a LIMIT, and it is why startup and total are tracked
    /// separately rather than collapsed into one number.
    Costed hashJoin(const CostEstimate& build, double buildRows, const CostEstimate& probe,
                    double probeRows, double outputRows) const;

    /// ```
    /// total = childTotal + n x log2(n) x sortCostFactor
    /// ```
    /// with the comparison term zero for n <= 1 (`log2(1) = 0`, and n = 0 would
    /// otherwise evaluate `log2(0) = -inf`).
    ///
    /// A sort is **blocking**: startup equals total, because no row can be emitted
    /// until the last row has been read.
    Costed sort(const CostEstimate& child, double rows) const;

    /// ```
    /// total = childTotal + childRows x aggregateCostPerRow
    ///                    + groups x aggregateCostPerGroup
    /// ```
    /// Also blocking, for the same reason as sort: with GROUP BY, no group is
    /// complete until the input is exhausted.
    Costed aggregate(const CostEstimate& child, double childRows, double groups) const;

    /// LIMIT.
    ///
    /// ```
    /// total = childStartup + (childTotal - childStartup) x (outputRows / childRows)
    /// ```
    ///
    /// This is the interesting one. A LIMIT does **not** mean its child only costs
    /// what producing `n` rows costs — the spec is explicit about not making that
    /// mistake. What it does mean is that a *pipelined* child can stop early, so
    /// the fraction of the child's post-startup work that gets paid is the
    /// fraction of rows actually consumed. A *blocking* child has
    /// `startup == total`, so the formula correctly charges the whole thing:
    /// `LIMIT 10` over a sort of a million rows still sorts a million rows.
    ///
    /// The limitation this does not model: a real executor may abandon a scan
    /// mid-page, and an index scan under a LIMIT can be dramatically cheaper than
    /// this linear interpolation suggests. We have no index operators, so that
    /// case does not arise here.
    Costed limit(const CostEstimate& child, double childRows, double outputRows) const;

private:
    CostModelConfig config_;
};

}  // namespace qpe
