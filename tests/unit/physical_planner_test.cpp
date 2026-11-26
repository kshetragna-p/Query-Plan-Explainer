// Physical planning: logical-to-physical mapping, candidate generation, cost-based
// selection, determinism, cost breakdowns, and the integration with join ordering.
#include <algorithm>
#include <gtest/gtest.h>

#include <cmath>
#include <functional>
#include <memory>

#include "cost/statistics_cost_estimator.hpp"
#include "json/serialize_physical.hpp"
#include "opt/optimizer.hpp"
#include "opt/rules/predicate_pushdown.hpp"
#include "physical/physical_planner.hpp"
#include "plan_helpers.hpp"
#include "stats/statistics.hpp"

using namespace qpe;
using namespace qpe::test;

namespace {

/// A full pipeline: SQL -> logical plan -> rule optimization (ranked by the REAL
/// cost model) -> physical plan.
struct Planned {
    PipelineResult                          pipeline;
    std::shared_ptr<StatisticsCatalog>      stats;
    std::shared_ptr<StatisticsCostEstimator> estimator;
    OptimizationResult                      logical;
    PhysicalPlanner::Result                 physical;

    bool ok() const { return pipeline.ok() && physical.plan != nullptr; }
    const PhysicalNode& root() const { return physical.plan->root(); }
};

Planned planSql(const std::string& sql,
                std::shared_ptr<StatisticsCatalog> statistics = nullptr,
                CostModelConfig costConfig = {}) {
    Planned p;
    p.stats = statistics ? std::move(statistics)
                         : std::make_shared<InMemoryStatisticsCatalog>(
                               InMemoryStatisticsCatalog::sampleStatistics());
    p.pipeline = runPipeline(sql);
    if (!p.pipeline.ok()) return p;

    p.estimator = std::make_shared<StatisticsCostEstimator>(p.stats, costConfig);
    p.estimator->setRelationNames(
        CardinalityEstimator::collectRelationNames(p.pipeline.plan->root()));

    p.logical = Optimizer::withDefaultRules(p.estimator).optimize(*p.pipeline.plan);

    PhysicalPlanner planner(*p.estimator);
    p.physical = planner.plan(*p.logical.optimizedPlan);
    return p;
}

const PhysicalNode* find(const PhysicalNode& n, PhysicalOperatorType op) {
    if (n.op == op) return &n;
    for (const auto& c : n.children) {
        if (const PhysicalNode* f = find(*c, op)) return f;
    }
    return nullptr;
}

int countOp(const PhysicalNode& n, PhysicalOperatorType op) {
    int c = (n.op == op) ? 1 : 0;
    for (const auto& ch : n.children) c += countOp(*ch, op);
    return c;
}

void forEach(const PhysicalNode& n, const std::function<void(const PhysicalNode&)>& f) {
    f(n);
    for (const auto& c : n.children) forEach(*c, f);
}

constexpr double kEps = 1e-6;

}  // namespace

// ------------------------------------------------- logical -> physical map ----

TEST(PhysicalPlanner, LogicalScanBecomesASequentialScan) {
    Planned p = planSql("SELECT u.name FROM users u");
    ASSERT_TRUE(p.ok()) << p.pipeline.firstError();
    const PhysicalNode* scan = find(p.root(), PhysicalOperatorType::PhysicalSeqScan);
    ASSERT_NE(scan, nullptr);
    EXPECT_EQ(scan->tableName, "users");
    EXPECT_EQ(scan->alias, "u");
    EXPECT_NEAR(scan->cardinality.rows, 100000.0, kEps);
}

TEST(PhysicalPlanner, EveryLogicalOperatorGetsAPhysicalCounterpart) {
    Planned p = planSql(
        "SELECT u.city, COUNT(*) FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE u.age > 50 GROUP BY u.city ORDER BY u.city LIMIT 10");
    ASSERT_TRUE(p.ok()) << p.pipeline.firstError();

    EXPECT_GT(countOp(p.root(), PhysicalOperatorType::PhysicalSeqScan), 0);
    EXPECT_GT(countOp(p.root(), PhysicalOperatorType::PhysicalFilter), 0);
    EXPECT_GT(countOp(p.root(), PhysicalOperatorType::PhysicalProject), 0);
    EXPECT_GT(countOp(p.root(), PhysicalOperatorType::PhysicalAggregate), 0);
    EXPECT_GT(countOp(p.root(), PhysicalOperatorType::PhysicalSort), 0);
    EXPECT_GT(countOp(p.root(), PhysicalOperatorType::PhysicalLimit), 0);
    EXPECT_EQ(countOp(p.root(), PhysicalOperatorType::PhysicalHashJoin) +
                  countOp(p.root(), PhysicalOperatorType::PhysicalNestedLoopJoin),
              1);
}

TEST(PhysicalPlanner, EveryPhysicalNodePointsBackAtItsLogicalNode) {
    // Provenance: the UI has to be able to line the two plans up.
    Planned p = planSql(
        "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE u.age > 25");
    ASSERT_TRUE(p.ok());

    // Collect the logical plan's node IDs.
    std::vector<NodeId> logicalIds;
    std::function<void(const PlanNode&)> walk = [&](const PlanNode& n) {
        logicalIds.push_back(n.id);
        for (const auto& c : n.children) walk(*c);
    };
    walk(p.logical.optimizedPlan->root());

    forEach(p.root(), [&](const PhysicalNode& n) {
        EXPECT_NE(std::find(logicalIds.begin(), logicalIds.end(), n.logicalId),
                  logicalIds.end())
            << n.label() << " claims logical node #" << n.logicalId
            << ", which is not in the logical plan";
        EXPECT_EQ(logicalCounterpart(n.op), [&] {
            // The logical operator the physical node claims to implement must be
            // the kind its logical counterpart actually is.
            LogicalOperatorType found = LogicalOperatorType::LogicalScan;
            std::function<void(const PlanNode&)> f = [&](const PlanNode& ln) {
                if (ln.id == n.logicalId) found = ln.op;
                for (const auto& c : ln.children) f(*c);
            };
            f(p.logical.optimizedPlan->root());
            return found;
        }()) << n.label();
    });
}

TEST(PhysicalPlanner, PhysicalNodeIdsAreUnique) {
    Planned p = planSql(
        "SELECT u.name, o.amount, pr.name FROM users u JOIN orders o ON u.id = o.user_id "
        "JOIN products pr ON pr.id = o.product_id WHERE u.age > 30");
    ASSERT_TRUE(p.ok());
    std::vector<uint32_t> ids;
    forEach(p.root(), [&](const PhysicalNode& n) { ids.push_back(n.id); });
    std::sort(ids.begin(), ids.end());
    EXPECT_EQ(std::adjacent_find(ids.begin(), ids.end()), ids.end()) << "duplicate physical id";
}

TEST(PhysicalPlanner, OutputSchemaIsCarriedOverUnchanged) {
    Planned p = planSql("SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id");
    ASSERT_TRUE(p.ok());
    EXPECT_EQ(p.root().outputSchema.toString(),
              p.logical.optimizedPlan->root().outputSchema.toString());
}

// ------------------------------------------- cost-based operator selection ----

TEST(PhysicalPlanner, BothJoinCandidatesAreGeneratedAndTheLoserIsRecorded) {
    Planned p = planSql("SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id");
    ASSERT_TRUE(p.ok());

    const PhysicalNode* join = find(p.root(), PhysicalOperatorType::PhysicalHashJoin);
    if (!join) join = find(p.root(), PhysicalOperatorType::PhysicalNestedLoopJoin);
    ASSERT_NE(join, nullptr);

    // Selecting one of two candidates is only explainable if the other survives.
    ASSERT_EQ(join->rejected.size(), 1u);
    EXPECT_NE(join->rejected[0].type, join->op);
    EXPECT_GT(join->rejected[0].cost.total, 0.0);
    EXPECT_FALSE(join->rejected[0].reason.empty());
}

TEST(PhysicalPlanner, HashJoinIsSelectedWhenBothInputsAreLarge) {
    // users (100,000) joined to orders (1,000,000): the nested loop would re-read
    // a million rows a hundred thousand times.
    Planned p = planSql("SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id");
    ASSERT_TRUE(p.ok());

    const PhysicalNode* hash = find(p.root(), PhysicalOperatorType::PhysicalHashJoin);
    ASSERT_NE(hash, nullptr) << "expected a hash join for two large inputs";
    ASSERT_EQ(hash->rejected.size(), 1u);
    EXPECT_EQ(hash->rejected[0].type, PhysicalOperatorType::PhysicalNestedLoopJoin);
    EXPECT_LT(hash->cost.total, hash->rejected[0].cost.total)
        << "the selection must follow the costs, not a preference";
}

TEST(PhysicalPlanner, NestedLoopJoinIsSelectedWhenOneInputIsASingleRow) {
    // `u.id = 42` estimates one row, so the nested loop reads orders exactly once
    // — the same as the hash join — and pays no build cost.
    Planned p = planSql(
        "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE u.id = 42");
    ASSERT_TRUE(p.ok());

    const PhysicalNode* nl = find(p.root(), PhysicalOperatorType::PhysicalNestedLoopJoin);
    ASSERT_NE(nl, nullptr) << "expected a nested loop join for a one-row outer side";
    ASSERT_EQ(nl->rejected.size(), 1u);
    EXPECT_EQ(nl->rejected[0].type, PhysicalOperatorType::PhysicalHashJoin);
    EXPECT_LT(nl->cost.total, nl->rejected[0].cost.total);
}

TEST(PhysicalPlanner, SelectionFollowsTheCostModelRatherThanAHardcodedPreference) {
    // The same query, planned twice with different constants. Making the hash build
    // ruinously expensive must flip the choice. If "hash is better" were written
    // into the code instead of derived, this could not happen.
    const char* sql = "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id";

    CostModelConfig cheapHash;
    Planned withCheapHash = planSql(sql, nullptr, cheapHash);
    ASSERT_TRUE(withCheapHash.ok());
    EXPECT_NE(find(withCheapHash.root(), PhysicalOperatorType::PhysicalHashJoin), nullptr);

    CostModelConfig absurdHash;
    absurdHash.hashBuildCostPerRow = 1e6;
    absurdHash.hashProbeCostPerRow = 1e6;
    Planned withAbsurdHash = planSql(sql, nullptr, absurdHash);
    ASSERT_TRUE(withAbsurdHash.ok());
    EXPECT_NE(find(withAbsurdHash.root(), PhysicalOperatorType::PhysicalNestedLoopJoin), nullptr)
        << "with an absurd hash cost the nested loop must win";
}

TEST(PhysicalPlanner, HashJoinBuildsOnTheSmallerInput) {
    Planned p = planSql("SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id");
    ASSERT_TRUE(p.ok());
    const PhysicalNode* hash = find(p.root(), PhysicalOperatorType::PhysicalHashJoin);
    ASSERT_NE(hash, nullptr);
    ASSERT_EQ(hash->children.size(), 2u);

    const double buildRows = hash->buildOnRight ? hash->children[1]->cardinality.rows
                                                : hash->children[0]->cardinality.rows;
    const double probeRows = hash->buildOnRight ? hash->children[0]->cardinality.rows
                                                : hash->children[1]->cardinality.rows;
    EXPECT_LE(buildRows, probeRows) << "the build side must be the smaller input";
}

TEST(PhysicalPlanner, NestedLoopDrivesTheLoopFromTheSmallerInput) {
    Planned p = planSql(
        "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE u.id = 42");
    ASSERT_TRUE(p.ok());
    const PhysicalNode* nl = find(p.root(), PhysicalOperatorType::PhysicalNestedLoopJoin);
    ASSERT_NE(nl, nullptr);
    const double outerRows = nl->rightIsOuter ? nl->children[1]->cardinality.rows
                                              : nl->children[0]->cardinality.rows;
    const double innerRows = nl->rightIsOuter ? nl->children[0]->cardinality.rows
                                              : nl->children[1]->cardinality.rows;
    EXPECT_LE(outerRows, innerRows)
        << "the outer row count multiplies the inner cost, so the outer must be smaller";
}

TEST(PhysicalPlanner, TieBreakingIsATotalOrderAndDeterministic) {
    // Equal costs must resolve by operator name, so the outcome cannot depend on
    // generation order.
    const CostEstimate same(10.0, 100.0);
    EXPECT_TRUE(PhysicalPlanner::cheaper(PhysicalOperatorType::PhysicalHashJoin, same,
                                         PhysicalOperatorType::PhysicalNestedLoopJoin, same));
    EXPECT_FALSE(PhysicalPlanner::cheaper(PhysicalOperatorType::PhysicalNestedLoopJoin, same,
                                          PhysicalOperatorType::PhysicalHashJoin, same));

    // Total cost dominates startup cost.
    const CostEstimate lowTotalHighStartup(90.0, 100.0);
    const CostEstimate highTotalLowStartup(0.0, 200.0);
    EXPECT_TRUE(PhysicalPlanner::cheaper(PhysicalOperatorType::PhysicalHashJoin,
                                         lowTotalHighStartup,
                                         PhysicalOperatorType::PhysicalHashJoin,
                                         highTotalLowStartup));

    // Startup breaks a total-cost tie.
    const CostEstimate a(10.0, 100.0);
    const CostEstimate b(20.0, 100.0);
    EXPECT_TRUE(PhysicalPlanner::cheaper(PhysicalOperatorType::PhysicalHashJoin, a,
                                         PhysicalOperatorType::PhysicalHashJoin, b));
}

TEST(PhysicalPlanner, PlanningTheSameQueryTwiceGivesIdenticalOutput) {
    const char* sql =
        "SELECT u.name, o.amount, pr.name FROM users u JOIN orders o ON u.id = o.user_id "
        "JOIN products pr ON pr.id = o.product_id WHERE u.age > 30 ORDER BY o.amount LIMIT 20";
    const std::string first  = physicalPlanToJson(planSql(sql).root());
    for (int i = 0; i < 5; ++i) {
        EXPECT_EQ(physicalPlanToJson(planSql(sql).root()), first)
            << "run " << i << " differed";
    }
}

// ------------------------------------------------------------ cumulative cost --

TEST(PhysicalPlanner, CostIsCumulativeAndIncreasesUpTheTree) {
    Planned p = planSql(
        "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE u.age > 25 AND o.amount > 100");
    ASSERT_TRUE(p.ok());
    forEach(p.root(), [](const PhysicalNode& n) {
        for (const auto& child : n.children) {
            EXPECT_GE(n.cost.total, child->cost.total)
                << n.label() << " costs less than its child " << child->label();
        }
        EXPECT_GE(n.operatorOnlyCost(), -1e-9)
            << n.label() << " has a negative self cost";
        EXPECT_TRUE(std::isfinite(n.cost.total)) << n.label();
        EXPECT_LE(n.cost.startup, n.cost.total + 1e-9) << n.label();
    });
}

TEST(PhysicalPlanner, EveryNodeCarriesACostBreakdownThatSumsCorrectly) {
    Planned p = planSql(
        "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE u.age > 25");
    ASSERT_TRUE(p.ok());
    forEach(p.root(), [](const PhysicalNode& n) {
        EXPECT_FALSE(n.costComponents.empty()) << n.label() << " has no breakdown";
        double sum = 0.0;
        for (const auto& c : n.costComponents) sum += c.value;
        // The components account for the node's total cost. A hash join's
        // components are the build/probe split, which sums to the total; every
        // other operator sums child + its own work.
        EXPECT_NEAR(sum, n.cost.total, std::max(1.0, n.cost.total * 1e-6))
            << n.label() << ": components sum to " << sum << " but total is " << n.cost.total;
    });
}

TEST(PhysicalPlanner, CostBreakdownRendersTheFiguresItClaims) {
    Planned p = planSql("SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id");
    ASSERT_TRUE(p.ok());
    const PhysicalNode* join = find(p.root(), PhysicalOperatorType::PhysicalHashJoin);
    ASSERT_NE(join, nullptr);
    const std::string out = renderCostBreakdown(*join);
    EXPECT_NE(out.find("Input rows"), std::string::npos);
    EXPECT_NE(out.find("Estimated output rows"), std::string::npos);
    EXPECT_NE(out.find("Cost components"), std::string::npos);
    EXPECT_NE(out.find("hash build"), std::string::npos);
    EXPECT_NE(out.find("Cumulative plan cost"), std::string::npos);
    EXPECT_NE(out.find("Rejected alternatives"), std::string::npos);
    EXPECT_NE(out.find("PhysicalNestedLoopJoin"), std::string::npos);
}

// ---------------------------------------------------------------- events -----

TEST(PhysicalPlanner, EmitsOneSelectionEventPerJoinWithBothCandidateCosts) {
    Planned p = planSql(
        "SELECT u.name, o.amount, pr.name FROM users u JOIN orders o ON u.id = o.user_id "
        "JOIN products pr ON pr.id = o.product_id");
    ASSERT_TRUE(p.ok());
    ASSERT_EQ(p.physical.events.size(), 2u) << "two joins, two decisions";

    for (const auto& e : p.physical.events) {
        EXPECT_EQ(e.ruleName, "PhysicalOperatorSelection");
        EXPECT_EQ(e.outcome, EventOutcome::PhysicalOperatorSelected);
        EXPECT_GT(e.sequence, 0);
        EXPECT_FALSE(e.before.empty());
        EXPECT_FALSE(e.after.empty());
        // Both candidates named, with their costs, so the choice is checkable.
        EXPECT_NE(e.reason.find("PhysicalHashJoin"), std::string::npos);
        EXPECT_NE(e.reason.find("PhysicalNestedLoopJoin"), std::string::npos);
        // And the estimate-not-measurement caveat is not optional.
        EXPECT_NE(e.reason.find("ESTIMATES"), std::string::npos);
        EXPECT_NE(e.reason.find("no execution has taken place"), std::string::npos);
        ASSERT_TRUE(e.costImpact.has_value());
        EXPECT_TRUE(e.costImpact->costBefore.has_value());
        EXPECT_TRUE(e.costImpact->costAfter.has_value());
        EXPECT_LE(*e.costImpact->costAfter, *e.costImpact->costBefore)
            << "the selected candidate must be the cheaper one";
    }
}

TEST(PhysicalPlanner, NoJoinMeansNoSelectionEvent) {
    Planned p = planSql("SELECT u.name FROM users u WHERE u.age > 30");
    ASSERT_TRUE(p.ok());
    EXPECT_TRUE(p.physical.events.empty())
        << "a plan with no choice to make must not report having made one";
}

// ----------------------------------------------------- missing statistics -----

TEST(PhysicalPlanner, PlansSuccessfullyWithNoStatisticsAtAllAndFlagsIt) {
    // The normal state of a database that has never been ANALYZEd. It must plan,
    // not crash, and it must say the estimates are not trustworthy.
    Planned p = planSql("SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id",
                        std::make_shared<EmptyStatisticsCatalog>());
    ASSERT_TRUE(p.ok());
    EXPECT_TRUE(p.physical.anyDefaultedEstimate)
        << "with no statistics, the plan must be flagged as resting on defaults";
    forEach(p.root(), [](const PhysicalNode& n) {
        EXPECT_TRUE(std::isfinite(n.cost.total)) << n.label();
        EXPECT_GE(n.cardinality.rows, 1.0) << n.label();
    });
}

TEST(PhysicalPlanner, FullStatisticsProduceAnUnflaggedPlan) {
    Planned p = planSql("SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id");
    ASSERT_TRUE(p.ok());
    EXPECT_FALSE(p.physical.anyDefaultedEstimate)
        << "users and orders are fully covered by the fixture statistics";
}

TEST(PhysicalPlanner, PartialStatisticsAreFlaggedWithoutFailing) {
    // accounts has a row count and no column statistics.
    Planned p = planSql("SELECT a.name FROM accounts a WHERE a.balance > 100");
    ASSERT_TRUE(p.ok());
    EXPECT_TRUE(p.physical.anyDefaultedEstimate);
}

// ------------------------------------------- join ordering uses this model ----

TEST(PhysicalPlanner, JoinOrderingIsRankedByTheRealCostModel) {
    // The Milestone 5 seam, filled. With real statistics the optimizer reports its
    // costs as real, and the estimator that ranked the order is the same class the
    // physical planner uses.
    Planned p = planSql(
        "SELECT u.name, o.amount, pr.name FROM orders o JOIN products pr ON pr.id = o.product_id "
        "JOIN users u ON u.id = o.user_id WHERE u.age > 80");
    ASSERT_TRUE(p.ok());
    EXPECT_TRUE(p.logical.costEstimatesAreReal);
    EXPECT_NE(p.logical.costEstimatorName.find("StatisticsCostEstimator"), std::string::npos);
}

TEST(PhysicalPlanner, RealCardinalitiesChangeTheChosenJoinOrder) {
    // `u.age > 80` leaves about 13,900 of 100,000 users, so joining users to orders
    // first keeps the intermediate far smaller than joining orders to products
    // first. Under a statistics-free estimator this decision is not available at
    // all, which is exactly what Milestone 6 adds.
    Planned withStats = planSql(
        "SELECT u.name, o.amount, pr.name FROM orders o JOIN products pr ON pr.id = o.product_id "
        "JOIN users u ON u.id = o.user_id WHERE u.age > 80");
    ASSERT_TRUE(withStats.ok());

    // The top join in the chosen order should combine the users-side subtree with
    // products, i.e. the smaller intermediate is built first.
    const PhysicalNode& root = withStats.root();
    const PhysicalNode* topJoin = nullptr;
    forEach(root, [&](const PhysicalNode& n) {
        if ((n.op == PhysicalOperatorType::PhysicalHashJoin ||
             n.op == PhysicalOperatorType::PhysicalNestedLoopJoin) &&
            topJoin == nullptr) {
            topJoin = &n;
        }
    });
    ASSERT_NE(topJoin, nullptr);
    ASSERT_EQ(topJoin->children.size(), 2u);
    // Whichever side holds two relations is the intermediate; it must be the one
    // that contains the filtered users relation.
    const PhysicalNode* intermediate = nullptr;
    for (const auto& c : topJoin->children) {
        if (c->op == PhysicalOperatorType::PhysicalHashJoin ||
            c->op == PhysicalOperatorType::PhysicalNestedLoopJoin) {
            intermediate = c.get();
        }
    }
    ASSERT_NE(intermediate, nullptr) << "expected a two-level join tree";
    EXPECT_LT(intermediate->cardinality.rows, 1000000.0)
        << "the first join should produce fewer rows than orders itself has; "
           "joining products first would not";
}

TEST(PhysicalPlanner, TheEstimatorUsedForOrderingAgreesWithThePhysicalChoice) {
    // One cost calculation, not two: the enumerator ranks a join by its cheapest
    // physical implementation, so the algorithm it assumed must be the algorithm
    // the planner picks.
    auto stats = std::make_shared<InMemoryStatisticsCatalog>(
        InMemoryStatisticsCatalog::sampleStatistics());
    StatisticsCostEstimator est(stats);

    const CostEstimate cheap(0.0, 100.0);
    const CostEstimate dear(0.0, 22500.0);

    // Two large inputs: hash preferred.
    const auto large = est.chooseJoinAlgorithm(dear, 100000.0, dear, 1000000.0, 1000000.0);
    EXPECT_TRUE(large.preferHash);
    EXPECT_LE(large.hashCost.total, large.nestedLoopCost.total);

    // One-row outer: nested loop preferred.
    const auto tiny = est.chooseJoinAlgorithm(cheap, 1.0, dear, 1000000.0, 12.0);
    EXPECT_FALSE(tiny.preferHash);
    EXPECT_LT(tiny.nestedLoopCost.total, tiny.hashCost.total);
}

TEST(PhysicalPlanner, RulesFromEarlierMilestonesStillApplyUnderTheRealCostModel) {
    // Pushdown and pruning must still fire: swapping the estimator changes ranking,
    // not rewriting.
    Planned p = planSql(
        "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE u.age > 25 AND o.amount > 100");
    ASSERT_TRUE(p.ok());
    EXPECT_FALSE(p.logical.fellBack);
    EXPECT_TRUE(p.logical.validationErrors.empty());

    // Both filters pushed to sit directly above their scans.
    int filtersAboveScans = 0;
    forEach(p.root(), [&](const PhysicalNode& n) {
        if (n.op == PhysicalOperatorType::PhysicalFilter && n.children.size() == 1 &&
            n.children[0]->op == PhysicalOperatorType::PhysicalSeqScan) {
            filtersAboveScans++;
        }
    });
    EXPECT_EQ(filtersAboveScans, 2) << "predicate pushdown must still be working";
    // And pruning still inserts narrowing projections.
    EXPECT_GT(countOp(p.root(), PhysicalOperatorType::PhysicalProject), 1);
}

// ------------------------------------------------------------------- JSON -----

TEST(PhysicalPlanner, JsonCarriesConfidenceAndCallsCostsCostUnits) {
    Planned p = planSql("SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id");
    ASSERT_TRUE(p.ok());
    const std::string json = physicalPlanResultToJson(p.physical, *p.stats);

    EXPECT_NE(json.find("\"confidence\""), std::string::npos);
    EXPECT_NE(json.find("from statistics"), std::string::npos);
    EXPECT_NE(json.find("cost units"), std::string::npos);
    EXPECT_NE(json.find("not comparable across systems"), std::string::npos);
    EXPECT_NE(json.find("\"costBreakdown\""), std::string::npos);
    EXPECT_NE(json.find("\"rejectedAlternatives\""), std::string::npos);
    EXPECT_NE(json.find("\"logicalNodeId\""), std::string::npos);
    EXPECT_NE(json.find("\"operatorSelectionEvents\""), std::string::npos);
    // The cost figures must never be presented as time.
    EXPECT_EQ(json.find("milliseconds"), std::string::npos);
    EXPECT_EQ(json.find("\"seconds\""), std::string::npos);
}

TEST(PhysicalPlanner, CloneIsADeepCopy) {
    Planned p = planSql("SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id");
    ASSERT_TRUE(p.ok());
    const PhysicalPlanPtr copy = p.physical.plan->clone();
    ASSERT_NE(copy, nullptr);
    EXPECT_EQ(copy->nodeCount(), p.physical.plan->nodeCount());
    EXPECT_EQ(physicalPlanToJson(copy->root()), physicalPlanToJson(p.root()));
    // Distinct objects, not aliases.
    EXPECT_NE(&copy->root(), &p.root());
}

TEST(PhysicalPlanner, RenderShowsRowsCostsAndTheOperatorItself) {
    Planned p = planSql(
        "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE u.age > 25");
    ASSERT_TRUE(p.ok());
    PhysicalPrintOptions opts;
    opts.showBreakdown  = true;
    opts.showRejected   = true;
    opts.showConfidence = true;
    const std::string out = renderPhysicalPlan(p.root(), opts);
    EXPECT_NE(out.find("PhysicalSeqScan"), std::string::npos);
    EXPECT_NE(out.find("rows="), std::string::npos);
    EXPECT_NE(out.find("cost="), std::string::npos);
    EXPECT_NE(out.find("from statistics"), std::string::npos);
    EXPECT_NE(out.find("rejected"), std::string::npos);
}

// ------------------------------------------- gaps found by mutation testing ----
//
// The three tests below exist because mutation testing showed the suite could not
// tell the difference between the code and a broken version of it. Each names the
// mutation it closes.

TEST(PhysicalPlanner, JoinOrderingIsCostedByTheCHEAPERAlgorithmNotAlwaysHash) {
    // Mutation: `estimateJoin` returning `choice.hashCost` instead of
    // `choice.chosen()` survived the whole suite.
    //
    // That mutation breaks the central design claim of this milestone — that there
    // is ONE cost calculation, and join ordering ranks a join by the cost of its
    // best physical implementation. With it, the enumerator would rank orders by
    // hash-join cost even where a nested loop is cheaper, so the order chosen and
    // the operators later selected would disagree.
    auto stats = std::make_shared<InMemoryStatisticsCatalog>(
        InMemoryStatisticsCatalog::sampleStatistics());
    StatisticsCostEstimator est(stats);

    PipelineResult pipeline =
        runPipeline("SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id");
    ASSERT_TRUE(pipeline.ok()) << pipeline.firstError();
    est.setRelationNames(CardinalityEstimator::collectRelationNames(pipeline.plan->root()));

    const PlanNode* join = nullptr;
    std::function<void(const PlanNode&)> findJoin = [&](const PlanNode& n) {
        if (n.op == LogicalOperatorType::LogicalJoin) join = &n;
        for (const auto& c : n.children) findJoin(*c);
    };
    findJoin(pipeline.plan->root());
    ASSERT_NE(join, nullptr);

    JoinCostInput in;
    in.leftRelations  = join->children[0]->relations;
    in.rightRelations = join->children[1]->relations;
    in.conditions     = {join->predicate.get()};

    // A one-row left input, where the nested loop is the cheaper implementation.
    PlanEstimates tiny;
    tiny.estimatedRows = 1.0;
    tiny.startupCost   = 0.0;
    tiny.totalCost     = 2250.0;
    PlanEstimates large;
    large.estimatedRows = 1000000.0;
    large.startupCost   = 0.0;
    large.totalCost     = 22500.0;

    const auto choice = est.chooseJoinAlgorithm(CostEstimate(0.0, 2250.0), 1.0,
                                                CostEstimate(0.0, 22500.0), 1000000.0, 12.5);
    ASSERT_FALSE(choice.preferHash) << "fixture check: the nested loop should win here";

    const PlanEstimates costed = est.estimateJoin(in, tiny, large);
    ASSERT_TRUE(costed.totalCost.has_value());
    EXPECT_NEAR(*costed.totalCost, choice.nestedLoopCost.total, 1e-6)
        << "join ordering must be costed by the cheaper algorithm";
    EXPECT_LT(*costed.totalCost, choice.hashCost.total)
        << "if this is the hash cost, ordering and operator selection disagree";
}

TEST(PhysicalPlanner, TheEstimatorChoosesTheBuildSideByInputSizeInBothDirections) {
    // Mutation: flipping `buildOnRight` in the estimator survived, because no test
    // asserted the build side there — only in the planner. The build side is what
    // has to fit in memory, so getting it backwards is a real mistake.
    auto stats = std::make_shared<InMemoryStatisticsCatalog>(
        InMemoryStatisticsCatalog::sampleStatistics());
    StatisticsCostEstimator est(stats);

    const CostEstimate small(0.0, 100.0);
    const CostEstimate large(0.0, 22500.0);

    const auto rightSmaller = est.chooseJoinAlgorithm(large, 1000000.0, small, 2000.0, 5000.0);
    EXPECT_TRUE(rightSmaller.buildOnRight) << "the right input is the smaller one";

    const auto leftSmaller = est.chooseJoinAlgorithm(small, 2000.0, large, 1000000.0, 5000.0);
    EXPECT_FALSE(leftSmaller.buildOnRight) << "the left input is the smaller one";

    // Equal sizes must resolve deterministically rather than by luck.
    const auto tied = est.chooseJoinAlgorithm(small, 1000.0, small, 1000.0, 1000.0);
    EXPECT_TRUE(tied.buildOnRight) << "documented tie-break: build on the right";
}

TEST(PhysicalPlanner, NestedLoopTriesBothOrientationsNotJustLeftOuter) {
    // Mutation: forcing the left input to be the outer side survived, because every
    // existing test happened to have the small relation on the left. The outer row
    // count multiplies the inner side's total cost, so choosing the wrong side is
    // the difference between one inner scan and a million.
    //
    // Planned WITHOUT join reordering, so the child order is the written order and
    // the small relation is genuinely on the right.
    auto stats = std::make_shared<InMemoryStatisticsCatalog>(
        InMemoryStatisticsCatalog::sampleStatistics());

    PipelineResult pipeline = runPipeline(
        "SELECT u.name, o.amount FROM orders o JOIN users u ON u.id = o.user_id "
        "WHERE u.id = 42");
    ASSERT_TRUE(pipeline.ok()) << pipeline.firstError();

    auto estimator = std::make_shared<StatisticsCostEstimator>(stats);
    estimator->setRelationNames(
        CardinalityEstimator::collectRelationNames(pipeline.plan->root()));

    // Pushdown only: the filter reaches `users`, but the join keeps its written
    // child order.
    Optimizer opt;
    opt.addRule(std::make_unique<PredicatePushdown>());
    const OptimizationResult logical = opt.optimize(*pipeline.plan);

    PhysicalPlanner planner(*estimator);
    PhysicalPlanner::Result physical = planner.plan(*logical.optimizedPlan);
    ASSERT_NE(physical.plan, nullptr);

    const PhysicalNode* nl = find(physical.plan->root(),
                                 PhysicalOperatorType::PhysicalNestedLoopJoin);
    ASSERT_NE(nl, nullptr) << "expected a nested loop join with a one-row input";
    ASSERT_EQ(nl->children.size(), 2u);
    ASSERT_GT(nl->children[0]->cardinality.rows, nl->children[1]->cardinality.rows)
        << "fixture check: the small relation must be on the RIGHT for this test to bite";
    EXPECT_TRUE(nl->rightIsOuter)
        << "the smaller (right) input must drive the loop; left="
        << nl->children[0]->cardinality.rows << " right=" << nl->children[1]->cardinality.rows;
}

// ------------------------------------------------- plan-level cost invariants ---
//
// These are properties of a whole plan rather than of one operator, which is why they
// live here and not in cost_model_test.cpp. The Milestone 9 cross-stage audit found
// the first of them by asserting plain monotonicity and flagging two queries; the
// model was right and the assertion was wrong, and the fix was to state the property
// precisely rather than to relax it.

namespace {

/// Visit every node of a physical plan.
void forEachNode(const PhysicalNode& n, const std::function<void(const PhysicalNode&)>& f) {
    f(n);
    for (const auto& c : n.children) forEachNode(*c, f);
}

}  // namespace

TEST(PhysicalPlanner, CostIsMonotonicUpTheTreeExceptThroughALimit) {
    // A parent does the child's work and then its own, so it cannot cost less —
    // unless it can stop the child early, which only LIMIT can do.
    for (const char* sql : {
             "SELECT name FROM users WHERE age > 30",
             "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id "
             "WHERE u.age > 25",
             "SELECT u.city, COUNT(*) FROM users u GROUP BY u.city",
             "SELECT name FROM users ORDER BY age",
         }) {
        const Planned p = planSql(sql);
        ASSERT_TRUE(p.ok()) << sql;

        forEachNode(p.root(), [&](const PhysicalNode& node) {
            for (const auto& child : node.children) {
                EXPECT_GE(node.cost.total, child->cost.total - 1e-9)
                    << sql << ": " << toString(node.op) << " costs less than "
                    << toString(child->op);
            }
        });
    }
}

TEST(PhysicalPlanner, ALimitCostsBetweenItsChildsStartupAndItsChildsTotal) {
    // The interval, stated exactly. The child's startup is unavoidable — a sort has
    // to finish sorting before the first row exists — and running the child to
    // completion is the most a limit could ever cost.
    const Planned p = planSql("SELECT name, age FROM users ORDER BY age DESC LIMIT 10");
    ASSERT_TRUE(p.ok());

    const PhysicalNode* limit = find(p.root(), PhysicalOperatorType::PhysicalLimit);
    ASSERT_NE(limit, nullptr);
    ASSERT_EQ(limit->children.size(), 1u);
    const PhysicalNode& child = *limit->children[0];

    EXPECT_GE(limit->cost.total, child.cost.startup - 1e-9)
        << "a limit cannot avoid the work its child must do before emitting a row";
    EXPECT_LE(limit->cost.total, child.cost.total + 1e-9)
        << "a limit cannot cost more than running its child to completion";
}

TEST(PhysicalPlanner, OnlyALimitReportsANegativeOwnCost) {
    // `operatorOnlyCost` is cumulative minus the children's, so a LIMIT that stops
    // its child early reports a negative number — and that number is informative: it
    // is the work avoided. Any OTHER operator going negative would mean the cost
    // model had lost track of a child's contribution, which is the bug this pins.
    for (const char* sql : {
             "SELECT name FROM users",
             "SELECT name FROM users WHERE age > 30",
             "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id",
             "SELECT u.city, COUNT(*) FROM users u JOIN orders o ON u.id = o.user_id "
             "GROUP BY u.city ORDER BY u.city LIMIT 5",
         }) {
        const Planned p = planSql(sql);
        ASSERT_TRUE(p.ok()) << sql;

        forEachNode(p.root(), [&](const PhysicalNode& node) {
            if (node.op == PhysicalOperatorType::PhysicalLimit) return;
            EXPECT_GE(node.operatorOnlyCost(), -1e-6)
                << sql << ": " << toString(node.op) << " has a negative own cost";
        });
    }
}

TEST(PhysicalPlanner, StartupNeverExceedsTotalAnywhereInAPlan) {
    for (const char* sql : {
             "SELECT u.city, COUNT(*) FROM users u JOIN orders o ON u.id = o.user_id "
             "WHERE o.amount > 10 GROUP BY u.city ORDER BY u.city LIMIT 5",
             "SELECT a.name FROM users a JOIN users b ON a.id = b.id",
         }) {
        const Planned p = planSql(sql);
        ASSERT_TRUE(p.ok()) << sql;
        forEachNode(p.root(), [&](const PhysicalNode& node) {
            EXPECT_LE(node.cost.startup, node.cost.total + 1e-9)
                << sql << ": " << toString(node.op);
            EXPECT_GE(node.cardinality.rows, 1.0 - 1e-9)
                << sql << ": " << toString(node.op) << " estimates fewer than one row";
        });
    }
}
