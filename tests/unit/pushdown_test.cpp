// Predicate pushdown for INNER joins.
//
// Organised by the milestone checklist. Every test that moves a predicate also
// checks the result is well-formed (validator) and, where the plan can be
// executed, that it returns exactly the same rows (reference evaluator).
//
// These tests run the pushdown rule ALONE. Projection pruning inserts Project
// nodes that would change the shapes asserted here; the two rules together are
// covered by pruning_test.cpp's interaction section and by the differential
// property test, which runs the full default pipeline.

#include <gtest/gtest.h>

#include "opt/join_pushdown_policy.hpp"
#include "opt_helpers.hpp"

using namespace qpe;
using namespace qpe::test;
using L = LogicalOperatorType;

namespace {
const Database kDb = sampleDatabase();

/// Standard post-conditions for any optimized query.
void expectSound(const Optimized& o) {
    ASSERT_TRUE(o.pipeline.ok()) << o.pipeline.firstError();
    EXPECT_FALSE(o.result.fellBack);
    EXPECT_TRUE(o.result.validationErrors.empty());
    EXPECT_TRUE(o.result.reachedFixpoint);
    EXPECT_EQ(allConjuncts(o.before()), allConjuncts(o.after()))
        << "a predicate was lost, duplicated or altered";
    EXPECT_EQ(o.before().outputSchema.toString(), o.after().outputSchema.toString());
    EXPECT_TRUE(sameResults(o.before(), o.after(), kDb));
}
}  // namespace

// ======================================================== single predicates ===

TEST(Pushdown, FilterAlreadyAtScanIsUnchanged) {
    auto o = pushdownOnly("SELECT name FROM users WHERE age > 20");
    expectSound(o);
    EXPECT_TRUE(o.result.events.empty());
    EXPECT_EQ(o.result.passes, 1);
    EXPECT_EQ(printLogicalPlan(o.before()), printLogicalPlan(o.after()));
}

TEST(Pushdown, RightOnlyPredicateGoesToRightInput) {
    auto o = pushdownOnly(
        "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE o.amount > 100");
    expectSound(o);
    const PlanNode* f = filterAboveScan(o.after(), "o");
    ASSERT_NE(f, nullptr);
    EXPECT_EQ(boundExpressionToString(*f->predicate), "(o.amount > 100)");
    EXPECT_EQ(filterAboveScan(o.after(), "u"), nullptr);
    EXPECT_EQ(spine(o.after()), (std::vector<L>{L::LogicalProject, L::LogicalJoin, L::LogicalScan}));
}

TEST(Pushdown, LeftOnlyPredicateGoesToLeftInput) {
    auto o = pushdownOnly(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id WHERE u.age > 30");
    expectSound(o);
    ASSERT_NE(filterAboveScan(o.after(), "u"), nullptr);
    EXPECT_EQ(filterAboveScan(o.after(), "o"), nullptr);
}

TEST(Pushdown, MovedFilterKeepsItsNodeId) {
    // Architecture Decision 6: the UI animates node #4 moving; it must still be #4.
    auto o = pushdownOnly(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id WHERE o.amount > 100");
    expectSound(o);
    const PlanNode* original = findAll(o.before(), L::LogicalFilter).at(0);
    const PlanNode* moved    = filterAboveScan(o.after(), "o");
    ASSERT_NE(moved, nullptr);
    EXPECT_EQ(moved->id, original->id);
    EXPECT_EQ(o.result.optimizedPlan->nextNodeId(), o.result.originalPlan->nextNodeId())
        << "no new node was needed, so no ID should have been minted";
}

TEST(Pushdown, MovedFilterHasCorrectRelationSetAndSchema) {
    auto o = pushdownOnly(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id WHERE o.amount > 100");
    expectSound(o);
    const PlanNode* f = filterAboveScan(o.after(), "o");
    ASSERT_NE(f, nullptr);
    EXPECT_EQ(f->relations, relationSetOf(1));              // was {R0,R1} above the join
    EXPECT_EQ(f->outputSchema.size(), 6u);                  // orders' columns only
    EXPECT_EQ(f->outputSchema.toString(), f->children[0]->outputSchema.toString());
}

// ==================================================== AND / conjunct splits ===

TEST(Pushdown, ConjunctsSplitToBothSides) {
    auto o = pushdownOnly(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE u.age > 30 AND o.amount > 100");
    expectSound(o);
    const PlanNode* fu = filterAboveScan(o.after(), "u");
    const PlanNode* fo = filterAboveScan(o.after(), "o");
    ASSERT_NE(fu, nullptr);
    ASSERT_NE(fo, nullptr);
    EXPECT_EQ(boundExpressionToString(*fu->predicate), "(u.age > 30)");
    EXPECT_EQ(boundExpressionToString(*fo->predicate), "(o.amount > 100)");
    EXPECT_TRUE(findAll(o.after(), L::LogicalJoin).at(0)->predicate != nullptr);
    EXPECT_EQ(o.result.count(EventOutcome::Pushed), 2u);
}

TEST(Pushdown, SplitFilterReusesIdOnceAndMintsTheOther) {
    auto o = pushdownOnly(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE u.age > 30 AND o.amount > 100");
    expectSound(o);
    const NodeId originalId = findAll(o.before(), L::LogicalFilter).at(0)->id;
    const NodeId a = filterIdAbove(o.after(), "u");
    const NodeId b = filterIdAbove(o.after(), "o");
    // The left side is processed first, so it inherits the original identity.
    EXPECT_EQ(a, originalId);
    EXPECT_NE(b, originalId);
    EXPECT_GE(b, o.result.originalPlan->nextNodeId()) << "new id must not collide";
    EXPECT_EQ(o.result.optimizedPlan->nextNodeId(), b + 1);
}

TEST(Pushdown, SameSideConjunctsStayTogether) {
    auto o = pushdownOnly(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE o.amount > 100 AND o.status = 'paid'");
    expectSound(o);
    EXPECT_EQ(findAll(o.after(), L::LogicalFilter).size(), 1u);
    EXPECT_EQ(conjunctsAbove(o.after(), "o"), 2u);
}

TEST(Pushdown, NestedAndIsFlattened) {
    auto o = pushdownOnly(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE u.age > 1 AND (o.amount > 2 AND (u.city = 'A' AND o.status = 'paid'))");
    expectSound(o);
    EXPECT_EQ(conjunctsAbove(o.after(), "u"), 2u);
    EXPECT_EQ(conjunctsAbove(o.after(), "o"), 2u);
}

// ================================================= predicates on both sides ===

TEST(Pushdown, CrossRelationPredicateMergesIntoJoinCondition) {
    auto o = pushdownOnly(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE u.age < o.amount");
    expectSound(o);
    EXPECT_TRUE(findAll(o.after(), L::LogicalFilter).empty());
    const PlanNode* join = findAll(o.after(), L::LogicalJoin).at(0);
    EXPECT_EQ((join->predicate ? boundExpressionToString(*join->predicate) : "<none>"), "((u.id = o.user_id) AND (u.age < o.amount))");
    EXPECT_EQ(events(o.result, EventOutcome::MergedIntoJoin),
              (std::vector<std::string>{"(u.age < o.amount)"}));
}

TEST(Pushdown, OrSpanningBothSidesIsNotPushedIntoEitherInput) {
    // The classic trap: splitting an OR is invalid, and as a whole it needs both
    // inputs. It may join the join condition, but must not reach either scan.
    auto o = pushdownOnly(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE u.age > 40 OR o.amount > 200");
    expectSound(o);
    EXPECT_EQ(filterAboveScan(o.after(), "u"), nullptr);
    EXPECT_EQ(filterAboveScan(o.after(), "o"), nullptr);
    EXPECT_EQ(o.result.count(EventOutcome::Pushed), 0u);
    EXPECT_EQ(o.result.count(EventOutcome::MergedIntoJoin), 1u);
}

TEST(Pushdown, OrOnOneSideIsPushedWhole) {
    auto o = pushdownOnly(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE u.age > 40 OR u.city = 'B'");
    expectSound(o);
    const PlanNode* f = filterAboveScan(o.after(), "u");
    ASSERT_NE(f, nullptr);
    EXPECT_EQ(f->predicate->binaryOp, BinaryOperator::Or);
}

TEST(Pushdown, MixedConjunctsGoToThreeDifferentPlaces) {
    auto o = pushdownOnly(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE u.age > 20 AND o.amount > 60 AND (u.city = 'A' OR o.status = 'pending')");
    expectSound(o);
    EXPECT_NE(filterAboveScan(o.after(), "u"), nullptr);
    EXPECT_NE(filterAboveScan(o.after(), "o"), nullptr);
    EXPECT_EQ(topJoinConjuncts(o.after()), 2u);
}

TEST(Pushdown, ConstantPredicateIsPushedLeft) {
    auto o = pushdownOnly(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id WHERE 1 = 1");
    expectSound(o);
    ASSERT_NE(filterAboveScan(o.after(), "u"), nullptr);
    EXPECT_NE(reasonFor(o.result, "(1 = 1)").find("constant"), std::string::npos);
}

// ============================================ multi-way joins and ON clauses ===

TEST(Pushdown, PredicateDescendsThroughTwoJoins) {
    auto o = pushdownOnly(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
        "JOIN accounts a ON a.id = u.id WHERE u.age > 20");
    expectSound(o);
    ASSERT_NE(filterAboveScan(o.after(), "u"), nullptr);
    const auto* e = eventFor(o.result, "(u.age > 20)");
    ASSERT_NE(e, nullptr);
    // Crossed both joins: filter id, two joins, target scan.
    EXPECT_EQ(e->affectedNodes.size(), 4u);
}

TEST(Pushdown, PredicateOnOuterRelationsStopsAtTheLowestJoinCoveringThem) {
    // u and a meet only at the top join; o and u meet at the bottom join.
    auto o = pushdownOnly(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
        "JOIN accounts a ON a.id = u.id WHERE u.age < a.balance AND u.age < o.amount");
    expectSound(o);
    const auto joins = findAll(o.after(), L::LogicalJoin);
    ASSERT_EQ(joins.size(), 2u);
    const PlanNode* top = joins[0];
    const PlanNode* bottom = joins[1];
    EXPECT_NE((top->predicate ? boundExpressionToString(*top->predicate) : "<none>").find("a.balance"), std::string::npos);
    EXPECT_NE((bottom->predicate ? boundExpressionToString(*bottom->predicate) : "<none>").find("o.amount"), std::string::npos);
    EXPECT_EQ((bottom->predicate ? boundExpressionToString(*bottom->predicate) : "<none>").find("a.balance"), std::string::npos);
}

TEST(Pushdown, MultipleEquiJoinConditionsStayInJoin) {
    auto o = pushdownOnly(
        "SELECT u.name FROM users u JOIN accounts a ON u.id = a.id AND u.name = a.name");
    expectSound(o);
    EXPECT_TRUE(o.result.events.empty());
    EXPECT_EQ(topJoinConjuncts(o.after()), 2u);
}

TEST(Pushdown, SingleSideOnConjunctsArePushedToTheirInputs) {
    auto o = pushdownOnly(
        "SELECT u.name FROM users u JOIN orders o "
        "ON u.id = o.user_id AND o.status = 'paid' AND u.active = TRUE");
    expectSound(o);
    const PlanNode* join = findAll(o.after(), L::LogicalJoin).at(0);
    EXPECT_EQ((join->predicate ? boundExpressionToString(*join->predicate) : "<none>"), "(u.id = o.user_id)");
    ASSERT_NE(filterAboveScan(o.after(), "o"), nullptr);
    ASSERT_NE(filterAboveScan(o.after(), "u"), nullptr);
    // These filters are genuinely new nodes: their IDs are freshly minted.
    EXPECT_GE(filterIdAbove(o.after(), "o"), o.result.originalPlan->nextNodeId());
    const auto* e = eventFor(o.result, "(o.status = 'paid')");
    ASSERT_NE(e, nullptr);
    EXPECT_NE(e->reason.find("ON condition"), std::string::npos);
    EXPECT_NE(e->reason.find("right input"), std::string::npos);
}

TEST(Pushdown, OnAndWhereConjunctsForTheSameSideMerge) {
    auto o = pushdownOnly(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id AND o.status = 'paid' "
        "WHERE o.amount > 60");
    expectSound(o);
    EXPECT_EQ(findAll(o.after(), L::LogicalFilter).size(), 1u);
    EXPECT_EQ(conjunctsAbove(o.after(), "o"), 2u);
}

TEST(Pushdown, ConstantOnlyJoinConditionLeavesAValidCrossJoin) {
    auto o = pushdownOnly("SELECT u.name FROM users u JOIN accounts a ON TRUE");
    expectSound(o);
    EXPECT_EQ(findAll(o.after(), L::LogicalJoin).at(0)->predicate, nullptr);
}

TEST(Pushdown, SelfJoinSidesAreKeptApart) {
    // Same table on both sides. String matching on "orders" would misroute these.
    auto o = pushdownOnly(
        "SELECT o1.id FROM orders o1 JOIN orders o2 ON o1.user_id = o2.user_id "
        "WHERE o1.amount > 100 AND o2.status = 'refund'");
    expectSound(o);
    ASSERT_NE(filterAboveScan(o.after(), "o1"), nullptr);
    ASSERT_NE(filterAboveScan(o.after(), "o2"), nullptr);
    EXPECT_EQ(filterPredicateAbove(o.after(), "o1"), "(o1.amount > 100)");
    EXPECT_EQ(filterPredicateAbove(o.after(), "o2"), "(o2.status = 'refund')");
}

// ============================================================== barriers ===

TEST(Pushdown, LimitBlocksPushdown) {
    PlanBuilder b(Catalog::sampleCatalog());
    b.declare(0, "users", "u");
    auto scan = b.scan("users", 0, "u");
    auto lim  = b.limit(std::move(scan), 2);
    auto f    = b.filter(std::move(lim), PlanBuilder::gt(b.col(0, "age"), PlanBuilder::lit(30)));
    auto root = b.project(std::move(f), exprs(b.col(0, "name")));
    const LogicalPlan plan = b.finish(std::move(root));

    const auto r = pushdownOnlyPlan(plan);
    EXPECT_FALSE(r.fellBack);
    EXPECT_EQ(spine(r.optimizedPlan->root()),
              (std::vector<L>{L::LogicalProject, L::LogicalFilter, L::LogicalLimit, L::LogicalScan}));
    ASSERT_EQ(r.count(EventOutcome::Blocked), 1u);
    EXPECT_NE(r.events[0].reason.find("LIMIT"), std::string::npos);
    EXPECT_TRUE(sameResults(plan.root(), r.optimizedPlan->root(), kDb));
}

TEST(Pushdown, AggregateWithoutGroupByBlocksEvenAConstant) {
    // The empty-grouping-set case: COUNT(*) over nothing is one row, not zero.
    PlanBuilder b(Catalog::sampleCatalog());
    b.declare(0, "orders", "o");
    auto agg  = b.aggregate(b.scan("orders", 0, "o"), exprs(), exprs(PlanBuilder::countStar()));
    auto f    = b.filter(std::move(agg), PlanBuilder::eq(PlanBuilder::lit(1), PlanBuilder::lit(2)));
    auto root = b.project(std::move(f), exprs(PlanBuilder::countStar()));
    const LogicalPlan plan = b.finish(std::move(root));

    const auto r = pushdownOnlyPlan(plan);
    EXPECT_EQ(spine(r.optimizedPlan->root()),
              (std::vector<L>{L::LogicalProject, L::LogicalFilter, L::LogicalAggregate, L::LogicalScan}));
    ASSERT_EQ(r.count(EventOutcome::Blocked), 1u);
    EXPECT_NE(r.events[0].reason.find("no GROUP BY"), std::string::npos);
    EXPECT_TRUE(sameResults(plan.root(), r.optimizedPlan->root(), kDb));
}

TEST(Pushdown, PredicateOnGroupingKeyPassesBelowAggregate) {
    PlanBuilder b(Catalog::sampleCatalog());
    b.declare(0, "orders", "o");
    std::vector<BoundExprPtr> keys;
    keys.push_back(b.col(0, "user_id"));
    auto agg  = b.aggregate(b.scan("orders", 0, "o"), std::move(keys), exprs(PlanBuilder::countStar()));
    auto f    = b.filter(std::move(agg), PlanBuilder::gt(b.col(0, "user_id"), PlanBuilder::lit(1)));
    auto root = b.project(std::move(f), exprs(b.col(0, "user_id")));
    const LogicalPlan plan = b.finish(std::move(root));

    const auto r = pushdownOnlyPlan(plan);
    EXPECT_FALSE(r.fellBack) << (r.validationErrors.empty() ? "" : r.validationErrors[0]);
    EXPECT_EQ(spine(r.optimizedPlan->root()),
              (std::vector<L>{L::LogicalProject, L::LogicalAggregate, L::LogicalFilter, L::LogicalScan}));
    EXPECT_NE(r.events.at(0).reason.find("grouping key"), std::string::npos);
    EXPECT_TRUE(sameResults(plan.root(), r.optimizedPlan->root(), kDb));
}

TEST(Pushdown, AggregateResultPredicateIsBlockedAtAggregate) {
    PlanBuilder b(Catalog::sampleCatalog());
    b.declare(0, "orders", "o");
    std::vector<BoundExprPtr> keys;
    keys.push_back(b.col(0, "user_id"));
    auto agg = b.aggregate(b.scan("orders", 0, "o"), std::move(keys), exprs(PlanBuilder::countStar()));
    // HAVING-style predicate on the aggregate's own output.
    auto f    = b.filter(std::move(agg), PlanBuilder::gt(PlanBuilder::countStar(), PlanBuilder::lit(1)));
    auto root = b.project(std::move(f), exprs(b.col(0, "user_id")));
    const LogicalPlan plan = b.finish(std::move(root));

    const auto r = pushdownOnlyPlan(plan);
    EXPECT_EQ(spine(r.optimizedPlan->root())[1], L::LogicalFilter);
    ASSERT_EQ(r.count(EventOutcome::Blocked), 1u);
    EXPECT_NE(r.events[0].reason.find("aggregate result"), std::string::npos);
    EXPECT_TRUE(sameResults(plan.root(), r.optimizedPlan->root(), kDb));
}

TEST(Pushdown, MixedConjunctsAboveAggregateSplit) {
    // One conjunct on a grouping key (may pass), one on an aggregate result
    // (may not). They must be separated, not treated as a unit.
    PlanBuilder b(Catalog::sampleCatalog());
    b.declare(0, "orders", "o");
    std::vector<BoundExprPtr> keys;
    keys.push_back(b.col(0, "user_id"));
    keys.push_back(b.col(0, "status"));
    auto agg = b.aggregate(b.scan("orders", 0, "o"), std::move(keys), exprs(PlanBuilder::countStar()));
    auto f = b.filter(std::move(agg),
                      PlanBuilder::and_(PlanBuilder::gt(b.col(0, "user_id"), PlanBuilder::lit(1)),
                                        PlanBuilder::gt(PlanBuilder::countStar(), PlanBuilder::lit(0))));
    auto root = b.project(std::move(f), exprs(b.col(0, "user_id")));
    const LogicalPlan plan = b.finish(std::move(root));

    const auto r = pushdownOnlyPlan(plan);
    // The grouping-key conjunct passes; the aggregate-result conjunct stays.
    EXPECT_EQ(r.count(EventOutcome::Pushed), 1u);
    EXPECT_EQ(r.count(EventOutcome::Blocked), 1u);
    EXPECT_TRUE(sameResults(plan.root(), r.optimizedPlan->root(), kDb));
}

TEST(Pushdown, ScalarFunctionIsNotMovedAcrossAJoin) {
    PlanBuilder b(Catalog::sampleCatalog());
    b.declare(0, "users", "u");
    b.declare(1, "orders", "o");
    auto j = b.join(b.scan("users", 0, "u"), b.scan("orders", 1, "o"),
                    PlanBuilder::eq(b.col(0, "id"), b.col(1, "user_id")));
    auto f = b.filter(std::move(j),
                      PlanBuilder::gt(PlanBuilder::scalarFn("RANDOM_INT", b.col(0, "age")),
                                      PlanBuilder::lit(5)));
    const LogicalPlan plan = b.finish(b.project(std::move(f), exprs(b.col(0, "name"))));

    const auto r = pushdownOnlyPlan(plan);
    EXPECT_EQ(spine(r.optimizedPlan->root())[1], L::LogicalFilter);
    ASSERT_EQ(r.count(EventOutcome::Blocked), 1u);
    EXPECT_NE(r.events[0].reason.find("determinism"), std::string::npos);
}

TEST(Pushdown, ScalarFunctionInTheOnClauseIsNotPushedEither) {
    // Regression: mutation testing showed the volatile guard on ON-clause
    // conjuncts was untested — removing it broke nothing. It is tested now.
    PlanBuilder b(Catalog::sampleCatalog());
    b.declare(0, "users", "u");
    b.declare(1, "orders", "o");
    auto cond = PlanBuilder::and_(
        PlanBuilder::eq(b.col(0, "id"), b.col(1, "user_id")),
        PlanBuilder::gt(PlanBuilder::scalarFn("RANDOM_INT", b.col(1, "amount")),
                        PlanBuilder::lit(5)));
    auto j = b.join(b.scan("users", 0, "u"), b.scan("orders", 1, "o"), std::move(cond));
    const LogicalPlan plan = b.finish(b.project(std::move(j), exprs(b.col(0, "name"))));

    const auto r = pushdownOnlyPlan(plan);
    EXPECT_FALSE(r.fellBack);
    // Both conjuncts stay in the join condition; no filter is created.
    EXPECT_TRUE(findAll(r.optimizedPlan->root(), L::LogicalFilter).empty());
    EXPECT_EQ(topJoinConjuncts(r.optimizedPlan->root()), 2u);
    EXPECT_EQ(printLogicalPlan(plan.root()), printLogicalPlan(r.optimizedPlan->root()));
}

TEST(Pushdown, DeterministicOnConjunctIsStillPushed) {
    // The mirror of the test above: without a function call, it does move.
    PlanBuilder b(Catalog::sampleCatalog());
    b.declare(0, "users", "u");
    b.declare(1, "orders", "o");
    auto cond = PlanBuilder::and_(PlanBuilder::eq(b.col(0, "id"), b.col(1, "user_id")),
                                  PlanBuilder::gt(b.col(1, "amount"), PlanBuilder::lit(5)));
    auto j = b.join(b.scan("users", 0, "u"), b.scan("orders", 1, "o"), std::move(cond));
    const LogicalPlan plan = b.finish(b.project(std::move(j), exprs(b.col(0, "name"))));

    const auto r = pushdownOnlyPlan(plan);
    EXPECT_EQ(topJoinConjuncts(r.optimizedPlan->root()), 1u);
    ASSERT_NE(filterAboveScan(r.optimizedPlan->root(), "o"), nullptr);
    EXPECT_TRUE(sameResults(plan.root(), r.optimizedPlan->root(), kDb));
}

TEST(Pushdown, OuterJoinIsLeftUntouched) {
    // Outer joins are unreachable from SQL today, but the rule must already be
    // safe for them: the policy table returns all-false, so nothing moves.
    PlanBuilder b(Catalog::sampleCatalog());
    b.declare(0, "users", "u");
    b.declare(1, "orders", "o");
    auto cond = PlanBuilder::and_(PlanBuilder::eq(b.col(0, "id"), b.col(1, "user_id")),
                                  PlanBuilder::gt(b.col(1, "amount"), PlanBuilder::lit(100)));
    auto j = b.join(b.scan("users", 0, "u"), b.scan("orders", 1, "o"), std::move(cond),
                    JoinType::LeftOuter);
    auto f = b.filter(std::move(j), PlanBuilder::gt(b.col(0, "age"), PlanBuilder::lit(30)));
    const LogicalPlan plan = b.finish(b.project(std::move(f), exprs(b.col(0, "name"))));

    const auto r = pushdownOnlyPlan(plan);
    EXPECT_EQ(printLogicalPlan(plan.root()), printLogicalPlan(r.optimizedPlan->root()));
    EXPECT_EQ(r.count(EventOutcome::Pushed), 0u);
    ASSERT_EQ(r.count(EventOutcome::Blocked), 1u);
    EXPECT_NE(r.events[0].reason.find("LEFT OUTER"), std::string::npos);
}

TEST(Pushdown, PolicyTableShape) {
    const auto inner = pushdownPolicyFor(JoinType::Inner);
    EXPECT_TRUE(inner.whereToLeft && inner.whereToRight && inner.whereIntoCondition &&
                inner.onToLeft && inner.onToRight);
    for (auto t : {JoinType::LeftOuter, JoinType::RightOuter, JoinType::FullOuter, JoinType::Cross}) {
        const auto p = pushdownPolicyFor(t);
        EXPECT_FALSE(p.whereToLeft || p.whereToRight || p.whereIntoCondition ||
                     p.onToLeft || p.onToRight) << toString(t);
    }
}

// ========================================================= nested filters ===

TEST(Pushdown, StackedFiltersOnOneTableMerge) {
    PlanBuilder b(Catalog::sampleCatalog());
    b.declare(0, "users", "u");
    auto inner = b.filter(b.scan("users", 0, "u"), PlanBuilder::gt(b.col(0, "age"), PlanBuilder::lit(20)));
    const NodeId innerId = inner->id;
    auto outer = b.filter(std::move(inner), PlanBuilder::eq(b.col(0, "active"), [] {
        auto t = std::make_unique<BoundExpression>(BoundExprKind::Literal);
        t->literalKind = LiteralKind::Boolean; t->boolValue = true; t->literalText = "TRUE";
        t->type = DataType::Boolean; return t; }()));
    const LogicalPlan plan = b.finish(b.project(std::move(outer), exprs(b.col(0, "name"))));

    const auto r = pushdownOnlyPlan(plan);
    const auto filters = findAll(r.optimizedPlan->root(), L::LogicalFilter);
    ASSERT_EQ(filters.size(), 1u);
    EXPECT_EQ(filters[0]->id, innerId) << "the lower filter's identity survives";
    // Lower filter's predicate reads first.
    EXPECT_EQ(boundExpressionToString(*filters[0]->predicate), "((u.age > 20) AND (u.active = TRUE))");
    EXPECT_EQ(r.count(EventOutcome::FiltersMerged), 1u);
    EXPECT_TRUE(sameResults(plan.root(), r.optimizedPlan->root(), kDb));
}

TEST(Pushdown, StackedFiltersAboveAJoinSplitByRelation) {
    PlanBuilder b(Catalog::sampleCatalog());
    b.declare(0, "users", "u");
    b.declare(1, "orders", "o");
    auto j = b.join(b.scan("users", 0, "u"), b.scan("orders", 1, "o"),
                    PlanBuilder::eq(b.col(0, "id"), b.col(1, "user_id")));
    auto f1 = b.filter(std::move(j), PlanBuilder::gt(b.col(1, "amount"), PlanBuilder::lit(60)));
    auto f2 = b.filter(std::move(f1), PlanBuilder::gt(b.col(0, "age"), PlanBuilder::lit(20)));
    auto f3 = b.filter(std::move(f2), PlanBuilder::lt(b.col(1, "amount"), PlanBuilder::lit(290)));
    const LogicalPlan plan = b.finish(b.project(std::move(f3), exprs(b.col(0, "name"))));

    const auto r = pushdownOnlyPlan(plan);
    EXPECT_FALSE(r.fellBack);
    const auto& root = r.optimizedPlan->root();
    ASSERT_NE(filterAboveScan(root, "u"), nullptr);
    ASSERT_NE(filterAboveScan(root, "o"), nullptr);
    EXPECT_EQ(conjunctsAbove(root, "o"), 2u);
    EXPECT_EQ(r.count(EventOutcome::FiltersMerged), 1u);   // f1 and f3 meet on `orders`
    EXPECT_EQ(allConjuncts(plan.root()), allConjuncts(root));
    EXPECT_TRUE(sameResults(plan.root(), root, kDb));
}

// ======================================== filters above projections / sorts ===

TEST(Pushdown, FilterAboveProjectionIsPushedBelowIt) {
    PlanBuilder b(Catalog::sampleCatalog());
    b.declare(0, "users", "u");
    auto proj = b.project(b.scan("users", 0, "u"), exprs(b.col(0, "name"), b.col(0, "age")));
    auto f    = b.filter(std::move(proj), PlanBuilder::gt(b.col(0, "age"), PlanBuilder::lit(30)));
    const LogicalPlan plan = b.finish(std::move(f));

    const auto r = pushdownOnlyPlan(plan);
    EXPECT_EQ(spine(r.optimizedPlan->root()),
              (std::vector<L>{L::LogicalProject, L::LogicalFilter, L::LogicalScan}));
    EXPECT_NE(r.events.at(0).reason.find("Projection"), std::string::npos);
    EXPECT_TRUE(sameResults(plan.root(), r.optimizedPlan->root(), kDb));
}

TEST(Pushdown, FilterAboveProjectionAndJoinGoesAllTheWayDown) {
    PlanBuilder b(Catalog::sampleCatalog());
    b.declare(0, "users", "u");
    b.declare(1, "orders", "o");
    auto j = b.join(b.scan("users", 0, "u"), b.scan("orders", 1, "o"),
                    PlanBuilder::eq(b.col(0, "id"), b.col(1, "user_id")));
    auto proj = b.project(std::move(j), exprs(b.col(0, "name"), b.col(1, "amount")));
    auto f = b.filter(std::move(proj), PlanBuilder::gt(b.col(1, "amount"), PlanBuilder::lit(100)));
    const LogicalPlan plan = b.finish(std::move(f));

    const auto r = pushdownOnlyPlan(plan);
    ASSERT_NE(filterAboveScan(r.optimizedPlan->root(), "o"), nullptr);
    const auto& reason = r.events.at(0).reason;
    EXPECT_NE(reason.find("Projection"), std::string::npos);
    EXPECT_NE(reason.find("inner join"), std::string::npos);
    EXPECT_TRUE(sameResults(plan.root(), r.optimizedPlan->root(), kDb));
}

TEST(Pushdown, FilterAboveSortIsPushedBelowIt) {
    PlanBuilder b(Catalog::sampleCatalog());
    b.declare(0, "users", "u");
    auto s = b.sort(b.scan("users", 0, "u"), b.col(0, "age"));
    auto f = b.filter(std::move(s), PlanBuilder::gt(b.col(0, "age"), PlanBuilder::lit(20)));
    const LogicalPlan plan = b.finish(b.project(std::move(f), exprs(b.col(0, "name"))));

    const auto r = pushdownOnlyPlan(plan);
    EXPECT_EQ(spine(r.optimizedPlan->root()),
              (std::vector<L>{L::LogicalProject, L::LogicalSort, L::LogicalFilter, L::LogicalScan}));
    EXPECT_TRUE(sameResults(plan.root(), r.optimizedPlan->root(), kDb));
}

// ====================================== full queries with ORDER BY and LIMIT ===

TEST(Pushdown, WhereBelowSortAndLimitStillPushesThroughJoin) {
    auto o = pushdownOnly(
        "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE o.amount > 60 ORDER BY o.amount DESC LIMIT 2");
    expectSound(o);
    ASSERT_NE(filterAboveScan(o.after(), "o"), nullptr);
    EXPECT_EQ(o.after().op, L::LogicalLimit);
}

TEST(Pushdown, WhereBelowGroupByPushesThroughJoin) {
    auto o = pushdownOnly(
        "SELECT u.city, COUNT(*) FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE o.status = 'paid' AND u.age > 20 GROUP BY u.city");
    expectSound(o);
    EXPECT_NE(filterAboveScan(o.after(), "o"), nullptr);
    EXPECT_NE(filterAboveScan(o.after(), "u"), nullptr);
}
