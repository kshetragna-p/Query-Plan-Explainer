// Cardinality estimation: per-operator rules, propagation over a plan, clamping,
// and the behaviour when statistics are missing.
//
// Fixture statistics (InMemoryStatisticsCatalog::sampleStatistics):
//   users   100,000 rows;  id NDV 100,000; age NDV 73 nullFrac 0.01 range [18,90]
//   orders  1,000,000 rows; user_id NDV 80,000; amount NDV 50,000 range [1,5000]
//   products    2,000 rows; id NDV 2,000; price NDV 900 range [1,2000]
//   accounts   50,000 rows; NO column statistics

#include <gtest/gtest.h>

#include <cmath>

#include "cost/cardinality_estimator.hpp"
#include "plan_helpers.hpp"
#include "stats/statistics.hpp"

using namespace qpe;
using namespace qpe::test;

namespace {

constexpr double kEps = 1e-6;

InMemoryStatisticsCatalog sampleStats() {
    return InMemoryStatisticsCatalog::sampleStatistics();
}

/// An estimator primed with the relation names from a planned query.
struct Fixture {
    InMemoryStatisticsCatalog stats = sampleStats();
    PipelineResult            pipeline;
    std::unique_ptr<CardinalityEstimator> est;

    explicit Fixture(const std::string& sql) {
        pipeline = runPipeline(sql);
        est      = std::make_unique<CardinalityEstimator>(stats);
        if (pipeline.ok()) {
            est->setRelationNames(
                CardinalityEstimator::collectRelationNames(pipeline.plan->root()));
        }
    }
    bool ok() const { return pipeline.ok(); }
    const PlanNode& root() const { return pipeline.plan->root(); }
    CardinalityEstimate estimateRoot() const { return est->estimate(root()); }
};

const PlanNode* findOp(const PlanNode& n, LogicalOperatorType op) {
    if (n.op == op) return &n;
    for (const auto& c : n.children) {
        if (const PlanNode* f = findOp(*c, op)) return f;
    }
    return nullptr;
}

}  // namespace

// ------------------------------------------------------------------- scan ----

TEST(Cardinality, ScanUsesTheStatisticsRowCount) {
    InMemoryStatisticsCatalog stats = sampleStats();
    CardinalityEstimator      est(stats);
    const CardinalityEstimate users = est.estimateScanRows("users");
    EXPECT_NEAR(users.rows, 100000.0, kEps);
    EXPECT_EQ(users.confidence, EstimateConfidence::FromStatistics);
    EXPECT_NE(users.derivation.find("rowCount(users)"), std::string::npos);
}

TEST(Cardinality, ScanWithoutStatisticsUsesTheDocumentedDefaultAndSaysSo) {
    EmptyStatisticsCatalog empty;
    CardinalityEstimator   est(empty);
    const CardinalityEstimate e = est.estimateScanRows("users");
    EXPECT_NEAR(e.rows, est.config().defaultTableRowCount, kEps);
    EXPECT_EQ(e.confidence, EstimateConfidence::Defaulted);
    EXPECT_NE(e.derivation.find("no rowCount"), std::string::npos);
}

// ----------------------------------------------------------------- filter ----

TEST(Cardinality, FilterMultipliesInputRowsBySelectivity) {
    // 100,000 x ((90-50)/72 x 0.99) = 100000 x 0.55 = 55,000
    Fixture f("SELECT 1 FROM users u WHERE u.age > 50");
    ASSERT_TRUE(f.ok()) << f.pipeline.firstError();
    const PlanNode* filter = findOp(f.root(), LogicalOperatorType::LogicalFilter);
    ASSERT_NE(filter, nullptr);
    const CardinalityEstimate e = f.est->estimate(*filter);
    EXPECT_NEAR(e.rows, 100000.0 * (40.0 / 72.0) * 0.99, 1.0);
    EXPECT_EQ(e.confidence, EstimateConfidence::FromStatistics);
}

TEST(Cardinality, FilterNeverEmitsMoreRowsThanItReads) {
    InMemoryStatisticsCatalog stats = sampleStats();
    CardinalityEstimator      est(stats);
    const CardinalityEstimate input(1000.0, EstimateConfidence::FromStatistics);
    // No predicate at all: pass-through, never more than the input.
    const CardinalityEstimate e = est.estimateFilterRows(input, nullptr);
    EXPECT_LE(e.rows, input.rows);
}

TEST(Cardinality, FilterIsFlooredAtOneRowRatherThanZero) {
    // A zero-row estimate propagates zero cost to everything above it and makes an
    // arbitrarily bad plan look free. PostgreSQL clamps at 1 for the same reason.
    Fixture f("SELECT 1 FROM users u WHERE u.age > 200");
    ASSERT_TRUE(f.ok());
    const PlanNode* filter = findOp(f.root(), LogicalOperatorType::LogicalFilter);
    ASSERT_NE(filter, nullptr);
    const CardinalityEstimate e = f.est->estimate(*filter);
    EXPECT_NEAR(e.rows, 1.0, kEps);
    EXPECT_GT(e.rows, 0.0);
}

TEST(Cardinality, StackedFiltersCompound) {
    Fixture one("SELECT 1 FROM users u WHERE u.age > 30");
    Fixture two("SELECT 1 FROM users u WHERE u.age > 30 AND u.city = 'X'");
    ASSERT_TRUE(one.ok());
    ASSERT_TRUE(two.ok());
    EXPECT_LT(two.estimateRoot().rows, one.estimateRoot().rows);
}

// ------------------------------------------------------------------- join ----

TEST(Cardinality, EquiJoinDividesTheProductByTheLargerNdv) {
    // |users| x |orders| / max(NDV(u.id) = 100000, NDV(o.user_id) = 80000)
    //   = 100000 x 1000000 / 100000 = 1,000,000
    Fixture f("SELECT 1 FROM users u JOIN orders o ON u.id = o.user_id");
    ASSERT_TRUE(f.ok()) << f.pipeline.firstError();
    const PlanNode* join = findOp(f.root(), LogicalOperatorType::LogicalJoin);
    ASSERT_NE(join, nullptr);
    const CardinalityEstimate e = f.est->estimate(*join);
    EXPECT_NEAR(e.rows, 1000000.0, 1.0);
    EXPECT_EQ(e.confidence, EstimateConfidence::FromStatistics);
    EXPECT_NE(e.derivation.find("max(NDV"), std::string::npos);
}

TEST(Cardinality, JoinOnALowerNdvKeyProducesMoreRows) {
    // orders.product_id NDV 2,000 against products.id NDV 2,000:
    //   1,000,000 x 2,000 / 2,000 = 1,000,000.
    // Joining on a low-diversity key multiplies rather than filters, which is the
    // intuition the formula has to capture.
    Fixture f("SELECT 1 FROM orders o JOIN products p ON o.product_id = p.id");
    ASSERT_TRUE(f.ok()) << f.pipeline.firstError();
    const PlanNode* join = findOp(f.root(), LogicalOperatorType::LogicalJoin);
    ASSERT_NE(join, nullptr);
    EXPECT_NEAR(f.est->estimate(*join).rows, 1000000.0, 1.0);
}

TEST(Cardinality, CrossProductIsExactlyTheProductOfItsInputs) {
    InMemoryStatisticsCatalog stats = sampleStats();
    CardinalityEstimator      est(stats);
    const CardinalityEstimate l(1000.0, EstimateConfidence::FromStatistics);
    const CardinalityEstimate r(50.0, EstimateConfidence::FromStatistics);
    const CardinalityEstimate e = est.estimateJoinRows(l, r, {}, 0b01, 0b10);
    EXPECT_NEAR(e.rows, 50000.0, kEps);
    EXPECT_NE(e.derivation.find("Cartesian product"), std::string::npos);
}

TEST(Cardinality, JoinNeverExceedsTheCrossProduct) {
    Fixture f("SELECT 1 FROM users u JOIN orders o ON u.id = o.user_id");
    ASSERT_TRUE(f.ok());
    const PlanNode* join = findOp(f.root(), LogicalOperatorType::LogicalJoin);
    ASSERT_NE(join, nullptr);
    EXPECT_LE(f.est->estimate(*join).rows, 100000.0 * 1000000.0);
}

TEST(Cardinality, SeveralEqualityConjunctsEachReduceTheEstimate) {
    Fixture one("SELECT 1 FROM users u JOIN orders o ON u.id = o.user_id");
    Fixture two(
        "SELECT 1 FROM users u JOIN orders o ON u.id = o.user_id AND u.age = o.amount");
    ASSERT_TRUE(one.ok());
    ASSERT_TRUE(two.ok());
    const PlanNode* j1 = findOp(one.root(), LogicalOperatorType::LogicalJoin);
    const PlanNode* j2 = findOp(two.root(), LogicalOperatorType::LogicalJoin);
    ASSERT_NE(j1, nullptr);
    ASSERT_NE(j2, nullptr);
    EXPECT_LT(two.est->estimate(*j2).rows, one.est->estimate(*j1).rows);
}

TEST(Cardinality, JoinNdvIsCappedByTheFilteredInputSize) {
    // `u.id = 42` leaves 1 row, so NDV(u.id) above the filter cannot exceed 1.
    //   1 x 1,000,000 / max(1, 80000) = 12.5
    Fixture f("SELECT 1 FROM users u JOIN orders o ON u.id = o.user_id WHERE u.id = 42");
    ASSERT_TRUE(f.ok()) << f.pipeline.firstError();
    const PlanNode* join = findOp(f.root(), LogicalOperatorType::LogicalJoin);
    ASSERT_NE(join, nullptr);
    // The filter sits above the join in the unoptimized plan, so estimate the join
    // over its own inputs and check the NDV cap through the filtered case instead.
    const CardinalityEstimate l(1.0, EstimateConfidence::FromStatistics);
    const CardinalityEstimate r(1000000.0, EstimateConfidence::FromStatistics);
    std::vector<const BoundExpression*> conjuncts{join->predicate.get()};
    const CardinalityEstimate e = f.est->estimateJoinRows(
        l, r, conjuncts, join->children[0]->relations, join->children[1]->relations);
    EXPECT_NEAR(e.rows, 1000000.0 / 80000.0, 0.01);
}

TEST(Cardinality, NonEquiJoinConditionIsTreatedAsAnOrdinaryPredicate) {
    // A range join condition does not fit the containment formula, so it
    // contributes its ordinary selectivity over the product instead.
    Fixture f("SELECT 1 FROM users u JOIN orders o ON u.age < o.amount");
    ASSERT_TRUE(f.ok()) << f.pipeline.firstError();
    const PlanNode* join = findOp(f.root(), LogicalOperatorType::LogicalJoin);
    ASSERT_NE(join, nullptr);
    const CardinalityEstimate e = f.est->estimate(*join);
    EXPECT_GT(e.rows, 0.0);
    EXPECT_LE(e.rows, 100000.0 * 1000000.0);
    EXPECT_TRUE(std::isfinite(e.rows));
}

TEST(Cardinality, JoinIsFlooredAtOneRow) {
    InMemoryStatisticsCatalog stats = sampleStats();
    CardinalityEstimator      est(stats);
    const CardinalityEstimate tiny(1.0, EstimateConfidence::FromStatistics);
    const CardinalityEstimate e = est.estimateJoinRows(tiny, tiny, {}, 0b01, 0b10);
    EXPECT_GE(e.rows, 1.0);
}

// -------------------------------------------------- projection / sort -------

TEST(Cardinality, ProjectionAndSortPreserveRowCount) {
    Fixture f("SELECT u.name FROM users u ORDER BY u.age");
    ASSERT_TRUE(f.ok()) << f.pipeline.firstError();
    const PlanNode* scan = findOp(f.root(), LogicalOperatorType::LogicalScan);
    const PlanNode* sort = findOp(f.root(), LogicalOperatorType::LogicalSort);
    ASSERT_NE(scan, nullptr);
    ASSERT_NE(sort, nullptr);
    const double scanRows = f.est->estimate(*scan).rows;
    EXPECT_NEAR(f.est->estimate(*sort).rows, scanRows, kEps);
    EXPECT_NEAR(f.estimateRoot().rows, scanRows, kEps)
        << "the projection at the root must not change the row count";
}

// ------------------------------------------------------------- aggregate ----

TEST(Cardinality, UngroupedAggregateProducesExactlyOneRow) {
    InMemoryStatisticsCatalog stats = sampleStats();
    CardinalityEstimator      est(stats);
    const CardinalityEstimate input(1000000.0, EstimateConfidence::FromStatistics);
    const CardinalityEstimate e = est.estimateAggregateRows(input, {});
    EXPECT_NEAR(e.rows, 1.0, kEps);
    EXPECT_EQ(e.confidence, EstimateConfidence::FromStatistics) << "this one is exact";
}

TEST(Cardinality, GroupedAggregateProducesOneRowPerDistinctKeyValue) {
    // GROUP BY u.city with NDV(city) = 500 over 100,000 rows -> 500 groups.
    Fixture f("SELECT u.city, COUNT(*) FROM users u GROUP BY u.city");
    ASSERT_TRUE(f.ok()) << f.pipeline.firstError();
    const PlanNode* agg = findOp(f.root(), LogicalOperatorType::LogicalAggregate);
    ASSERT_NE(agg, nullptr);
    EXPECT_NEAR(f.est->estimate(*agg).rows, 500.0, kEps);
}

TEST(Cardinality, GroupCountIsCappedAtTheInputRowCount) {
    // Two keys whose NDVs multiply past the input size: there cannot be more
    // groups than rows.
    InMemoryStatisticsCatalog stats = sampleStats();
    CardinalityEstimator      est(stats);
    Fixture f("SELECT u.city, u.age, COUNT(*) FROM users u GROUP BY u.city, u.age");
    ASSERT_TRUE(f.ok()) << f.pipeline.firstError();
    const PlanNode* agg = findOp(f.root(), LogicalOperatorType::LogicalAggregate);
    ASSERT_NE(agg, nullptr);
    const CardinalityEstimate e = f.est->estimate(*agg);
    // 500 x 73 = 36,500, which is under 100,000, so no cap applies here...
    EXPECT_NEAR(e.rows, 500.0 * 73.0, kEps);

    // ...but with a small input it must be capped.
    const CardinalityEstimate small(10.0, EstimateConfidence::FromStatistics);
    const CardinalityEstimate capped = f.est->estimateAggregateRows(small, agg->groupingKeys);
    EXPECT_LE(capped.rows, 10.0);
}

// ----------------------------------------------------------------- limit -----

TEST(Cardinality, LimitTakesTheMinimumOfChildRowsAndTheLimit) {
    InMemoryStatisticsCatalog stats = sampleStats();
    CardinalityEstimator      est(stats);
    const CardinalityEstimate input(1000.0, EstimateConfidence::FromStatistics);
    EXPECT_NEAR(est.estimateLimitRows(input, 10).rows, 10.0, kEps);
    EXPECT_NEAR(est.estimateLimitRows(input, 5000).rows, 1000.0, kEps)
        << "a limit above the child's row count does nothing";
    EXPECT_NEAR(est.estimateLimitRows(input, 0).rows, 1.0, kEps)
        << "floored at one row like every other estimate";
}

// ----------------------------------------------------------- propagation -----

TEST(Cardinality, PropagatesBottomUpThroughAWholePlan) {
    Fixture f(
        "SELECT u.city, COUNT(*) FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE u.age > 50 GROUP BY u.city ORDER BY u.city LIMIT 10");
    ASSERT_TRUE(f.ok()) << f.pipeline.firstError();

    const PlanNode* scan  = findOp(f.root(), LogicalOperatorType::LogicalScan);
    const PlanNode* join  = findOp(f.root(), LogicalOperatorType::LogicalJoin);
    const PlanNode* agg   = findOp(f.root(), LogicalOperatorType::LogicalAggregate);
    const PlanNode* limit = findOp(f.root(), LogicalOperatorType::LogicalLimit);
    ASSERT_NE(scan, nullptr);
    ASSERT_NE(join, nullptr);
    ASSERT_NE(agg, nullptr);
    ASSERT_NE(limit, nullptr);

    EXPECT_NEAR(f.est->estimate(*scan).rows, 100000.0, kEps);
    EXPECT_GT(f.est->estimate(*join).rows, 100000.0) << "a join to orders fans rows out";
    EXPECT_LE(f.est->estimate(*agg).rows, 500.0) << "at most one row per city";
    EXPECT_NEAR(f.est->estimate(*limit).rows, 10.0, kEps);
}

TEST(Cardinality, AnnotateWritesEveryNodeAndAgreesWithEstimate) {
    Fixture f(
        "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE u.age > 25");
    ASSERT_TRUE(f.ok()) << f.pipeline.firstError();

    PlanNodePtr copy = f.root().clone();
    f.est->annotate(*copy);

    // Every node annotated, and each matches a direct estimate of that subtree.
    std::function<void(const PlanNode&)> check = [&](const PlanNode& n) {
        ASSERT_TRUE(n.estimates.estimatedRows.has_value()) << n.label();
        EXPECT_NEAR(*n.estimates.estimatedRows, f.est->estimate(n).rows, 1e-6) << n.label();
        for (const auto& c : n.children) check(*c);
    };
    check(*copy);
}

// ----------------------------------------------------- missing statistics ----

TEST(Cardinality, WithNoStatisticsEveryEstimateIsMarkedDefaultedButStaysFinite) {
    EmptyStatisticsCatalog empty;
    PipelineResult         pipeline = runPipeline(
        "SELECT u.city, COUNT(*) FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE u.age > 50 GROUP BY u.city LIMIT 5");
    ASSERT_TRUE(pipeline.ok()) << pipeline.firstError();

    CardinalityEstimator est(empty);
    est.setRelationNames(CardinalityEstimator::collectRelationNames(pipeline.plan->root()));

    std::function<void(const PlanNode&)> check = [&](const PlanNode& n) {
        const CardinalityEstimate e = est.estimate(n);
        EXPECT_TRUE(std::isfinite(e.rows)) << n.label();
        EXPECT_GE(e.rows, 1.0) << n.label();
        // Only the two exact rules (ungrouped aggregate, constant predicates) may
        // claim full confidence with no statistics at all.
        if (n.op != LogicalOperatorType::LogicalAggregate) {
            EXPECT_NE(e.confidence, EstimateConfidence::FromStatistics) << n.label();
        }
        for (const auto& c : n.children) check(*c);
    };
    check(pipeline.plan->root());
}

TEST(Cardinality, PartiallyMissingStatisticsAreMarkedPartiallyDefaulted) {
    // accounts has a row count but no column statistics, so a filter over it is
    // partially defaulted: the input size is known, the selectivity is not.
    Fixture f("SELECT 1 FROM accounts a WHERE a.balance > 100");
    ASSERT_TRUE(f.ok()) << f.pipeline.firstError();
    const PlanNode* scan   = findOp(f.root(), LogicalOperatorType::LogicalScan);
    const PlanNode* filter = findOp(f.root(), LogicalOperatorType::LogicalFilter);
    ASSERT_NE(scan, nullptr);
    ASSERT_NE(filter, nullptr);

    EXPECT_EQ(f.est->estimate(*scan).confidence, EstimateConfidence::FromStatistics)
        << "the row count IS known";
    EXPECT_NE(f.est->estimate(*filter).confidence, EstimateConfidence::FromStatistics)
        << "the selectivity is not";
}

TEST(Cardinality, ConfidenceCombinesToTheWorstOfItsInputs) {
    EXPECT_EQ(combine(EstimateConfidence::FromStatistics, EstimateConfidence::Defaulted),
              EstimateConfidence::Defaulted);
    EXPECT_EQ(combine(EstimateConfidence::FromStatistics, EstimateConfidence::PartiallyDefaulted),
              EstimateConfidence::PartiallyDefaulted);
    EXPECT_EQ(combine(EstimateConfidence::FromStatistics, EstimateConfidence::FromStatistics),
              EstimateConfidence::FromStatistics);
}

TEST(Cardinality, RelationNamesAreCollectedPerTableReferenceSoSelfJoinsWork) {
    PipelineResult p = runPipeline("SELECT 1 FROM users a JOIN users b ON a.id = b.age");
    ASSERT_TRUE(p.ok()) << p.firstError();
    const auto names = CardinalityEstimator::collectRelationNames(p.plan->root());
    ASSERT_EQ(names.size(), 2u) << "two table references, not one table";
    EXPECT_EQ(names.at(0), "users");
    EXPECT_EQ(names.at(1), "users");
}
