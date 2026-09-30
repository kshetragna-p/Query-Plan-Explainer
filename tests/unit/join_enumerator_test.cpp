// Subset dynamic programming: enumeration, validity, determinism, tie-breaking.

#include <gtest/gtest.h>

#include "cost/cost_estimator.hpp"
#include "opt/join_enumerator.hpp"
#include "opt/join_graph_extractor.hpp"
#include "opt_helpers.hpp"

using namespace qpe;
using namespace qpe::test;
using L = LogicalOperatorType;

namespace {

JoinRegion regionFor(const std::string& sql) {
    auto r = runPipeline(sql);
    EXPECT_TRUE(r.ok()) << r.firstError();
    const PlanNode* join = nullptr;
    forEachNode(r.root(), [&](const PlanNode& n) {
        if (join == nullptr && n.op == L::LogicalJoin) join = &n;
    });
    EXPECT_NE(join, nullptr);
    auto region = extractJoinRegion(*join);
    EXPECT_TRUE(region.has_value());
    // The region owns clones, so it outlives the pipeline result.
    return std::move(*region);
}

JoinEnumerationResult enumerateFor(const JoinGraph& graph, const CostEstimator& estimator,
                                  bool trace = false) {
    JoinEnumerator::Options opts;
    opts.collectTrace = trace;
    JoinEnumerator enumerator(graph, estimator, opts);
    return enumerator.enumerate();
}

}  // namespace

// ------------------------------------------------------------- enumeration ---

TEST(JoinEnumerator, TwoRelationsHasOneCandidate) {
    const JoinRegion region = regionFor(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id");
    NominalCostEstimator est;
    const auto result = enumerateFor(region.graph, est);
    ASSERT_TRUE(result.best.has_value());
    // One split of {u,o} survives the symmetry rule: ({u},{o}).
    EXPECT_EQ(result.candidatesBuilt, 1u);
    EXPECT_EQ(result.best->joinCount, 1);
    EXPECT_EQ(result.best->crossProducts, 0);
}

TEST(JoinEnumerator, SymmetricSplitsAreNotEnumeratedTwice) {
    const JoinRegion region = regionFor(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id");
    NominalCostEstimator est;
    const auto result = enumerateFor(region.graph, est);
    // Without the lowest-relation rule this subset would yield ({u},{o}) AND
    // ({o},{u}) — the same logical join twice.
    EXPECT_EQ(result.splitsExamined, 1u);
}

TEST(JoinEnumerator, ThreeRelationChainBuildsBothShapes) {
    const JoinRegion region = regionFor(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
        "JOIN products p ON o.product_id = p.id");
    NominalCostEstimator est;
    const auto result = enumerateFor(region.graph, est, /*trace=*/true);
    ASSERT_TRUE(result.best.has_value());

    // {u,o} and {o,p} are connected; {u,p} is not, so it is skipped rather than
    // becoming a Cartesian product.
    const std::string trace = [&] {
        std::string s;
        for (const auto& l : result.trace) s += l + "\n";
        return s;
    }();
    EXPECT_NE(trace.find("no connecting condition, skipped"), std::string::npos) << trace;
    // Both shapes of the full set are built: ({u,o},{p}) and ({u},{o,p}).
    EXPECT_NE(trace.find("candidate {u, o} |><| {p}"), std::string::npos) << trace;
    EXPECT_NE(trace.find("candidate {u} |><| {o, p}"), std::string::npos) << trace;
    EXPECT_EQ(result.best->crossProducts, 0);
    EXPECT_EQ(result.best->joinCount, 2);
}

TEST(JoinEnumerator, SubsetsSolvedCountsEveryReachableSubset) {
    const JoinRegion region = regionFor(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
        "JOIN products p ON o.product_id = p.id");
    NominalCostEstimator est;
    const auto result = enumerateFor(region.graph, est);
    // 3 singletons + {u,o} + {o,p} + {u,o,p}. {u,p} has no connecting condition,
    // so no plan exists for it — which is the point of connected-only enumeration.
    EXPECT_EQ(result.subsetsSolved, 6u);
}

TEST(JoinEnumerator, FourRelationsEnumeratesBushyShapes) {
    const JoinRegion region = regionFor(
        "SELECT u.name FROM users u "
        "JOIN orders o ON u.id = o.user_id "
        "JOIN products p ON o.product_id = p.id "
        "JOIN accounts a ON a.id = u.id");
    NominalCostEstimator est;
    const auto result = enumerateFor(region.graph, est, /*trace=*/true);
    ASSERT_TRUE(result.best.has_value());
    EXPECT_EQ(result.best->joinCount, 3);
    EXPECT_EQ(result.best->crossProducts, 0);

    std::string trace;
    for (const auto& l : result.trace) trace += l + "\n";
    // A bushy candidate joins two two-relation subsets. The graph is a star-ish
    // shape (a—u—o—p), so the bushy split pairs {u,a} with {o,p}. Only subset DP
    // over arbitrary subsets finds it; left-deep-only enumeration cannot.
    EXPECT_NE(trace.find("candidate {u, a} |><| {o, p}"), std::string::npos)
        << "expected a bushy candidate in:\n" << trace;

    // And here the bushy plan actually wins: both left-deep orders build a
    // 3-relation intermediate first, while the bushy one joins two pairs. This is
    // the concrete reason bushy enumeration was worth the larger search space.
    const PlanNode& root = *result.best->plan;
    EXPECT_EQ(relationSetSize(root.children[0]->relations), 2u);
    EXPECT_EQ(relationSetSize(root.children[1]->relations), 2u);
}

TEST(JoinEnumerator, DPBuildsLargerSubsetsFromSmallerOnes) {
    // The recurrence: every plan for a 3-relation subset must contain a plan for
    // a 2-relation subset that the DP already solved.
    const JoinRegion region = regionFor(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
        "JOIN products p ON o.product_id = p.id");
    NominalCostEstimator est;
    const auto result = enumerateFor(region.graph, est);
    ASSERT_TRUE(result.best.has_value());
    const PlanNode& root = *result.best->plan;
    ASSERT_EQ(root.op, L::LogicalJoin);
    // One side covers two relations, the other one — built from solved subsets.
    const uint32_t l = relationSetSize(root.children[0]->relations);
    const uint32_t r = relationSetSize(root.children[1]->relations);
    EXPECT_EQ(l + r, 3u);
    EXPECT_TRUE((l == 2 && r == 1) || (l == 1 && r == 2));
}

// -------------------------------------------------------- cross products ---

TEST(JoinEnumerator, ConnectedOnlyByDefault) {
    const JoinRegion region = regionFor(
        "SELECT u.name FROM users u JOIN accounts a ON TRUE");
    NominalCostEstimator est;
    JoinEnumerator::Options opts;   // allowCrossProducts stays false
    JoinEnumerator enumerator(region.graph, est, opts);
    const auto result = enumerator.enumerate();
    // The graph is disconnected, so the enumerator turns cross products on by
    // itself — otherwise it could return no plan at all — and says so.
    EXPECT_TRUE(result.requiredCrossProduct);
    ASSERT_TRUE(result.best.has_value());
    EXPECT_EQ(result.best->crossProducts, 1);
}

TEST(JoinEnumerator, CrossProductIsNeverPreferredWhenAnAlternativeExists) {
    const JoinRegion region = regionFor(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
        "JOIN products p ON o.product_id = p.id");
    NominalCostEstimator est;
    JoinEnumerator::Options opts;
    opts.allowCrossProducts = true;   // even when allowed...
    JoinEnumerator enumerator(region.graph, est, opts);
    const auto result = enumerator.enumerate();
    ASSERT_TRUE(result.best.has_value());
    EXPECT_EQ(result.best->crossProducts, 0) << "...a connected plan still wins";
}

TEST(JoinEnumerator, RelationCapStopsEnumeration) {
    const JoinRegion region = regionFor(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
        "JOIN products p ON o.product_id = p.id");
    NominalCostEstimator est;
    JoinEnumerator::Options opts;
    opts.maxRelations = 2;
    JoinEnumerator enumerator(region.graph, est, opts);
    const auto result = enumerator.enumerate();
    EXPECT_TRUE(result.hitRelationCap);
    EXPECT_FALSE(result.best.has_value()) << "no plan, so the caller keeps the original";
}

// -------------------------------------------------- condition preservation ---

TEST(JoinEnumerator, EveryConditionSurvivesInTheChosenPlan) {
    const JoinRegion region = regionFor(
        "SELECT u.name FROM users u "
        "JOIN orders o ON u.id = o.user_id AND o.amount > u.age "
        "JOIN products p ON o.product_id = p.id");
    NominalCostEstimator est;
    const auto result = enumerateFor(region.graph, est);
    ASSERT_TRUE(result.best.has_value());

    std::vector<std::string> expected;
    for (const auto& c : region.graph.conditions()) {
        expected.push_back(boundExpressionToString(*c.expression));
    }
    std::vector<std::string> applied = result.best->appliedConditions;
    std::sort(expected.begin(), expected.end());
    std::sort(applied.begin(), applied.end());
    EXPECT_EQ(applied, expected) << "reordering must not lose or duplicate a condition";
}

TEST(JoinEnumerator, MultipleConditionsBetweenAPairAreAllApplied) {
    const JoinRegion region = regionFor(
        "SELECT u.age FROM users u JOIN accounts a ON u.id = a.id AND u.name = a.name");
    NominalCostEstimator est;
    const auto result = enumerateFor(region.graph, est);
    ASSERT_TRUE(result.best.has_value());
    EXPECT_EQ(result.best->appliedConditions.size(), 2u);
    ASSERT_NE(result.best->plan->predicate, nullptr);
    EXPECT_EQ(splitConjuncts(*result.best->plan->predicate).size(), 2u);
}

// ---------------------------------------------------------- determinism ---

TEST(JoinEnumerator, IsDeterministicAcrossRuns) {
    NominalCostEstimator est;
    std::string first;
    for (int i = 0; i < 10; ++i) {
        const JoinRegion region = regionFor(
            "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
            "JOIN products p ON o.product_id = p.id JOIN accounts a ON a.id = u.id");
        const auto result = enumerateFor(region.graph, est);
        ASSERT_TRUE(result.best.has_value());
        if (i == 0) first = result.best->signature;
        EXPECT_EQ(result.best->signature, first) << "run " << i;
    }
}

TEST(JoinEnumerator, TieBreakPrefersFewerCrossProducts) {
    JoinPlanCandidate clean, crossy;
    clean.crossProducts = 0;
    crossy.crossProducts = 1;
    clean.signature = "z";     // worse on every later rule
    crossy.signature = "a";
    EXPECT_TRUE(JoinEnumerator::isBetter(clean, crossy));
    EXPECT_FALSE(JoinEnumerator::isBetter(crossy, clean));
}

TEST(JoinEnumerator, TieBreakUsesCostBeforeStructure) {
    JoinPlanCandidate cheap, dear;
    cheap.estimates.totalCost = 10.0;
    dear.estimates.totalCost  = 20.0;
    cheap.signature = "z";
    dear.signature  = "a";
    EXPECT_TRUE(JoinEnumerator::isBetter(cheap, dear));
}

TEST(JoinEnumerator, TieBreakFallsBackToSignatureWhenNothingElseDiffers) {
    JoinPlanCandidate a, b;
    a.signature = "aaa";
    b.signature = "bbb";
    EXPECT_TRUE(JoinEnumerator::isBetter(a, b));
    EXPECT_FALSE(JoinEnumerator::isBetter(b, a));
    // A total order: never both, never neither.
    EXPECT_NE(JoinEnumerator::isBetter(a, b), JoinEnumerator::isBetter(b, a));
}

TEST(JoinEnumerator, UnavailableEstimatorStillProducesADeterministicPlan) {
    // With no cost information at all, selection falls through to the structural
    // rules — and must still be a single, reproducible answer.
    UnavailableCostEstimator est;
    std::string first;
    for (int i = 0; i < 5; ++i) {
        const JoinRegion region = regionFor(
            "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
            "JOIN products p ON o.product_id = p.id");
        const auto result = enumerateFor(region.graph, est);
        ASSERT_TRUE(result.best.has_value());
        EXPECT_FALSE(result.best->hasCost());
        if (i == 0) first = result.best->signature;
        EXPECT_EQ(result.best->signature, first);
    }
}

// ------------------------------------------------------- estimator contract ---

TEST(CostEstimatorInterface, NeitherEstimatorClaimsRealCosts) {
    NominalCostEstimator nominal;
    UnavailableCostEstimator unavailable;
    EXPECT_FALSE(nominal.providesRealCosts());
    EXPECT_FALSE(unavailable.providesRealCosts());
}

TEST(CostEstimatorInterface, UnavailableReturnsNoNumbers) {
    UnavailableCostEstimator est;
    auto r = runPipeline("SELECT name FROM users WHERE age > 20");
    ASSERT_TRUE(r.ok());
    const PlanEstimates e = est.estimateSubtree(r.root());
    EXPECT_FALSE(e.estimatedRows.has_value());
    EXPECT_FALSE(e.totalCost.has_value());
    EXPECT_FALSE(e.any());
}

TEST(CostEstimatorInterface, NominalTreatsCrossProductsAsExpensive) {
    NominalCostEstimator est;
    PlanEstimates left, right;
    left.estimatedRows  = 1000.0;
    left.totalCost      = 1000.0;
    right.estimatedRows = 1000.0;
    right.totalCost     = 1000.0;

    JoinCostInput cross;
    cross.crossProduct = true;
    JoinCostInput equi;
    equi.crossProduct = false;
    BoundExpression dummy(BoundExprKind::Literal);
    equi.conditions.push_back(&dummy);

    const auto crossEstimate = est.estimateJoin(cross, left, right);
    const auto equiEstimate  = est.estimateJoin(equi, left, right);
    ASSERT_TRUE(crossEstimate.estimatedRows.has_value());
    ASSERT_TRUE(equiEstimate.estimatedRows.has_value());
    EXPECT_GT(*crossEstimate.estimatedRows, *equiEstimate.estimatedRows);
    EXPECT_GT(*crossEstimate.totalCost, *equiEstimate.totalCost);
}

TEST(CostEstimatorInterface, NominalFilterReducesRowsButProjectionDoesNot) {
    NominalCostEstimator est;
    auto r = runPipeline("SELECT u.name FROM users u WHERE u.age > 20");
    ASSERT_TRUE(r.ok());
    const PlanNode& project = r.root();
    const PlanNode& filter  = *project.children[0];
    const PlanNode& scan    = *filter.children[0];

    const auto scanEst    = est.estimateScan(scan);
    const auto filterEst  = est.estimateFilter(filter, scanEst);
    const auto projectEst = est.estimateProjection(project, filterEst);
    ASSERT_TRUE(scanEst.estimatedRows.has_value());
    EXPECT_LT(*filterEst.estimatedRows, *scanEst.estimatedRows);
    EXPECT_EQ(*projectEst.estimatedRows, *filterEst.estimatedRows);
}
