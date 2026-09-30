// Cost model: each formula in isolation, with hand-computed expectations, plus the
// structural properties the model must have for plan selection to mean anything.
//
// The cost model takes row counts as inputs and knows nothing about statistics or
// predicates, so every test here is pure arithmetic — which is exactly the point of
// having split it out.

#include <gtest/gtest.h>

#include <cmath>

#include "cost/cost_model.hpp"

using namespace qpe;

namespace {

constexpr double kEps = 1e-6;

/// A config with round numbers, so expectations read as arithmetic rather than as
/// opaque decimals. The default config is exercised separately.
CostModelConfig roundConfig() {
    CostModelConfig c;
    c.seqScanCostPerPage        = 1.0;
    c.seqScanCostPerRow         = 0.01;
    c.rowsPerPage               = 100.0;
    c.predicateCostPerRow       = 0.01;
    c.projectionCostPerRow      = 0.01;
    c.outputCostPerRow          = 0.01;
    c.hashBuildCostPerRow       = 0.1;
    c.hashProbeCostPerRow       = 0.01;
    c.nestedLoopComparisonCost  = 0.001;
    c.sortCostFactor            = 0.01;
    c.aggregateCostPerRow       = 0.01;
    c.aggregateCostPerGroup     = 0.01;
    return c;
}

double componentValue(const CostModel::Costed& c, const std::string& label) {
    for (const auto& comp : c.components) {
        if (comp.label == label) return comp.value;
    }
    ADD_FAILURE() << "no cost component labelled '" << label << "'";
    return 0.0;
}

}  // namespace

// ------------------------------------------------------------------- scan ----

TEST(CostModel, SeqScanChargesPagesAndRowsSeparately) {
    CostModel m(roundConfig());
    // 1,000 pages x 1.0 + 100,000 rows x 0.01 = 1000 + 1000 = 2000
    const CostModel::Costed c = m.seqScan(100000.0, 1000.0);
    EXPECT_NEAR(c.cost.total, 2000.0, kEps);
    EXPECT_NEAR(componentValue(c, "page I/O"), 1000.0, kEps);
    EXPECT_NEAR(componentValue(c, "tuple CPU"), 1000.0, kEps);
}

TEST(CostModel, SeqScanIsPipelinedSoStartupIsZero) {
    CostModel m(roundConfig());
    EXPECT_NEAR(m.seqScan(100000.0, 1000.0).cost.startup, 0.0, kEps);
}

TEST(CostModel, SeqScanDerivesPagesFromRowsWhenPageCountIsUnknown) {
    CostModel m(roundConfig());
    // ceil(5000 / 100) = 50 pages, so 50 x 1.0 + 5000 x 0.01 = 50 + 50 = 100
    const CostModel::Costed c = m.seqScan(5000.0, std::nullopt);
    EXPECT_NEAR(c.cost.total, 100.0, kEps);
    EXPECT_NE(componentValue(c, "page I/O"), 0.0);
    // The derivation must say it derived the figure, so a reader is not misled
    // into thinking the page count was supplied.
    bool saidSo = false;
    for (const auto& comp : c.components) {
        if (comp.formula.find("derived from rows") != std::string::npos) saidSo = true;
    }
    EXPECT_TRUE(saidSo);
}

TEST(CostModel, SeqScanOfAnEmptyTableStillChargesAtLeastOnePage) {
    CostModel m(roundConfig());
    // Even an empty table costs an I/O to discover it is empty.
    EXPECT_GT(m.seqScan(0.0, std::nullopt).cost.total, 0.0);
}

TEST(CostModel, WiderTablesWithTheSameRowCountCostMore) {
    CostModel m(roundConfig());
    // The reason page count is a separate term: two tables with equal row counts
    // and different widths must not cost the same.
    const double narrow = m.seqScan(100000.0, 500.0).cost.total;
    const double wide   = m.seqScan(100000.0, 5000.0).cost.total;
    EXPECT_GT(wide, narrow);
}

// ----------------------------------------------------------------- filter ----

TEST(CostModel, FilterChargesOverTheRowsItReadsNotTheRowsItEmits) {
    CostModel m(roundConfig());
    const CostEstimate child(0.0, 100.0);
    // 1,000 input rows x 1 conjunct x 0.01 = 10, on top of the child's 100.
    const CostModel::Costed c = m.filter(child, 1000.0, 1);
    EXPECT_NEAR(c.cost.total, 110.0, kEps);
    EXPECT_NEAR(componentValue(c, "child"), 100.0, kEps);
    EXPECT_NEAR(componentValue(c, "predicate evaluation"), 10.0, kEps);
}

TEST(CostModel, MoreConjunctsCostMore) {
    CostModel m(roundConfig());
    const CostEstimate child(0.0, 100.0);
    EXPECT_NEAR(m.filter(child, 1000.0, 3).cost.total, 100.0 + 30.0, kEps);
    EXPECT_GT(m.filter(child, 1000.0, 3).cost.total, m.filter(child, 1000.0, 1).cost.total);
}

TEST(CostModel, FilterPreservesChildStartupBecauseItIsPipelined) {
    CostModel m(roundConfig());
    const CostEstimate child(40.0, 100.0);
    EXPECT_NEAR(m.filter(child, 1000.0, 1).cost.startup, 40.0, kEps);
}

TEST(CostModel, ZeroConjunctsIsTreatedAsOne) {
    // A filter always evaluates something; charging nothing would make a filter
    // free and let the planner insert them without cost.
    CostModel m(roundConfig());
    const CostEstimate child(0.0, 0.0);
    EXPECT_NEAR(m.filter(child, 1000.0, 0).cost.total, m.filter(child, 1000.0, 1).cost.total,
                kEps);
}

// ------------------------------------------------------------- projection ----

TEST(CostModel, ProjectionChargesPerOutputRow) {
    CostModel m(roundConfig());
    const CostEstimate child(0.0, 100.0);
    EXPECT_NEAR(m.project(child, 1000.0).cost.total, 100.0 + 10.0, kEps);
}

// ------------------------------------------------- nested loop vs hash join ---

TEST(CostModel, NestedLoopRescansTheInnerInputOncePerOuterRow) {
    CostModel m(roundConfig());
    const CostEstimate outer(0.0, 50.0);
    const CostEstimate inner(0.0, 20.0);
    // 50 + 100 outer rows x 20 inner cost + 100 x 500 x 0.001 + 100 x 0.01
    //   = 50 + 2000 + 50 + 1 = 2101
    const CostModel::Costed c = m.nestedLoopJoin(outer, 100.0, inner, 500.0, 100.0);
    EXPECT_NEAR(c.cost.total, 2101.0, kEps);
    EXPECT_NEAR(componentValue(c, "inner rescans"), 2000.0, kEps);
    EXPECT_NEAR(componentValue(c, "comparisons"), 50.0, kEps);
}

TEST(CostModel, NestedLoopCostGrowsWithTheProductOfItsInputs) {
    CostModel m(roundConfig());
    const CostEstimate a(0.0, 10.0);
    const double small = m.nestedLoopJoin(a, 10.0, a, 10.0, 10.0).cost.total;
    const double big   = m.nestedLoopJoin(a, 1000.0, a, 1000.0, 1000.0).cost.total;
    EXPECT_GT(big, small * 100.0) << "the product term must dominate";
}

TEST(CostModel, HashJoinPutsTheBuildSideEntirelyInStartupCost) {
    CostModel m(roundConfig());
    const CostEstimate build(0.0, 30.0);
    const CostEstimate probe(0.0, 200.0);
    // startup = 30 + 100 x 0.1 = 40
    // total   = 40 + 200 + 1000 x 0.01 + 500 x 0.01 = 40 + 200 + 10 + 5 = 255
    const CostModel::Costed c = m.hashJoin(build, 100.0, probe, 1000.0, 500.0);
    EXPECT_NEAR(c.cost.startup, 40.0, kEps);
    EXPECT_NEAR(c.cost.total, 255.0, kEps);
    EXPECT_NEAR(componentValue(c, "hash build"), 10.0, kEps);
    EXPECT_NEAR(componentValue(c, "hash probes"), 10.0, kEps);
}

TEST(CostModel, HashJoinBeatsNestedLoopWhenBothInputsAreLarge) {
    CostModel m(roundConfig());
    const CostEstimate a(0.0, 1000.0);
    const CostEstimate b(0.0, 1000.0);
    const double hash = m.hashJoin(b, 100000.0, a, 100000.0, 100000.0).cost.total;
    const double nl   = m.nestedLoopJoin(a, 100000.0, b, 100000.0, 100000.0).cost.total;
    EXPECT_LT(hash, nl);
}

TEST(CostModel, NestedLoopBeatsHashJoinWhenTheOuterInputIsTiny) {
    // This is the crossover that makes operator selection a real decision rather
    // than a foregone conclusion. With a one-row outer side the nested loop reads
    // the inner input exactly once — the same as the hash join — but pays no
    // build cost.
    CostModel m(roundConfig());
    const CostEstimate tiny(0.0, 5.0);
    const CostEstimate large(0.0, 1000.0);
    const double nl   = m.nestedLoopJoin(tiny, 1.0, large, 500000.0, 10.0).cost.total;
    const double hash = m.hashJoin(tiny, 1.0, large, 500000.0, 10.0).cost.total;
    EXPECT_LT(nl, hash) << "nl=" << nl << " hash=" << hash;
}

TEST(CostModel, JoinOutputRowsAreCharged) {
    CostModel m(roundConfig());
    const CostEstimate a(0.0, 10.0);
    EXPECT_GT(m.hashJoin(a, 10.0, a, 10.0, 1000.0).cost.total,
              m.hashJoin(a, 10.0, a, 10.0, 10.0).cost.total);
}

// ------------------------------------------------------------------- sort ----

TEST(CostModel, SortChargesNLogN) {
    CostModel m(roundConfig());
    const CostEstimate child(0.0, 100.0);
    const double n = 1024.0;
    // 1024 x log2(1024) x 0.01 = 1024 x 10 x 0.01 = 102.4
    EXPECT_NEAR(m.sort(child, n).cost.total, 100.0 + 102.4, 1e-4);
}

TEST(CostModel, SortHandlesZeroAndOneRowWithoutInfinities) {
    // log2(0) is -inf and log2(1) is 0. The first would poison every cost above it.
    CostModel m(roundConfig());
    const CostEstimate child(0.0, 100.0);
    for (double n : {0.0, 1.0}) {
        const CostModel::Costed c = m.sort(child, n);
        EXPECT_TRUE(std::isfinite(c.cost.total)) << "n=" << n;
        EXPECT_NEAR(c.cost.total, 100.0, kEps) << "n=" << n << ": no comparisons needed";
    }
}

TEST(CostModel, SortIsBlockingSoStartupEqualsTotal) {
    // The property that makes LIMIT-over-sort cost the full sort.
    CostModel m(roundConfig());
    const CostEstimate child(0.0, 100.0);
    const CostModel::Costed c = m.sort(child, 1000.0);
    EXPECT_NEAR(c.cost.startup, c.cost.total, kEps);
}

TEST(CostModel, SortCostGrowsSuperlinearly) {
    CostModel m(roundConfig());
    const CostEstimate child(0.0, 0.0);
    const double small = m.sort(child, 1000.0).cost.total;
    const double big   = m.sort(child, 10000.0).cost.total;
    EXPECT_GT(big, small * 10.0) << "n log n must grow faster than n";
}

// -------------------------------------------------------------- aggregate ----

TEST(CostModel, AggregateChargesPerInputRowAndPerGroup) {
    CostModel m(roundConfig());
    const CostEstimate child(0.0, 100.0);
    // 100 + 10,000 x 0.01 + 50 x 0.01 = 100 + 100 + 0.5
    const CostModel::Costed c = m.aggregate(child, 10000.0, 50.0);
    EXPECT_NEAR(c.cost.total, 200.5, kEps);
    EXPECT_NEAR(componentValue(c, "aggregation"), 100.0, kEps);
    EXPECT_NEAR(componentValue(c, "group output"), 0.5, kEps);
}

TEST(CostModel, AggregateIsBlocking) {
    CostModel m(roundConfig());
    const CostEstimate child(0.0, 100.0);
    const CostModel::Costed c = m.aggregate(child, 10000.0, 50.0);
    EXPECT_NEAR(c.cost.startup, c.cost.total, kEps);
}

// ------------------------------------------------------------------ limit ----

TEST(CostModel, LimitOverAPipelinedChildPaysOnlyTheFractionConsumed) {
    CostModel m(roundConfig());
    const CostEstimate pipelined(0.0, 1000.0);   // startup 0: can stop early
    // 0 + (1000 - 0) x 10/1000 = 10
    EXPECT_NEAR(m.limit(pipelined, 1000.0, 10.0).cost.total, 10.0, kEps);
}

TEST(CostModel, LimitOverABlockingChildPaysTheWholeThing) {
    // The mistake this exists to prevent: `LIMIT 10` over a sort of a million rows
    // still sorts a million rows. A blocking child has startup == total, so the
    // interpolation correctly charges all of it.
    CostModel m(roundConfig());
    const CostEstimate blocking(1000.0, 1000.0);
    EXPECT_NEAR(m.limit(blocking, 1000000.0, 10.0).cost.total, 1000.0, kEps);
}

TEST(CostModel, LimitNeverCostsMoreThanItsChild) {
    CostModel m(roundConfig());
    const CostEstimate child(10.0, 1000.0);
    EXPECT_LE(m.limit(child, 1000.0, 10.0).cost.total, child.total);
    EXPECT_LE(m.limit(child, 1000.0, 5000.0).cost.total, child.total)
        << "a limit above the child's row count changes nothing";
}

TEST(CostModel, LimitWithZeroChildRowsDoesNotDivideByZero) {
    CostModel m(roundConfig());
    const CostEstimate child(0.0, 1000.0);
    const CostModel::Costed c = m.limit(child, 0.0, 10.0);
    EXPECT_TRUE(std::isfinite(c.cost.total));
}

TEST(CostModel, LimitOfMoreRowsThanTheChildHasChargesTheFullChild) {
    CostModel m(roundConfig());
    const CostEstimate child(0.0, 1000.0);
    EXPECT_NEAR(m.limit(child, 100.0, 1000.0).cost.total, 1000.0, kEps);
}

// -------------------------------------------------------- config / general ---

TEST(CostModel, EveryConstantIsReachableThroughTheConfig) {
    // Changing a constant must change the cost. If a formula ignored its config
    // value — a bare literal left in the code — one of these would not move.
    const double rows = 10000.0;
    const CostEstimate child(0.0, 100.0);

    auto tweak = [&](void (*set)(CostModelConfig&)) {
        CostModelConfig c = roundConfig();
        set(c);
        return CostModel(c);
    };

    EXPECT_NE(CostModel(roundConfig()).seqScan(rows, 100.0).cost.total,
              tweak([](CostModelConfig& c) { c.seqScanCostPerPage *= 2; })
                  .seqScan(rows, 100.0)
                  .cost.total);
    EXPECT_NE(CostModel(roundConfig()).seqScan(rows, 100.0).cost.total,
              tweak([](CostModelConfig& c) { c.seqScanCostPerRow *= 2; })
                  .seqScan(rows, 100.0)
                  .cost.total);
    EXPECT_NE(CostModel(roundConfig()).filter(child, rows, 1).cost.total,
              tweak([](CostModelConfig& c) { c.predicateCostPerRow *= 2; })
                  .filter(child, rows, 1)
                  .cost.total);
    EXPECT_NE(CostModel(roundConfig()).project(child, rows).cost.total,
              tweak([](CostModelConfig& c) { c.projectionCostPerRow *= 2; })
                  .project(child, rows)
                  .cost.total);
    EXPECT_NE(CostModel(roundConfig()).hashJoin(child, rows, child, rows, rows).cost.total,
              tweak([](CostModelConfig& c) { c.hashBuildCostPerRow *= 2; })
                  .hashJoin(child, rows, child, rows, rows)
                  .cost.total);
    EXPECT_NE(CostModel(roundConfig()).hashJoin(child, rows, child, rows, rows).cost.total,
              tweak([](CostModelConfig& c) { c.hashProbeCostPerRow *= 2; })
                  .hashJoin(child, rows, child, rows, rows)
                  .cost.total);
    EXPECT_NE(
        CostModel(roundConfig()).nestedLoopJoin(child, rows, child, rows, rows).cost.total,
        tweak([](CostModelConfig& c) { c.nestedLoopComparisonCost *= 2; })
            .nestedLoopJoin(child, rows, child, rows, rows)
            .cost.total);
    EXPECT_NE(CostModel(roundConfig()).sort(child, rows).cost.total,
              tweak([](CostModelConfig& c) { c.sortCostFactor *= 2; })
                  .sort(child, rows)
                  .cost.total);
    EXPECT_NE(CostModel(roundConfig()).aggregate(child, rows, 10.0).cost.total,
              tweak([](CostModelConfig& c) { c.aggregateCostPerRow *= 2; })
                  .aggregate(child, rows, 10.0)
                  .cost.total);
    EXPECT_NE(CostModel(roundConfig()).aggregate(child, rows, 10.0).cost.total,
              tweak([](CostModelConfig& c) { c.aggregateCostPerGroup *= 2; })
                  .aggregate(child, rows, 10.0)
                  .cost.total);
    EXPECT_NE(CostModel(roundConfig()).hashJoin(child, rows, child, rows, rows).cost.total,
              tweak([](CostModelConfig& c) { c.outputCostPerRow *= 2; })
                  .hashJoin(child, rows, child, rows, rows)
                  .cost.total);
    EXPECT_NE(CostModel(roundConfig()).seqScan(rows, std::nullopt).cost.total,
              tweak([](CostModelConfig& c) { c.rowsPerPage *= 2; })
                  .seqScan(rows, std::nullopt)
                  .cost.total);
}

TEST(CostModel, CostIsMonotonicInChildCostForEveryOperator) {
    // A cheaper input must never produce a more expensive parent, or the bottom-up
    // planner's greedy choice would be unsound.
    CostModel m(roundConfig());
    const CostEstimate cheap(0.0, 10.0);
    const CostEstimate dear(0.0, 1000.0);
    const double rows = 500.0;

    EXPECT_LT(m.filter(cheap, rows, 1).cost.total, m.filter(dear, rows, 1).cost.total);
    EXPECT_LT(m.project(cheap, rows).cost.total, m.project(dear, rows).cost.total);
    EXPECT_LT(m.sort(cheap, rows).cost.total, m.sort(dear, rows).cost.total);
    EXPECT_LT(m.aggregate(cheap, rows, 10.0).cost.total,
              m.aggregate(dear, rows, 10.0).cost.total);
    EXPECT_LT(m.hashJoin(cheap, rows, cheap, rows, rows).cost.total,
              m.hashJoin(dear, rows, dear, rows, rows).cost.total);
    EXPECT_LT(m.nestedLoopJoin(cheap, rows, cheap, rows, rows).cost.total,
              m.nestedLoopJoin(dear, rows, dear, rows, rows).cost.total);
}

TEST(CostModel, StartupNeverExceedsTotal) {
    CostModel m(roundConfig());
    const CostEstimate child(5.0, 100.0);
    const double rows = 1000.0;
    const CostModel::Costed all[] = {
        m.seqScan(rows, 10.0),
        m.filter(child, rows, 2),
        m.project(child, rows),
        m.sort(child, rows),
        m.aggregate(child, rows, 10.0),
        m.limit(child, rows, 10.0),
        m.hashJoin(child, rows, child, rows, rows),
        m.nestedLoopJoin(child, rows, child, rows, rows),
    };
    for (const auto& c : all) {
        EXPECT_LE(c.cost.startup, c.cost.total + kEps);
        EXPECT_GE(c.cost.total, 0.0);
        EXPECT_TRUE(std::isfinite(c.cost.total));
    }
}

TEST(CostModel, EveryOperatorExplainsItsComponents) {
    CostModel m(roundConfig());
    const CostEstimate child(0.0, 100.0);
    const CostModel::Costed all[] = {
        m.seqScan(1000.0, 10.0),
        m.filter(child, 1000.0, 1),
        m.project(child, 1000.0),
        m.sort(child, 1000.0),
        m.aggregate(child, 1000.0, 10.0),
        m.limit(child, 1000.0, 10.0),
        m.hashJoin(child, 100.0, child, 1000.0, 500.0),
        m.nestedLoopJoin(child, 100.0, child, 1000.0, 500.0),
    };
    for (const auto& c : all) {
        EXPECT_FALSE(c.components.empty());
        for (const auto& comp : c.components) {
            EXPECT_FALSE(comp.label.empty());
            EXPECT_FALSE(comp.formula.empty()) << comp.label << " must show its arithmetic";
        }
    }
}

TEST(CostModel, DefaultConfigProducesSensibleRelativeCosts) {
    // The default constants are a *model*: their ratios have to hold up, even
    // though their absolute scale is meaningless.
    CostModel m;   // default config
    const CostEstimate none(0.0, 0.0);

    // Reading a page must cost far more than evaluating a predicate on a row.
    EXPECT_GT(m.config().seqScanCostPerPage, m.config().predicateCostPerRow * 10.0);
    // Building a hash entry must cost more than probing one.
    EXPECT_GT(m.config().hashBuildCostPerRow, m.config().hashProbeCostPerRow);
    // Scanning a big table must cost more than scanning a small one.
    EXPECT_GT(m.seqScan(1000000.0, 12500.0).cost.total, m.seqScan(2000.0, 25.0).cost.total);
    EXPECT_GT(m.sort(none, 1000000.0).cost.total, m.sort(none, 1000.0).cost.total);
}
