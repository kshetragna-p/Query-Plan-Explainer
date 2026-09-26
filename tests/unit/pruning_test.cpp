// Projection / column pruning: required-column analysis and projection insertion.
//
// The anti-optimization section is as important as the rest: pruning is the rule
// most likely to break a query silently, by dropping a column something above
// still needs. Those tests assert that required columns SURVIVE.

#include <gtest/gtest.h>

#include "opt_helpers.hpp"

using namespace qpe;
using namespace qpe::test;
using L = LogicalOperatorType;

namespace {
const Database kDb = sampleDatabase();

/// Post-conditions for any pruned plan. The output schema check is the critical
/// one: pruning must never change what the query returns.
void expectSound(const Optimized& o) {
    ASSERT_TRUE(o.pipeline.ok()) << o.pipeline.firstError();
    EXPECT_FALSE(o.result.fellBack);
    EXPECT_TRUE(o.result.validationErrors.empty());
    EXPECT_TRUE(o.result.reachedFixpoint);
    EXPECT_EQ(o.before().outputSchema.toString(), o.after().outputSchema.toString());
    EXPECT_EQ(allConjuncts(o.before()), allConjuncts(o.after()));
    EXPECT_TRUE(sameResults(o.before(), o.after(), kDb));
}

bool contains(const std::vector<std::string>& v, const std::string& s) {
    return std::find(v.begin(), v.end(), s) != v.end();
}
}  // namespace

// ============================================== required-column propagation ===

TEST(Pruning, JoinColumnsSurviveEvenThoughNotSelected) {
    // The milestone's Example 5. `u.id` and `o.user_id` are needed by the join
    // condition and must be kept although the query selects neither.
    auto o = pruningOnly("SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id");
    expectSound(o);
    const auto left  = prunedColumnsFor(o.after(), "u");
    const auto right = prunedColumnsFor(o.after(), "o");
    EXPECT_EQ(left,  (std::vector<std::string>{"u.id", "u.name"}));
    EXPECT_EQ(right, (std::vector<std::string>{"o.user_id"}));
}

TEST(Pruning, WhereColumnsSurvive) {
    auto o = pruningOnly(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id WHERE o.amount > 100");
    expectSound(o);
    const auto right = prunedColumnsFor(o.after(), "o");
    EXPECT_TRUE(contains(right, "o.user_id")) << "join column";
    EXPECT_TRUE(contains(right, "o.amount")) << "predicate column";
    EXPECT_FALSE(contains(right, "o.status"));
}

TEST(Pruning, OrderByColumnsSurviveEvenThoughNotSelected) {
    auto o = pruningOnly(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id ORDER BY u.age");
    expectSound(o);
    const auto left = prunedColumnsFor(o.after(), "u");
    EXPECT_TRUE(contains(left, "u.age")) << "ORDER BY column must be kept";
    EXPECT_TRUE(contains(left, "u.id"));
    EXPECT_TRUE(contains(left, "u.name"));
    EXPECT_FALSE(contains(left, "u.email"));
}

TEST(Pruning, GroupByColumnsSurvive) {
    auto o = pruningOnly(
        "SELECT u.city, COUNT(*) FROM users u JOIN orders o ON u.id = o.user_id GROUP BY u.city");
    expectSound(o);
    const auto left = prunedColumnsFor(o.after(), "u");
    EXPECT_TRUE(contains(left, "u.city")) << "grouping key must be kept";
    EXPECT_TRUE(contains(left, "u.id"));
    EXPECT_FALSE(contains(left, "u.name"));
}

TEST(Pruning, AggregateArgumentColumnsSurvive) {
    auto o = pruningOnly(
        "SELECT u.city, SUM(o.amount) FROM users u JOIN orders o ON u.id = o.user_id "
        "GROUP BY u.city");
    expectSound(o);
    const auto right = prunedColumnsFor(o.after(), "o");
    EXPECT_TRUE(contains(right, "o.amount")) << "aggregate argument must be kept";
    EXPECT_TRUE(contains(right, "o.user_id"));
    EXPECT_FALSE(contains(right, "o.status"));
}

TEST(Pruning, MultipleJoinConditionColumnsSurvive) {
    auto o = pruningOnly(
        "SELECT u.age FROM users u JOIN accounts a ON u.id = a.id AND u.name = a.name");
    expectSound(o);
    const auto left = prunedColumnsFor(o.after(), "u");
    EXPECT_TRUE(contains(left, "u.id"));
    EXPECT_TRUE(contains(left, "u.name"));
    EXPECT_TRUE(contains(left, "u.age"));
    EXPECT_EQ(prunedColumnsFor(o.after(), "a"), (std::vector<std::string>{"a.id", "a.name"}));
}

TEST(Pruning, ThreeWayJoinPrunesEachRelationIndependently) {
    auto o = pruningOnly(
        "SELECT u.name, a.balance FROM users u JOIN orders o ON u.id = o.user_id "
        "JOIN accounts a ON a.id = u.id WHERE o.status = 'paid'");
    expectSound(o);
    EXPECT_TRUE(contains(prunedColumnsFor(o.after(), "o"), "o.status"));
    EXPECT_TRUE(contains(prunedColumnsFor(o.after(), "a"), "a.balance"));
    EXPECT_FALSE(contains(prunedColumnsFor(o.after(), "a"), "a.name"));
}

TEST(Pruning, SelfJoinSidesArePrunedSeparately) {
    // Both sides are `orders`; only the relation ID distinguishes what each needs.
    auto o = pruningOnly(
        "SELECT o1.amount FROM orders o1 JOIN orders o2 ON o1.user_id = o2.id");
    expectSound(o);
    EXPECT_EQ(prunedColumnsFor(o.after(), "o1"),
              (std::vector<std::string>{"o1.user_id", "o1.amount"}));
    EXPECT_EQ(prunedColumnsFor(o.after(), "o2"), (std::vector<std::string>{"o2.id"}));
}

TEST(Pruning, AliasedOutputColumnsStillResolve) {
    auto o = pruningOnly(
        "SELECT u.name AS who, o.amount AS how_much FROM users u "
        "JOIN orders o ON u.id = o.user_id");
    expectSound(o);
    EXPECT_EQ(o.after().outputSchema.toString(), "who, how_much");
    EXPECT_TRUE(contains(prunedColumnsFor(o.after(), "u"), "u.name"));
    EXPECT_TRUE(contains(prunedColumnsFor(o.after(), "o"), "o.amount"));
}

TEST(Pruning, ComputedExpressionColumnsSurvive) {
    auto o = pruningOnly(
        "SELECT u.age + 1 FROM users u JOIN orders o ON u.id = o.user_id");
    expectSound(o);
    EXPECT_TRUE(contains(prunedColumnsFor(o.after(), "u"), "u.age"));
}

// ===================================================== when NOT to insert ===

TEST(Pruning, SelectStarPrunesNothingOnThatSide) {
    // Every column is required, so a projection would be pure overhead.
    auto o = pruningOnly("SELECT * FROM users u JOIN orders o ON u.id = o.user_id");
    expectSound(o);
    EXPECT_TRUE(o.result.events.empty());
    EXPECT_EQ(printLogicalPlan(o.before()), printLogicalPlan(o.after()));
}

TEST(Pruning, SingleRelationQueryIsLeftAlone) {
    // Documented limitation: the subtree root is the final projection, which is
    // already narrowing, so inserting another projection below it would add a
    // node without changing any operator's output.
    auto o = pruningOnly("SELECT name FROM users WHERE age > 20");
    expectSound(o);
    EXPECT_TRUE(o.result.events.empty());
    EXPECT_EQ(spine(o.after()), (std::vector<L>{L::LogicalProject, L::LogicalFilter, L::LogicalScan}));
}

TEST(Pruning, NoProjectionWhenOnlyOneColumnWouldBeDropped) {
    // accounts has 3 columns; needing 2 still earns a projection, needing all 3
    // does not. This checks the "strictly fewer" condition, not a magic number.
    auto o = pruningOnly(
        "SELECT a.name, a.balance FROM accounts a JOIN users u ON a.id = u.id");
    expectSound(o);
    EXPECT_EQ(prunedColumnsFor(o.after(), "a"), (std::vector<std::string>{}))
        << "all three columns of accounts are needed (id by the join), so nothing to drop";
}

TEST(Pruning, ExistingProjectionsAreNeverNarrowed) {
    // Policy: this rule only ever INSERTS projections; it never edits a
    // projection list it did not create. A hand-written Project under a join may
    // emit more columns than anything above needs — we leave it exactly as it is,
    // because narrowing someone else's projection could change the plan's output
    // schema, and because on later passes that Project might be our own.
    PlanBuilder b(Catalog::sampleCatalog());
    b.declare(0, "users", "u");
    b.declare(1, "orders", "o");
    auto wide = b.project(b.scan("users", 0, "u"),
                          exprs(b.col(0, "id"), b.col(0, "name"), b.col(0, "email"),
                                b.col(0, "city")));
    auto j = b.join(std::move(wide), b.scan("orders", 1, "o"),
                    PlanBuilder::eq(b.col(0, "id"), b.col(1, "user_id")));
    const LogicalPlan plan = b.finish(b.project(std::move(j), exprs(b.col(0, "name"))));

    const auto r = optimizerWith<ProjectionPruning>().optimize(plan);
    EXPECT_FALSE(r.fellBack);
    // The `orders` side is a bare scan, so it does get a projection.
    EXPECT_EQ(prunedColumnsFor(r.optimizedPlan->root(), "o"),
              (std::vector<std::string>{"o.user_id"}));
    // The `users` side already has a projection: untouched, and not wrapped in
    // a second one.
    EXPECT_EQ(prunedColumnsFor(r.optimizedPlan->root(), "u"),
              (std::vector<std::string>{"u.id", "u.name", "u.email", "u.city"}));
    EXPECT_EQ(findAll(r.optimizedPlan->root(), L::LogicalProject).size(), 3u)
        << "root + the hand-written one + one inserted above the orders scan";
    EXPECT_TRUE(sameResults(plan.root(), r.optimizedPlan->root(), kDb));
}

TEST(Pruning, IsIdempotent) {
    auto o = pruningOnly("SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id");
    expectSound(o);
    const auto again = optimizerWith<ProjectionPruning>().optimize(*o.result.optimizedPlan);
    EXPECT_TRUE(again.events.empty()) << "a second run must not insert more projections";
    EXPECT_EQ(printLogicalPlan(o.after()), printLogicalPlan(again.optimizedPlan->root()));
}

TEST(Pruning, RepeatedOptimizationNeverGrowsThePlan) {
    auto o = optimizeSql(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id WHERE o.amount > 60");
    ASSERT_TRUE(o.pipeline.ok());
    size_t nodes = o.result.optimizedPlan->nodeCount();
    LogicalPlanPtr plan = o.result.optimizedPlan->clone();
    for (int i = 0; i < 5; ++i) {
        const auto r = optimizePlan(*plan);
        EXPECT_EQ(r.optimizedPlan->nodeCount(), nodes) << "plan grew on iteration " << i;
        EXPECT_TRUE(r.events.empty() ||
                    r.count(EventOutcome::Blocked) == r.events.size());
        plan = r.optimizedPlan->clone();
    }
}

// ===================================================== anti-optimization ===

TEST(PruningAntiOptimization, JoinColumnIsNeverDropped) {
    // The single most dangerous pruning bug: dropping a column the join needs.
    // Asserted directly, and the validator would also reject such a plan.
    for (const char* sql : {
             "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id",
             "SELECT o.amount FROM users u JOIN orders o ON u.id = o.user_id",
             "SELECT 1 FROM users u JOIN orders o ON u.id = o.user_id",
         }) {
        auto o = optimizeSql(sql);
        ASSERT_TRUE(o.pipeline.ok()) << sql;
        EXPECT_TRUE(o.result.validationErrors.empty()) << sql;
        const auto* join = findAll(o.after(), L::LogicalJoin).at(0);
        ASSERT_NE(join->predicate, nullptr);
        const Schema input = Schema::concat(join->children[0]->outputSchema,
                                            join->children[1]->outputSchema);
        EXPECT_TRUE(isComputableFrom(*join->predicate, input))
            << sql << ": join condition lost a column it needs";
    }
}

TEST(PruningAntiOptimization, OrderByColumnIsNeverDropped) {
    auto o = optimizeSql(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id ORDER BY o.amount DESC");
    ASSERT_TRUE(o.pipeline.ok());
    EXPECT_TRUE(o.result.validationErrors.empty());
    const auto* sort = findAll(o.after(), L::LogicalSort).at(0);
    EXPECT_TRUE(isComputableFrom(*sort->sortKeys[0], sort->children[0]->outputSchema));
    EXPECT_TRUE(sameResults(o.before(), o.after(), kDb));
}

TEST(PruningAntiOptimization, GroupByColumnIsNeverDropped) {
    auto o = optimizeSql(
        "SELECT u.city, COUNT(*) FROM users u JOIN orders o ON u.id = o.user_id GROUP BY u.city");
    ASSERT_TRUE(o.pipeline.ok());
    EXPECT_TRUE(o.result.validationErrors.empty());
    const auto* agg = findAll(o.after(), L::LogicalAggregate).at(0);
    EXPECT_TRUE(isComputableFrom(*agg->groupingKeys[0], agg->children[0]->outputSchema));
    EXPECT_TRUE(sameResults(o.before(), o.after(), kDb));
}

TEST(PruningAntiOptimization, FilterColumnIsNeverDropped) {
    auto o = optimizeSql(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE o.status = 'paid' AND u.active = TRUE");
    ASSERT_TRUE(o.pipeline.ok());
    EXPECT_TRUE(o.result.validationErrors.empty());
    for (const PlanNode* f : findAll(o.after(), L::LogicalFilter)) {
        EXPECT_TRUE(isComputableFrom(*f->predicate, f->children[0]->outputSchema))
            << boundExpressionToString(*f->predicate);
    }
}

TEST(PruningAntiOptimization, FinalOutputSchemaIsNeverChanged) {
    for (const char* sql : {
             "SELECT * FROM users u JOIN orders o ON u.id = o.user_id",
             "SELECT u.name AS n, o.amount FROM users u JOIN orders o ON u.id = o.user_id",
             "SELECT u.city, COUNT(*), SUM(o.amount) FROM users u "
             "JOIN orders o ON u.id = o.user_id GROUP BY u.city ORDER BY u.city LIMIT 2",
         }) {
        auto o = optimizeSql(sql);
        ASSERT_TRUE(o.pipeline.ok()) << sql;
        EXPECT_EQ(o.before().outputSchema.toString(), o.after().outputSchema.toString()) << sql;
        EXPECT_TRUE(sameResults(o.before(), o.after(), kDb)) << sql;
    }
}

// ======================================================= rule interaction ===

TEST(RuleInteraction, PushdownThenPruningProduceTheExpectedShape) {
    auto o = optimizeSql(
        "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE u.age > 20 AND o.amount > 100");
    expectSound(o);
    // Each side: a narrowing projection above the pushed-down filter above the scan.
    EXPECT_EQ(spine(o.after()), (std::vector<L>{L::LogicalProject, L::LogicalJoin,
                                               L::LogicalProject, L::LogicalFilter,
                                               L::LogicalScan}));
    EXPECT_GT(o.result.count(EventOutcome::Pushed), 0u);
    EXPECT_GT(o.result.count(EventOutcome::ColumnsPruned), 0u);
}

TEST(RuleInteraction, FilterColumnsAreKeptOnlyBelowTheFilter) {
    // `u.age` is needed by the pushed-down filter but not above it, so the
    // narrowing projection sits ABOVE the filter and drops `age` there.
    auto o = optimizeSql(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id WHERE u.age > 20");
    expectSound(o);
    const auto kept = prunedColumnsFor(o.after(), "u");
    EXPECT_EQ(kept, (std::vector<std::string>{"u.id", "u.name"}))
        << "age is consumed by the filter below and need not survive it";
    const PlanNode* f = filterAboveScan(o.after(), "u");
    ASSERT_NE(f, nullptr);
    EXPECT_TRUE(isComputableFrom(*f->predicate, f->children[0]->outputSchema));
}

TEST(RuleInteraction, BothRulesAreReportedAsApplied) {
    auto o = optimizeSql(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id WHERE o.amount > 60");
    expectSound(o);
    EXPECT_EQ(o.result.rulesApplied,
              (std::vector<std::string>{"PredicatePushdown", "ProjectionPruning"}));
    EXPECT_EQ(o.result.passes, 2) << "one pass to rewrite, one to confirm stability";
}

TEST(RuleInteraction, MultipleFiltersAndJoins) {
    auto o = optimizeSql(
        "SELECT u.name, a.balance FROM users u "
        "JOIN orders o ON u.id = o.user_id AND o.status = 'paid' "
        "JOIN accounts a ON a.id = u.id "
        "WHERE u.age > 20 AND a.balance > 1 AND u.age < o.amount ORDER BY u.name LIMIT 3");
    expectSound(o);
    EXPECT_GT(o.result.count(EventOutcome::Pushed), 1u);
    EXPECT_GT(o.result.count(EventOutcome::ColumnsPruned), 1u);
    EXPECT_TRUE(o.result.validationErrors.empty());
}

TEST(RuleInteraction, FullPipelineIsIdempotent) {
    const char* sql =
        "SELECT u.name, COUNT(*) FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE o.amount > 60 GROUP BY u.name ORDER BY u.name";
    auto o = optimizeSql(sql);
    expectSound(o);
    const auto again = optimizePlan(*o.result.optimizedPlan);
    EXPECT_EQ(printLogicalPlan(o.after()), printLogicalPlan(again.optimizedPlan->root()));
    EXPECT_EQ(again.count(EventOutcome::Pushed), 0u);
    EXPECT_EQ(again.count(EventOutcome::ColumnsPruned), 0u);
    EXPECT_EQ(again.optimizedPlan->nodeCount(), o.result.optimizedPlan->nodeCount());
}

TEST(RuleInteraction, EventsCarryStructuralExplanations) {
    auto o = optimizeSql("SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id");
    expectSound(o);
    ASSERT_FALSE(o.result.events.empty());
    for (const auto& e : o.result.events) {
        if (e.outcome != EventOutcome::ColumnsPruned) continue;
        EXPECT_NE(e.reason.find("join condition"), std::string::npos) << e.reason;
        EXPECT_NE(e.reason.find("projection is inserted"), std::string::npos);
        EXPECT_FALSE(e.costImpact.has_value()) << "cost model is Milestone 6";
    }
}
