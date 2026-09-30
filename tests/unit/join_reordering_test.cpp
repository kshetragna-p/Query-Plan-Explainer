// The JoinReordering rule inside the full optimizer: interaction with the earlier
// rules, condition preservation, determinism, events, and equivalence of results.

#include <gtest/gtest.h>

#include "json/serialize_optimizer.hpp"
#include "opt/rules/join_reordering.hpp"
#include "opt_helpers.hpp"

using namespace qpe;
using namespace qpe::test;
using L = LogicalOperatorType;

namespace {
const Database kDb = sampleDatabase();

/// The query where the written order is suboptimal under the nominal estimator:
/// the filtered relation is joined last, so a different order is cheaper.
const char* kReorderable =
    "SELECT a.name FROM accounts a JOIN orders o ON a.id = o.user_id "
    "JOIN users u ON u.id = o.user_id WHERE u.age > 40";

void expectSound(const Optimized& o) {
    ASSERT_TRUE(o.pipeline.ok()) << o.pipeline.firstError();
    EXPECT_FALSE(o.result.fellBack);
    EXPECT_TRUE(o.result.validationErrors.empty());
    EXPECT_TRUE(o.result.reachedFixpoint);
    EXPECT_EQ(o.before().outputSchema.toString(), o.after().outputSchema.toString());
    // Every predicate still evaluated somewhere, exactly once.
    EXPECT_EQ(allConjuncts(o.before()), allConjuncts(o.after()));
    // And the same rows come out (as a multiset — reordering changes emission
    // order, which SQL does not promise without ORDER BY).
    auto before = queryResult(o.before(), kDb);
    auto after  = queryResult(o.after(), kDb);
    ASSERT_EQ(before.size(), after.size());
    std::sort(before.begin(), before.end());
    std::sort(after.begin(), after.end());
    EXPECT_EQ(before, after);
}

size_t joinCount(const PlanNode& root) {
    return findAll(root, L::LogicalJoin).size();
}
}  // namespace

// ------------------------------------------------------------- reordering ---

TEST(JoinReordering, ReordersWhenTheWrittenOrderIsSuboptimal) {
    auto o = optimizeSql(kReorderable);
    expectSound(o);
    EXPECT_EQ(o.result.count(EventOutcome::JoinReordered), 1u);
    // The filtered relation is no longer joined last.
    EXPECT_NE(printLogicalPlan(o.before()), printLogicalPlan(o.after()));
}

TEST(JoinReordering, LeavesAnAlreadyOptimalOrderAlone) {
    auto o = optimizeSql(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
        "JOIN products p ON o.product_id = p.id");
    expectSound(o);
    EXPECT_EQ(o.result.count(EventOutcome::JoinReordered), 0u)
        << "no event when the chosen order is the order already there";
}

TEST(JoinReordering, TwoRelationJoinIsNeverReordered) {
    // One join has only one logical order; A⋈B and B⋈A are the same plan here.
    auto o = optimizeSql("SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id");
    expectSound(o);
    EXPECT_EQ(o.result.count(EventOutcome::JoinReordered), 0u);
}

TEST(JoinReordering, JoinCountIsPreserved) {
    auto o = optimizeSql(kReorderable);
    expectSound(o);
    EXPECT_EQ(joinCount(o.after()), joinCount(o.before()));
}

TEST(JoinReordering, FourRelationQueryIsReorderedSoundly) {
    auto o = optimizeSql(
        "SELECT u.name, p.name FROM users u "
        "JOIN orders o ON u.id = o.user_id "
        "JOIN products p ON o.product_id = p.id "
        "JOIN accounts a ON a.id = u.id "
        "WHERE p.price > 5");
    expectSound(o);
    EXPECT_EQ(joinCount(o.after()), 3u);
}

TEST(JoinReordering, EveryJoinConditionSurvivesReordering) {
    auto o = optimizeSql(
        "SELECT u.name FROM accounts a JOIN orders o ON a.id = o.user_id "
        "JOIN users u ON u.id = o.user_id AND u.age > o.amount "
        "JOIN products p ON o.product_id = p.id WHERE u.age > 40");
    expectSound(o);   // includes the conjunct-multiset check
    // Specifically: the two-relation condition u.age > o.amount is still applied.
    bool found = false;
    forEachNode(o.after(), [&](const PlanNode& n) {
        if (n.op != L::LogicalJoin || !n.predicate) return;
        for (const auto& c : splitConjuncts(*n.predicate)) {
            if (boundExpressionToString(*c) == "(u.age > o.amount)") found = true;
        }
    });
    EXPECT_TRUE(found);
}

TEST(JoinReordering, ConditionsEndUpOnJoinsThatCanEvaluateThem) {
    // The real correctness requirement: every join's condition must be computable
    // from its own two inputs. The validator checks it for the whole plan too.
    auto o = optimizeSql(kReorderable);
    expectSound(o);
    forEachNode(o.after(), [&](const PlanNode& n) {
        if (n.op != L::LogicalJoin || !n.predicate) return;
        const Schema input = Schema::concat(n.children[0]->outputSchema,
                                            n.children[1]->outputSchema);
        EXPECT_TRUE(isComputableFrom(*n.predicate, input))
            << "join #" << n.id << " cannot evaluate " << boundExpressionToString(*n.predicate);
    });
}

TEST(JoinReordering, SingleRelationConjunctInAJoinConditionIsNotLost) {
    // Mutation testing found this gap: a conjunct in an ON clause that references
    // only ONE relation cannot be carried by any join in the rebuilt tree (it
    // connects nothing), so it has to be re-applied above the region. Predicate
    // pushdown normally moves such a conjunct away long before reordering sees
    // it, so only a hand-built plan reaches this path.
    PlanBuilder b(Catalog::sampleCatalog());
    b.declare(0, "users", "u");
    b.declare(1, "orders", "o");
    b.declare(2, "products", "p");
    auto inner = b.join(
        b.scan("users", 0, "u"), b.scan("orders", 1, "o"),
        PlanBuilder::and_(PlanBuilder::eq(b.col(0, "id"), b.col(1, "user_id")),
                          PlanBuilder::gt(b.col(0, "age"), PlanBuilder::lit(30))));
    auto outer = b.join(std::move(inner), b.scan("products", 2, "p"),
                        PlanBuilder::eq(b.col(1, "product_id"), b.col(2, "id")));
    const LogicalPlan plan = b.finish(b.project(std::move(outer), exprs(b.col(0, "name"))));

    // Reordering alone, so the single-relation conjunct really is still in the ON
    // clause when the rule runs.
    auto estimator = std::make_shared<NominalCostEstimator>();
    Optimizer opt;
    opt.addRule(std::make_unique<JoinReordering>(*estimator));
    const auto r = opt.optimize(plan);

    EXPECT_FALSE(r.fellBack) << (r.validationErrors.empty() ? "" : r.validationErrors[0]);
    EXPECT_TRUE(r.validationErrors.empty());
    // Nothing lost: the same conjuncts are evaluated before and after.
    EXPECT_EQ(allConjuncts(plan.root()), allConjuncts(r.optimizedPlan->root()));
    // And it still filters: same rows out.
    auto before = queryResult(plan.root(), kDb);
    auto after  = queryResult(r.optimizedPlan->root(), kDb);
    ASSERT_EQ(before.size(), after.size());
    std::sort(before.begin(), before.end());
    std::sort(after.begin(), after.end());
    EXPECT_EQ(before, after);
}

// ------------------------------------------------- interaction with M4 ---

TEST(JoinReordering, PushedDownFiltersTravelWithTheirRelation) {
    auto o = optimizeSql(kReorderable);
    expectSound(o);
    // The filter is still directly above the users scan after reordering.
    const PlanNode* f = filterAboveScan(o.after(), "u");
    ASSERT_NE(f, nullptr) << "reordering must not undo predicate pushdown";
    EXPECT_EQ(boundExpressionToString(*f->predicate), "(u.age > 40)");
}

TEST(JoinReordering, PrunedProjectionsSurviveReordering) {
    auto o = optimizeSql(kReorderable);
    expectSound(o);
    // Each relation still has its narrowing projection, with the same columns:
    // the required-column set is a union over all ancestors and does not depend
    // on join order.
    EXPECT_FALSE(prunedColumnsFor(o.after(), "u").empty());
    EXPECT_FALSE(prunedColumnsFor(o.after(), "o").empty());
    EXPECT_FALSE(prunedColumnsFor(o.after(), "a").empty());
}

TEST(JoinReordering, AllThreeRulesAreReportedInOrder) {
    auto o = optimizeSql(kReorderable);
    expectSound(o);
    EXPECT_EQ(o.result.rulesApplied,
              (std::vector<std::string>{"PredicatePushdown", "ProjectionPruning",
                                        "JoinOrderOptimization"}));
}

TEST(JoinReordering, OuterJoinRegionIsUntouched) {
    PlanBuilder b(Catalog::sampleCatalog());
    b.declare(0, "users", "u");
    b.declare(1, "orders", "o");
    b.declare(2, "products", "p");
    auto inner = b.join(b.scan("users", 0, "u"), b.scan("orders", 1, "o"),
                        PlanBuilder::eq(b.col(0, "id"), b.col(1, "user_id")));
    auto outer = b.join(std::move(inner), b.scan("products", 2, "p"),
                        PlanBuilder::eq(b.col(1, "product_id"), b.col(2, "id")),
                        JoinType::LeftOuter);
    const LogicalPlan plan = b.finish(b.project(std::move(outer), exprs(b.col(0, "name"))));

    const auto r = optimizePlan(plan);
    EXPECT_EQ(r.count(EventOutcome::JoinReordered), 0u)
        << "an outer join is never descended into, so its region is not reordered";
    EXPECT_TRUE(r.validationErrors.empty());
}

TEST(JoinReordering, DisconnectedGraphSaysSoRatherThanInventingACondition) {
    auto o = optimizeSql("SELECT u.name FROM users u JOIN accounts a ON TRUE");
    expectSound(o);
    // Two relations, so there is nothing to reorder — but the enumerator must not
    // have fabricated a join condition either.
    forEachNode(o.after(), [&](const PlanNode& n) {
        // Braces required: EXPECT_EQ expands to an if/else, so an unbraced `if`
        // here binds gtest's `else` to the wrong condition (-Wdangling-else).
        if (n.op == L::LogicalJoin) {
            EXPECT_EQ(n.predicate, nullptr);
        }
    });
}

TEST(JoinReordering, DisconnectedThreeRelationGraphStillProducesAValidPlan) {
    auto o = optimizeSql(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id JOIN accounts a ON TRUE");
    expectSound(o);
    EXPECT_TRUE(o.result.validationErrors.empty());
    EXPECT_EQ(joinCount(o.after()), 2u);
}

// ------------------------------------------------------------ determinism ---

TEST(JoinReordering, IsDeterministicAcrossRuns) {
    PlanPrintOptions ids;
    ids.showNodeIds = true;
    std::string first;
    for (int i = 0; i < 10; ++i) {
        auto o = optimizeSql(
            "SELECT u.name, p.name FROM users u JOIN orders o ON u.id = o.user_id "
            "JOIN products p ON o.product_id = p.id JOIN accounts a ON a.id = u.id "
            "WHERE p.price > 5 AND u.age > 30");
        ASSERT_TRUE(o.pipeline.ok());
        const std::string plan = printLogicalPlan(o.after(), ids);
        if (i == 0) first = plan;
        EXPECT_EQ(plan, first) << "run " << i << " produced a different plan";
    }
}

TEST(JoinReordering, IsIdempotent) {
    auto o = optimizeSql(kReorderable);
    expectSound(o);
    const auto again = optimizePlan(*o.result.optimizedPlan);
    PlanPrintOptions ids;
    ids.showNodeIds = true;
    EXPECT_EQ(printLogicalPlan(o.after(), ids),
              printLogicalPlan(again.optimizedPlan->root(), ids));
    EXPECT_EQ(again.count(EventOutcome::JoinReordered), 0u);
    EXPECT_EQ(again.optimizedPlan->nodeCount(), o.result.optimizedPlan->nodeCount());
}

TEST(JoinReordering, RepeatedOptimizationNeverGrowsThePlan) {
    auto o = optimizeSql(
        "SELECT u.name FROM accounts a JOIN orders o ON a.id = o.user_id "
        "JOIN users u ON u.id = o.user_id JOIN products p ON o.product_id = p.id "
        "WHERE u.age > 40");
    ASSERT_TRUE(o.pipeline.ok());
    size_t nodes = o.result.optimizedPlan->nodeCount();
    LogicalPlanPtr plan = o.result.optimizedPlan->clone();
    for (int i = 0; i < 5; ++i) {
        const auto r = optimizePlan(*plan);
        EXPECT_EQ(r.optimizedPlan->nodeCount(), nodes) << "grew on iteration " << i;
        EXPECT_EQ(r.count(EventOutcome::JoinReordered), 0u);
        plan = r.optimizedPlan->clone();
    }
}

TEST(JoinReordering, NodeIdsAreReusedNotChurned) {
    auto o = optimizeSql(kReorderable);
    expectSound(o);
    // The region had two joins; the rebuilt region reuses those two IDs rather
    // than minting new ones, so the before/after diff stays meaningful.
    std::set<NodeId> beforeJoins, afterJoins;
    for (const PlanNode* n : findAll(o.before(), L::LogicalJoin)) beforeJoins.insert(n->id);
    for (const PlanNode* n : findAll(o.after(), L::LogicalJoin)) afterJoins.insert(n->id);
    EXPECT_EQ(beforeJoins, afterJoins);
}

// ----------------------------------------------------------------- events ---

TEST(JoinReordering, EventNamesBothOrdersAndTheEstimator) {
    auto o = optimizeSql(kReorderable);
    expectSound(o);
    const OptimizationEvent* e = nullptr;
    for (const auto& ev : o.result.events) {
        if (ev.outcome == EventOutcome::JoinReordered) e = &ev;
    }
    ASSERT_NE(e, nullptr);
    EXPECT_EQ(e->ruleName, "JoinOrderOptimization");
    EXPECT_NE(e->before.find("join order"), std::string::npos);
    EXPECT_NE(e->after.find("join order"), std::string::npos);
    EXPECT_NE(e->before, e->after);
    EXPECT_NE(e->reason.find("dynamic programming"), std::string::npos);
    EXPECT_NE(e->reason.find("subsets solved"), std::string::npos);
    EXPECT_NE(e->reason.find("NominalCostEstimator"), std::string::npos);
    EXPECT_FALSE(e->costImpact.has_value()) << "no cost numbers until Milestone 6";
}

TEST(JoinReordering, EventDisclosesThatTheEstimatorIsAPlaceholder) {
    // Requirement from the milestone: do not imply a real cost saving.
    auto o = optimizeSql(kReorderable);
    expectSound(o);
    for (const auto& ev : o.result.events) {
        if (ev.outcome != EventOutcome::JoinReordered) continue;
        EXPECT_NE(ev.reason.find("PLACEHOLDER"), std::string::npos);
        EXPECT_NE(ev.reason.find("no cost saving is claimed"), std::string::npos);
    }
    EXPECT_FALSE(o.result.costEstimatesAreReal);
    EXPECT_FALSE(o.result.costEstimatorName.empty());
}

TEST(JoinReordering, RelationCapProducesABlockedEventAndKeepsThePlan) {
    auto p = runPipeline(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
        "JOIN products p ON o.product_id = p.id");
    ASSERT_TRUE(p.ok());
    Optimizer opt;
    JoinEnumerator::Options options;
    options.maxRelations = 2;
    auto estimator = std::make_shared<NominalCostEstimator>();
    opt.addRule(std::make_unique<JoinReordering>(*estimator, options));
    const auto r = opt.optimize(*p.plan);
    ASSERT_EQ(r.count(EventOutcome::Blocked), 1u);
    EXPECT_NE(r.events[0].reason.find("cap"), std::string::npos);
    EXPECT_NE(r.events[0].reason.find("O(3^n)"), std::string::npos);
    EXPECT_EQ(printLogicalPlan(r.optimizedPlan->root()), printLogicalPlan(p.plan->root()));
}

TEST(JoinReordering, TraceIsOffByDefaultAndOnWhenRequested) {
    auto p = runPipeline(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
        "JOIN products p ON o.product_id = p.id");
    ASSERT_TRUE(p.ok());

    Optimizer quiet = Optimizer::withDefaultRules();
    EXPECT_TRUE(quiet.optimize(*p.plan).trace.empty());

    Optimizer verbose = Optimizer::withDefaultRules();
    verbose.setCollectTrace(true);
    const auto r = verbose.optimize(*p.plan);
    EXPECT_FALSE(r.trace.empty());
    std::string joined;
    for (const auto& l : r.trace) joined += l + "\n";
    EXPECT_NE(joined.find("Join edges"), std::string::npos);
    EXPECT_NE(joined.find("Enumerating subsets"), std::string::npos);
    EXPECT_NE(joined.find("Selected:"), std::string::npos);
}

TEST(JoinReordering, JsonCarriesTheReorderingAndTheEstimatorHonesty) {
    auto o = optimizeSql(kReorderable);
    expectSound(o);
    const std::string doc = optimizationResultToJson(o.result, false);
    EXPECT_NE(doc.find(R"("outcome":"JoinReordered")"), std::string::npos);
    EXPECT_NE(doc.find(R"("rule":"JoinOrderOptimization")"), std::string::npos);
    EXPECT_NE(doc.find(R"("joinsReordered":1)"), std::string::npos);
    EXPECT_NE(doc.find(R"("costEstimatesAreReal":false)"), std::string::npos);
    EXPECT_NE(doc.find(R"("costImpact":null)"), std::string::npos);
}
