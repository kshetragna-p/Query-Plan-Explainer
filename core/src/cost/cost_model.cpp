#include "cost_model.hpp"

#include <algorithm>
#include <cmath>
#include <sstream>

namespace qpe {

namespace {

std::string plain(double v) {
    std::ostringstream s;
    if (v == std::floor(v) && std::abs(v) < 1e15) {
        s << static_cast<long long>(v);
    } else {
        s.setf(std::ios::fixed);
        s.precision(4);
        s << v;
        std::string out = s.str();
        while (out.size() > 1 && out.back() == '0') out.pop_back();
        if (!out.empty() && out.back() == '.') out.pop_back();
        return out;
    }
    return s.str();
}

CostComponent comp(std::string label, double value, std::string formula) {
    CostComponent c;
    c.label   = std::move(label);
    c.value   = value;
    c.formula = std::move(formula);
    return c;
}

}  // namespace

CostModel::Costed CostModel::seqScan(double rows, std::optional<double> pages) const {
    const double effectivePages =
        pages.has_value() ? *pages : std::ceil(std::max(1.0, rows) / config_.rowsPerPage);

    const double io  = effectivePages * config_.seqScanCostPerPage;
    const double cpu = rows * config_.seqScanCostPerRow;

    Costed out;
    // A sequential scan is pipelined: the first row is available after the first
    // page, so startup is effectively zero at this model's resolution.
    out.cost = CostEstimate(0.0, io + cpu);
    out.components.push_back(comp(
        "page I/O", io,
        plain(effectivePages) + " pages x " + plain(config_.seqScanCostPerPage) + " per page" +
            (pages.has_value() ? "" : "  (pages derived from rows / " +
                                          plain(config_.rowsPerPage) + " per page)")));
    out.components.push_back(comp("tuple CPU", cpu,
                                  plain(rows) + " rows x " +
                                      plain(config_.seqScanCostPerRow) + " per row"));
    return out;
}

CostModel::Costed CostModel::filter(const CostEstimate& child, double childRows,
                                    int conjunctCount) const {
    const int    n    = std::max(1, conjunctCount);
    const double eval = childRows * config_.predicateCostPerRow * static_cast<double>(n);

    Costed out;
    out.cost = CostEstimate(child.startup, child.total + eval);
    out.components.push_back(comp("child", child.total, "cost of the input"));
    out.components.push_back(
        comp("predicate evaluation", eval,
             plain(childRows) + " input rows x " + std::to_string(n) + " conjunct" +
                 (n == 1 ? "" : "s") + " x " + plain(config_.predicateCostPerRow) + " per row"));
    return out;
}

CostModel::Costed CostModel::project(const CostEstimate& child, double outputRows) const {
    const double build = outputRows * config_.projectionCostPerRow;

    Costed out;
    out.cost = CostEstimate(child.startup, child.total + build);
    out.components.push_back(comp("child", child.total, "cost of the input"));
    out.components.push_back(comp("tuple construction", build,
                                  plain(outputRows) + " rows x " +
                                      plain(config_.projectionCostPerRow) + " per row"));
    return out;
}

CostModel::Costed CostModel::nestedLoopJoin(const CostEstimate& outer, double outerRows,
                                            const CostEstimate& inner, double innerRows,
                                            double outputRows) const {
    // The inner input is re-read once per outer row. This term is the whole
    // character of the operator.
    const double rescan      = outerRows * inner.total;
    const double comparisons = outerRows * innerRows * config_.nestedLoopComparisonCost;
    const double output      = outputRows * config_.outputCostPerRow;

    Costed out;
    out.cost = CostEstimate(outer.startup + inner.startup,
                            outer.total + rescan + comparisons + output);
    out.components.push_back(comp("outer input", outer.total, "cost of the outer side, read once"));
    out.components.push_back(comp("inner rescans", rescan,
                                  plain(outerRows) + " outer rows x " + plain(inner.total) +
                                      " to re-read the inner side each time"));
    out.components.push_back(comp("comparisons", comparisons,
                                  plain(outerRows) + " x " + plain(innerRows) + " x " +
                                      plain(config_.nestedLoopComparisonCost) +
                                      " per comparison"));
    out.components.push_back(comp("output tuples", output,
                                  plain(outputRows) + " rows x " +
                                      plain(config_.outputCostPerRow) + " per row"));
    return out;
}

CostModel::Costed CostModel::hashJoin(const CostEstimate& build, double buildRows,
                                      const CostEstimate& probe, double probeRows,
                                      double outputRows) const {
    const double buildHash = buildRows * config_.hashBuildCostPerRow;
    const double probeHash = probeRows * config_.hashProbeCostPerRow;
    const double output    = outputRows * config_.outputCostPerRow;

    // The build side must be consumed in full before the first output row exists,
    // so all of it is startup cost.
    const double startup = build.total + buildHash + probe.startup;

    Costed out;
    out.cost = CostEstimate(startup, startup + probe.total + probeHash + output);
    out.components.push_back(comp("build input", build.total,
                                  "cost of the build side, read once (startup)"));
    out.components.push_back(comp("hash build", buildHash,
                                  plain(buildRows) + " rows x " +
                                      plain(config_.hashBuildCostPerRow) +
                                      " per row inserted (startup)"));
    out.components.push_back(comp("probe input", probe.total, "cost of the probe side"));
    out.components.push_back(comp("hash probes", probeHash,
                                  plain(probeRows) + " rows x " +
                                      plain(config_.hashProbeCostPerRow) + " per probe"));
    out.components.push_back(comp("output tuples", output,
                                  plain(outputRows) + " rows x " +
                                      plain(config_.outputCostPerRow) + " per row"));
    return out;
}

CostModel::Costed CostModel::sort(const CostEstimate& child, double rows) const {
    // n log2 n comparisons, with the degenerate cases handled explicitly:
    // log2(1) = 0 is correct, log2(0) = -inf is not.
    double comparisons = 0.0;
    if (rows > 1.0) comparisons = rows * std::log2(rows) * config_.sortCostFactor;

    const double total = child.total + comparisons;

    Costed out;
    // Blocking: nothing can be emitted before the input is exhausted and sorted.
    out.cost = CostEstimate(total, total);
    out.components.push_back(comp("child", child.total, "cost of the input"));
    out.components.push_back(
        comp("comparisons", comparisons,
             rows > 1.0 ? plain(rows) + " x log2(" + plain(rows) + ") x " +
                              plain(config_.sortCostFactor)
                        : plain(rows) + " row needs no comparisons"));
    out.components.push_back(comp("(blocking)", 0.0,
                                  "startup equals total: a sort must read every row before "
                                  "emitting the first"));
    return out;
}

CostModel::Costed CostModel::aggregate(const CostEstimate& child, double childRows,
                                       double groups) const {
    const double feed  = childRows * config_.aggregateCostPerRow;
    const double emit  = groups * config_.aggregateCostPerGroup;
    const double total = child.total + feed + emit;

    Costed out;
    // Blocking, for the same reason as sort.
    out.cost = CostEstimate(total, total);
    out.components.push_back(comp("child", child.total, "cost of the input"));
    out.components.push_back(comp("aggregation", feed,
                                  plain(childRows) + " rows x " +
                                      plain(config_.aggregateCostPerRow) + " per row"));
    out.components.push_back(comp("group output", emit,
                                  plain(groups) + " groups x " +
                                      plain(config_.aggregateCostPerGroup) + " per group"));
    out.components.push_back(comp("(blocking)", 0.0,
                                  "startup equals total: no group is complete until the input "
                                  "is exhausted"));
    return out;
}

CostModel::Costed CostModel::limit(const CostEstimate& child, double childRows,
                                   double outputRows) const {
    const double fraction =
        (childRows > 0.0) ? std::min(1.0, std::max(0.0, outputRows / childRows)) : 1.0;
    // Only the part of the child's cost that is NOT startup can be avoided by
    // stopping early. For a blocking child (startup == total) this charges the
    // whole thing, which is the correct answer.
    const double total = child.startup + (child.total - child.startup) * fraction;

    Costed out;
    out.cost = CostEstimate(child.startup, total);
    out.components.push_back(comp("child startup (unavoidable)", child.startup,
                                  "work the child must finish before emitting any row"));
    out.components.push_back(
        comp("child work actually consumed", (child.total - child.startup) * fraction,
             plain(child.total - child.startup) + " remaining child cost x " +
                 plain(outputRows) + "/" + plain(childRows) + " rows consumed"));
    return out;
}

}  // namespace qpe
