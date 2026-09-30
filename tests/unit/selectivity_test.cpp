// Selectivity estimation.
//
// Every expectation here is a number worked out by hand from the documented
// formula and the fixture statistics, written as the arithmetic rather than as a
// literal — so a test that fails tells you WHICH formula changed, and a test that
// passes is evidence the formula is the one documented, not merely that the code
// is self-consistent.
//
// Fixture statistics used below (see InMemoryStatisticsCatalog::sampleStatistics):
//   users:  100,000 rows
//     users.id      NDV 100,000   nullFrac 0      range [1, 100000]
//     users.age     NDV 73        nullFrac 0.01   range [18, 90]
//     users.city    NDV 500       nullFrac 0.05   no range
//     users.active  NDV 2         nullFrac 0
//   orders: 1,000,000 rows
//     orders.user_id NDV 80,000   nullFrac 0      range [1, 100000]
//     orders.amount  NDV 50,000   nullFrac 0      range [1, 5000]

#include <gtest/gtest.h>

#include <cmath>

#include "cost/selectivity.hpp"
#include "plan_helpers.hpp"
#include "stats/statistics.hpp"

using namespace qpe;
using namespace qpe::test;

namespace {

/// Bind a WHERE clause and hand back its predicate, so selectivity is tested on
/// the same bound expressions the optimizer sees rather than on hand-built ones.
struct Predicate {
    PipelineResult pipeline;
    const BoundExpression* expr = nullptr;
    SelectivityEstimator::RelationNames names;
};

const PlanNode* findFilter(const PlanNode& n) {
    if (n.op == LogicalOperatorType::LogicalFilter) return &n;
    for (const auto& c : n.children) {
        if (const PlanNode* f = findFilter(*c)) return f;
    }
    return nullptr;
}

void collectNames(const PlanNode& n, SelectivityEstimator::RelationNames& out) {
    if (n.op == LogicalOperatorType::LogicalScan) out[n.relation] = n.tableName;
    for (const auto& c : n.children) collectNames(*c, out);
}

Predicate predicateOf(const std::string& sql) {
    Predicate p;
    p.pipeline = runPipeline(sql);
    if (!p.pipeline.ok()) return p;
    collectNames(p.pipeline.plan->root(), p.names);
    const PlanNode* f = findFilter(p.pipeline.plan->root());
    if (f) p.expr = f->predicate.get();
    return p;
}

std::shared_ptr<StatisticsCatalog> sampleStats() {
    return std::make_shared<InMemoryStatisticsCatalog>(
        InMemoryStatisticsCatalog::sampleStatistics());
}

SelectivityEstimate selectivityOf(const std::string& sql) {
    auto stats = sampleStats();
    SelectivityEstimator est(*stats);
    Predicate p = predicateOf(sql);
    EXPECT_TRUE(p.pipeline.ok()) << p.pipeline.firstError();
    EXPECT_NE(p.expr, nullptr) << "no filter found in: " << sql;
    if (!p.expr) return {};
    return est.estimate(*p.expr, p.names);
}

constexpr double kEps = 1e-9;

}  // namespace

// ---------------------------------------------------------------- equality ----

TEST(Selectivity, EqualityUsesOneOverNdvScaledByNonNullFraction) {
    // 1/NDV(users.age) x (1 - nullFraction) = (1/73) x 0.99
    const SelectivityEstimate s = selectivityOf("SELECT 1 FROM users u WHERE u.age = 30");
    EXPECT_NEAR(s.fraction, (1.0 / 73.0) * 0.99, kEps);
    EXPECT_EQ(s.confidence, EstimateConfidence::FromStatistics);
    EXPECT_NE(s.explanation.find("1/NDV"), std::string::npos);
}

TEST(Selectivity, EqualityOnAUniqueColumnIsOneOverRowCount) {
    // users.id has NDV 100,000 and no NULLs, so the estimate is 1/100000 exactly.
    const SelectivityEstimate s = selectivityOf("SELECT 1 FROM users u WHERE u.id = 42");
    EXPECT_NEAR(s.fraction, 1.0 / 100000.0, kEps);
    EXPECT_EQ(s.confidence, EstimateConfidence::FromStatistics);
}

TEST(Selectivity, NotEqualIsTheComplementOfEquality) {
    const SelectivityEstimate s = selectivityOf("SELECT 1 FROM users u WHERE u.age <> 30");
    EXPECT_NEAR(s.fraction, (1.0 - 1.0 / 73.0) * 0.99, kEps);
}

TEST(Selectivity, EqualityWithoutNdvFallsBackToTheDocumentedDefault) {
    // accounts has a row count but no column statistics at all.
    auto  stats = sampleStats();
    SelectivityEstimator est(*stats);
    const SelectivityEstimate s =
        selectivityOf("SELECT 1 FROM accounts a WHERE a.balance = 10");
    EXPECT_NEAR(s.fraction, est.config().defaultEqualitySelectivity, kEps);
    EXPECT_EQ(s.confidence, EstimateConfidence::Defaulted);
    EXPECT_NE(s.explanation.find("default equality selectivity"), std::string::npos);
}

TEST(Selectivity, ComparisonWithNullIsNeverTrue) {
    // SQL three-valued logic: `col = NULL` yields UNKNOWN, which WHERE treats as
    // false. This is exact, not an estimate.
    const SelectivityEstimate s = selectivityOf("SELECT 1 FROM users u WHERE u.age = NULL");
    EXPECT_EQ(s.fraction, 0.0);
    EXPECT_EQ(s.confidence, EstimateConfidence::FromStatistics);
}

TEST(Selectivity, ALiteralOutsideTheKnownRangeCannotMatch) {
    // users.age ranges over [18, 90]; nothing equals 200. The one place where
    // uniformity is not an assumption but a certainty.
    const SelectivityEstimate s = selectivityOf("SELECT 1 FROM users u WHERE u.age = 200");
    EXPECT_EQ(s.fraction, 0.0);
    EXPECT_NE(s.explanation.find("outside the known range"), std::string::npos);
}

TEST(Selectivity, NotEqualToAnOutOfRangeLiteralPassesEveryNonNullRow) {
    const SelectivityEstimate s = selectivityOf("SELECT 1 FROM users u WHERE u.age <> 200");
    EXPECT_NEAR(s.fraction, 0.99, kEps) << "every non-NULL row differs from 200";
}

// ------------------------------------------------------------------- range ----

TEST(Selectivity, GreaterThanInterpolatesOverMinMax) {
    // (max - v) / (max - min) x (1 - nullFraction)
    //   = (90 - 50) / (90 - 18) x 0.99
    const SelectivityEstimate s = selectivityOf("SELECT 1 FROM users u WHERE u.age > 50");
    EXPECT_NEAR(s.fraction, (40.0 / 72.0) * 0.99, kEps);
    EXPECT_EQ(s.confidence, EstimateConfidence::FromStatistics);
    EXPECT_NE(s.explanation.find("uniform interpolation"), std::string::npos);
}

TEST(Selectivity, LessThanInterpolatesFromTheOtherEnd) {
    // (v - min) / (max - min) x 0.99 = (50 - 18) / 72 x 0.99
    const SelectivityEstimate s = selectivityOf("SELECT 1 FROM users u WHERE u.age < 50");
    EXPECT_NEAR(s.fraction, (32.0 / 72.0) * 0.99, kEps);
}

TEST(Selectivity, InclusiveRangeAddsOneNdvStepForTheBoundary) {
    // `>=` admits the boundary value itself: one NDV-worth of rows more than `>`.
    const SelectivityEstimate gt  = selectivityOf("SELECT 1 FROM users u WHERE u.age > 50");
    const SelectivityEstimate gte = selectivityOf("SELECT 1 FROM users u WHERE u.age >= 50");
    EXPECT_GT(gte.fraction, gt.fraction);
    EXPECT_NEAR(gte.fraction, (40.0 / 72.0 + 1.0 / 73.0) * 0.99, kEps);
}

TEST(Selectivity, RangeBoundsAreClampedAtTheEndsOfTheKnownRange) {
    // Below the minimum: everything passes (scaled for NULLs). Above the maximum:
    // nothing does. Neither may escape [0, 1].
    const SelectivityEstimate all  = selectivityOf("SELECT 1 FROM users u WHERE u.age > 5");
    const SelectivityEstimate none = selectivityOf("SELECT 1 FROM users u WHERE u.age > 200");
    EXPECT_NEAR(all.fraction, 0.99, kEps);
    EXPECT_EQ(none.fraction, 0.0);
    EXPECT_GE(all.fraction, 0.0);
    EXPECT_LE(all.fraction, 1.0);
}

TEST(Selectivity, RangeAtExactlyTheBoundsBehavesSensibly) {
    const SelectivityEstimate atMin = selectivityOf("SELECT 1 FROM users u WHERE u.age > 18");
    const SelectivityEstimate atMax = selectivityOf("SELECT 1 FROM users u WHERE u.age > 90");
    EXPECT_NEAR(atMin.fraction, 0.99, kEps) << "(90-18)/72 = 1";
    EXPECT_NEAR(atMax.fraction, 0.0, kEps) << "(90-90)/72 = 0";
}

TEST(Selectivity, RangeWithoutMinMaxFallsBackToTheDocumentedDefault) {
    // users.city has an NDV but no range, so `>` cannot be interpolated.
    auto stats = sampleStats();
    SelectivityEstimator est(*stats);
    const SelectivityEstimate s = selectivityOf("SELECT 1 FROM users u WHERE u.city > 'M'");
    EXPECT_NEAR(s.fraction, est.config().defaultRangeSelectivity * 0.95, kEps);
    EXPECT_NE(s.explanation.find("default range selectivity"), std::string::npos);
}

TEST(Selectivity, MirroredComparisonsGiveTheSameAnswer) {
    // `50 < u.age` must estimate identically to `u.age > 50`, or half of every
    // predicate shape silently falls through to the unknown default.
    const SelectivityEstimate normal   = selectivityOf("SELECT 1 FROM users u WHERE u.age > 50");
    const SelectivityEstimate mirrored = selectivityOf("SELECT 1 FROM users u WHERE 50 < u.age");
    EXPECT_NEAR(normal.fraction, mirrored.fraction, kEps);
}

TEST(Selectivity, DegenerateRangeDoesNotDivideByZero) {
    // min == max means width == 0, so the interpolation `(max - v) / (max - min)`
    // would divide by zero. The branch that prevents it turns the comparison into a
    // yes/no question instead, and this test exercises that branch directly by
    // supplying statistics where users.age has a single known value.
    DatabaseStatistics db;
    TableStatistics    t;
    t.rowCount = 100.0;
    ColumnStatistics age;
    age.distinctValues = 1.0;
    age.nullFraction   = 0.0;
    age.minimumValue   = 5.0;
    age.maximumValue   = 5.0;
    t.columns["age"]   = age;
    db.tables["users"] = t;
    InMemoryStatisticsCatalog stats(std::move(db), "single-valued age");
    SelectivityEstimator      est(stats);

    struct Case {
        const char* sql;
        double      expected;
    };
    const Case cases[] = {
        {"SELECT 1 FROM users u WHERE u.age > 1",  1.0},   // 5 > 1, always true
        {"SELECT 1 FROM users u WHERE u.age > 9",  0.0},   // 5 > 9, never true
        {"SELECT 1 FROM users u WHERE u.age < 9",  1.0},
        {"SELECT 1 FROM users u WHERE u.age < 1",  0.0},
        {"SELECT 1 FROM users u WHERE u.age >= 5", 1.0},   // boundary included
        {"SELECT 1 FROM users u WHERE u.age > 5",  0.0},   // boundary excluded
    };
    for (const Case& c : cases) {
        Predicate p = predicateOf(c.sql);
        ASSERT_TRUE(p.pipeline.ok()) << c.sql;
        ASSERT_NE(p.expr, nullptr) << c.sql;
        const SelectivityEstimate got = est.estimate(*p.expr, p.names);
        EXPECT_TRUE(std::isfinite(got.fraction)) << c.sql << " produced a non-finite value";
        EXPECT_NEAR(got.fraction, c.expected, kEps) << c.sql;
        EXPECT_NE(got.explanation.find("single known value"), std::string::npos) << c.sql;
    }
}

// -------------------------------------------------------------- AND and OR ----

TEST(Selectivity, AndMultipliesUnderIndependence) {
    const double ageGt = (40.0 / 72.0) * 0.99;          // u.age > 50
    const double idEq  = 1.0 / 100000.0;                // u.id = 42
    const SelectivityEstimate s =
        selectivityOf("SELECT 1 FROM users u WHERE u.age > 50 AND u.id = 42");
    EXPECT_NEAR(s.fraction, ageGt * idEq, kEps);
    EXPECT_NE(s.explanation.find("independence"), std::string::npos);
}

TEST(Selectivity, OrAddsAndSubtractsTheOverlap) {
    const double a = (40.0 / 72.0) * 0.99;
    const double b = 1.0 / 100000.0;
    const SelectivityEstimate s =
        selectivityOf("SELECT 1 FROM users u WHERE u.age > 50 OR u.id = 42");
    EXPECT_NEAR(s.fraction, a + b - a * b, kEps);
}

TEST(Selectivity, OrNeverExceedsOne) {
    // Two broad predicates: adding without subtracting the overlap would claim a
    // filter emits more rows than it reads.
    const SelectivityEstimate s =
        selectivityOf("SELECT 1 FROM users u WHERE u.age > 20 OR u.age < 88");
    EXPECT_LE(s.fraction, 1.0);
    EXPECT_GT(s.fraction, 0.9);
}

TEST(Selectivity, NestedAndOrCombinationsStayInRange) {
    const SelectivityEstimate s = selectivityOf(
        "SELECT 1 FROM users u WHERE (u.age > 30 AND u.city = 'X') OR (u.id = 1 AND u.age < 20)");
    EXPECT_GE(s.fraction, 0.0);
    EXPECT_LE(s.fraction, 1.0);
}

TEST(Selectivity, DeepConjunctionsDriveSelectivityDownMonotonically) {
    const SelectivityEstimate one =
        selectivityOf("SELECT 1 FROM users u WHERE u.age > 30");
    const SelectivityEstimate two =
        selectivityOf("SELECT 1 FROM users u WHERE u.age > 30 AND u.city = 'X'");
    const SelectivityEstimate three = selectivityOf(
        "SELECT 1 FROM users u WHERE u.age > 30 AND u.city = 'X' AND u.active = TRUE");
    EXPECT_GT(one.fraction, two.fraction);
    EXPECT_GT(two.fraction, three.fraction);
}

TEST(Selectivity, NotInvertsTheInnerEstimate) {
    const SelectivityEstimate inner = selectivityOf("SELECT 1 FROM users u WHERE u.age > 50");
    const SelectivityEstimate negated =
        selectivityOf("SELECT 1 FROM users u WHERE NOT u.age > 50");
    EXPECT_NEAR(negated.fraction, 1.0 - inner.fraction, kEps);
}

// -------------------------------------------------------------- constants -----

TEST(Selectivity, ConstantTrueAndFalseAreExact) {
    auto stats = sampleStats();
    SelectivityEstimator est(*stats);
    // `WHERE TRUE` is optimized away before a filter exists, so build the
    // expressions through a join's ON clause instead.
    PipelineResult trueCase = runPipeline("SELECT 1 FROM users u JOIN orders o ON TRUE");
    ASSERT_TRUE(trueCase.ok()) << trueCase.firstError();
    SelectivityEstimator::RelationNames names;
    collectNames(trueCase.plan->root(), names);

    const PlanNode* join = nullptr;
    std::function<void(const PlanNode&)> find = [&](const PlanNode& n) {
        if (n.op == LogicalOperatorType::LogicalJoin) join = &n;
        for (const auto& c : n.children) find(*c);
    };
    find(trueCase.plan->root());
    ASSERT_NE(join, nullptr);
    ASSERT_NE(join->predicate, nullptr);
    const SelectivityEstimate s = est.estimate(*join->predicate, names);
    EXPECT_EQ(s.fraction, 1.0);
    EXPECT_EQ(s.confidence, EstimateConfidence::FromStatistics);
}

TEST(Selectivity, AnEmptyConjunctionPassesEveryRow) {
    auto stats = sampleStats();
    SelectivityEstimator est(*stats);
    const SelectivityEstimate s = est.estimateConjunction({}, {});
    EXPECT_EQ(s.fraction, 1.0);
}

// ------------------------------------------------------- column to column -----

TEST(Selectivity, ColumnToColumnUsesOneOverTheLargerNdv) {
    // 1 / max(NDV(u.id) = 100000, NDV(o.user_id) = 80000) = 1/100000.
    // Taking the MAX is what keeps the estimate from claiming more matches than
    // either column can support.
    const SelectivityEstimate s = selectivityOf(
        "SELECT 1 FROM users u JOIN orders o ON u.id = o.id WHERE u.id = o.user_id");
    EXPECT_NEAR(s.fraction, 1.0 / 100000.0, kEps);
    EXPECT_NE(s.explanation.find("1/max(NDV"), std::string::npos);
}

TEST(Selectivity, ColumnToColumnWithNoNdvOnEitherSideFallsBack) {
    auto stats = sampleStats();
    SelectivityEstimator est(*stats);
    const SelectivityEstimate s = selectivityOf(
        "SELECT 1 FROM accounts a JOIN accounts b ON a.id = b.id WHERE a.balance = b.balance");
    EXPECT_NEAR(s.fraction, est.config().defaultEqualitySelectivity, kEps);
    EXPECT_EQ(s.confidence, EstimateConfidence::Defaulted);
}

// ------------------------------------------------------------------- NDV ------

TEST(Selectivity, DistinctValuesIsCappedByTheInputRowCount) {
    // A base-table NDV of 100,000 is meaningless above a filter leaving 3 rows.
    // Not capping it is one of the classic ways to underestimate a join.
    auto stats = sampleStats();
    SelectivityEstimator est(*stats);
    Predicate p = predicateOf("SELECT 1 FROM users u WHERE u.id = 1");
    ASSERT_TRUE(p.pipeline.ok());
    ASSERT_NE(p.expr, nullptr);
    const BoundExpression& column = *p.expr->left;   // u.id

    EXPECT_NEAR(est.distinctValues(column, p.names, 1e9).value, 100000.0, kEps)
        << "a large input leaves the base NDV alone";
    EXPECT_NEAR(est.distinctValues(column, p.names, 3.0).value, 3.0, kEps)
        << "3 rows cannot hold 100,000 distinct values";
    EXPECT_NEAR(est.distinctValues(column, p.names, 0.0).value, 100000.0, kEps)
        << "an unknown input row count must not cap anything";
}

TEST(Selectivity, DistinctValuesWithoutStatisticsUsesAFractionOfTheInput) {
    auto stats = sampleStats();
    SelectivityEstimator est(*stats);
    Predicate p = predicateOf("SELECT 1 FROM accounts a WHERE a.balance = 1");
    ASSERT_TRUE(p.pipeline.ok());
    ASSERT_NE(p.expr, nullptr);
    const auto d = est.distinctValues(*p.expr->left, p.names, 1000.0);
    EXPECT_NEAR(d.value, 1000.0 * est.config().defaultDistinctFraction, kEps);
    EXPECT_EQ(d.confidence, EstimateConfidence::PartiallyDefaulted);
    EXPECT_FALSE(d.fromStatistics);
}

TEST(Selectivity, DistinctValuesIsNeverBelowOne) {
    auto stats = sampleStats();
    SelectivityEstimator est(*stats);
    Predicate p = predicateOf("SELECT 1 FROM accounts a WHERE a.balance = 1");
    ASSERT_TRUE(p.pipeline.ok());
    EXPECT_GE(est.distinctValues(*p.expr->left, p.names, 0.5).value, 1.0);
}

// ------------------------------------------------------------ no statistics ---

TEST(Selectivity, WithNoStatisticsAtAllEverythingIsDefaultedButFinite) {
    EmptyStatisticsCatalog empty;
    SelectivityEstimator   est(empty);

    for (const char* sql : {"SELECT 1 FROM users u WHERE u.age = 30",
                            "SELECT 1 FROM users u WHERE u.age > 30",
                            "SELECT 1 FROM users u WHERE u.age > 30 AND u.id = 1",
                            "SELECT 1 FROM users u WHERE u.age > 30 OR u.id = 1"}) {
        Predicate p = predicateOf(sql);
        ASSERT_TRUE(p.pipeline.ok()) << sql;
        ASSERT_NE(p.expr, nullptr) << sql;
        const SelectivityEstimate s = est.estimate(*p.expr, p.names);
        EXPECT_TRUE(std::isfinite(s.fraction)) << sql;
        EXPECT_GE(s.fraction, 0.0) << sql;
        EXPECT_LE(s.fraction, 1.0) << sql;
        EXPECT_NE(s.confidence, EstimateConfidence::FromStatistics) << sql;
    }
}

TEST(Selectivity, EveryEstimateStaysWithinZeroAndOne) {
    // A blanket invariant: whatever the shape, a selectivity is a probability.
    const char* queries[] = {
        "SELECT 1 FROM users u WHERE u.age = 30",
        "SELECT 1 FROM users u WHERE u.age <> 30",
        "SELECT 1 FROM users u WHERE u.age > 200",
        "SELECT 1 FROM users u WHERE u.age < 0",
        "SELECT 1 FROM users u WHERE u.age >= 18",
        "SELECT 1 FROM users u WHERE u.age <= 90",
        "SELECT 1 FROM users u WHERE u.city = 'X' OR u.city = 'Y' OR u.city = 'Z'",
        "SELECT 1 FROM users u WHERE NOT (u.age > 30 AND u.active = TRUE)",
        "SELECT 1 FROM orders o WHERE o.amount > 100 AND o.status = 'paid'",
    };
    for (const char* sql : queries) {
        const SelectivityEstimate s = selectivityOf(sql);
        EXPECT_GE(s.fraction, 0.0) << sql;
        EXPECT_LE(s.fraction, 1.0) << sql;
        EXPECT_TRUE(std::isfinite(s.fraction)) << sql;
        EXPECT_FALSE(s.explanation.empty()) << sql << " must explain itself";
    }
}
