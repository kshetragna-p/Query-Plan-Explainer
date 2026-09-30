// Join graph construction and extraction from a logical plan.

#include <gtest/gtest.h>

#include "opt/join_enumerator.hpp"
#include "opt/join_graph_extractor.hpp"
#include "opt_helpers.hpp"

using namespace qpe;
using namespace qpe::test;
using L = LogicalOperatorType;

namespace {
/// Extract the join region from the topmost inner join in a planned query.
std::optional<JoinRegion> regionOf(const PipelineResult& r) {
    const PlanNode* join = nullptr;
    forEachNode(r.root(), [&](const PlanNode& n) {
        if (join == nullptr && n.op == L::LogicalJoin) join = &n;
    });
    if (join == nullptr) return std::nullopt;
    return extractJoinRegion(*join);
}

std::vector<std::string> aliasesOf(const JoinGraph& g) {
    std::vector<std::string> out;
    for (const auto& r : g.relations()) out.push_back(r.alias);
    std::sort(out.begin(), out.end());
    return out;
}
}  // namespace

// ------------------------------------------------------------ construction ---

TEST(JoinGraph, TwoRelations) {
    auto r = runPipeline("SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id");
    ASSERT_TRUE(r.ok());
    auto region = regionOf(r);
    ASSERT_TRUE(region.has_value());
    EXPECT_EQ(region->graph.size(), 2u);
    EXPECT_EQ(aliasesOf(region->graph), (std::vector<std::string>{"o", "u"}));
    EXPECT_EQ(region->graph.conditions().size(), 1u);
    EXPECT_TRUE(region->graph.isConnected());
    ASSERT_EQ(region->graph.edges().size(), 1u);
    EXPECT_EQ(region->graph.edges()[0].conditions,
              (std::vector<std::string>{"(u.id = o.user_id)"}));
}

TEST(JoinGraph, ThreeRelationChain) {
    auto r = runPipeline(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
        "JOIN products p ON o.product_id = p.id");
    ASSERT_TRUE(r.ok()) << r.firstError();
    auto region = regionOf(r);
    ASSERT_TRUE(region.has_value());
    EXPECT_EQ(region->graph.size(), 3u);
    EXPECT_TRUE(region->graph.isConnected());
    // A chain: u—o and o—p, but no u—p edge.
    const auto edges = region->graph.edges();
    ASSERT_EQ(edges.size(), 2u);
    EXPECT_EQ(edges[0].a, 0u);
    EXPECT_EQ(edges[0].b, 1u);
    EXPECT_EQ(edges[1].a, 1u);
    EXPECT_EQ(edges[1].b, 2u);
}

TEST(JoinGraph, FourRelations) {
    auto r = runPipeline(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
        "JOIN products p ON o.product_id = p.id "
        "JOIN accounts a ON a.id = u.id");
    ASSERT_TRUE(r.ok()) << r.firstError();
    auto region = regionOf(r);
    ASSERT_TRUE(region.has_value());
    EXPECT_EQ(region->graph.size(), 4u);
    EXPECT_EQ(region->graph.conditions().size(), 3u);
    EXPECT_TRUE(region->graph.isConnected());
    EXPECT_EQ(region->originalJoinIds.size(), 3u) << "n relations means n-1 joins";
}

TEST(JoinGraph, AliasesAreRecorded) {
    auto r = runPipeline(
        "SELECT o1.amount FROM orders o1 JOIN orders o2 ON o1.user_id = o2.id");
    ASSERT_TRUE(r.ok());
    auto region = regionOf(r);
    ASSERT_TRUE(region.has_value());
    EXPECT_EQ(aliasesOf(region->graph), (std::vector<std::string>{"o1", "o2"}));
    // A self-join: same table, distinct relation ids.
    EXPECT_EQ(region->graph.relations()[0].tableName, region->graph.relations()[1].tableName);
    EXPECT_NE(region->graph.relations()[0].id, region->graph.relations()[1].id);
}

TEST(JoinGraph, MultiplePredicatesBetweenTheSamePair) {
    auto r = runPipeline(
        "SELECT u.age FROM users u JOIN accounts a ON u.id = a.id AND u.name = a.name");
    ASSERT_TRUE(r.ok());
    auto region = regionOf(r);
    ASSERT_TRUE(region.has_value());
    EXPECT_EQ(region->graph.conditions().size(), 2u) << "conjuncts are kept separate";
    const auto edges = region->graph.edges();
    ASSERT_EQ(edges.size(), 1u) << "one pair...";
    EXPECT_EQ(edges[0].conditions.size(), 2u) << "...carrying both conditions";
}

TEST(JoinGraph, DisconnectedGraphIsDetected) {
    // `ON TRUE` leaves the join with no condition once pushdown moves the
    // constant away, so the two relations are not connected.
    auto r = runPipeline("SELECT u.name FROM users u JOIN accounts a ON TRUE");
    ASSERT_TRUE(r.ok()) << r.firstError();
    auto region = regionOf(r);
    ASSERT_TRUE(region.has_value());
    EXPECT_EQ(region->graph.size(), 2u);
    EXPECT_FALSE(region->graph.isConnected());
    EXPECT_TRUE(region->graph.edges().empty());
    EXPECT_NE(region->graph.render().find("disconnected"), std::string::npos);
}

TEST(JoinGraph, ThreeRelationsWithOneDisconnected) {
    auto r = runPipeline(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
        "JOIN accounts a ON TRUE");
    ASSERT_TRUE(r.ok()) << r.firstError();
    auto region = regionOf(r);
    ASSERT_TRUE(region.has_value());
    EXPECT_FALSE(region->graph.isConnected());
    // u and o form one component; a is alone.
    const RelationSet component = region->graph.connectedComponentOf(0);
    EXPECT_TRUE(relationSetContains(component, 1));
    EXPECT_FALSE(relationSetContains(component, 2));
}

TEST(JoinGraph, ConditionOverThreeRelationsIsAHyperEdge) {
    // `u.age < o.amount` plus `p.price > u.age` … build a single conjunct over
    // three relations to check applicability is a set test, not a pair test.
    PlanBuilder b(Catalog::sampleCatalog());
    b.declare(0, "users", "u");
    b.declare(1, "orders", "o");
    b.declare(2, "products", "p");
    auto inner = b.join(b.scan("users", 0, "u"), b.scan("orders", 1, "o"),
                        PlanBuilder::eq(b.col(0, "id"), b.col(1, "user_id")));
    // (u.age + o.amount) > p.price references all three relations at once.
    auto ternary = PlanBuilder::gt(
        PlanBuilder::bin(BinaryOperator::Add, b.col(0, "age"), b.col(1, "amount")),
        b.col(2, "price"));
    auto outer = b.join(std::move(inner), b.scan("products", 2, "p"), std::move(ternary));
    const LogicalPlan plan = b.finish(b.project(std::move(outer), exprs(b.col(0, "name"))));

    auto region = extractJoinRegion(plan.root().children[0] ? *plan.root().children[0]
                                                            : plan.root());
    ASSERT_TRUE(region.has_value());
    ASSERT_EQ(region->graph.conditions().size(), 2u);
    const JoinCondition* hyper = nullptr;
    for (const auto& c : region->graph.conditions()) {
        if (relationSetSize(c.relations) == 3) hyper = &c;
    }
    ASSERT_NE(hyper, nullptr) << "the three-relation condition should be kept whole";
    // It cannot be applied to a join of {u} and {o} — it reaches outside.
    EXPECT_FALSE(hyper->connects(relationSetOf(0), relationSetOf(1)));
    // It CAN be applied to a join of {u,o} and {p}.
    EXPECT_TRUE(hyper->connects(relationSetOf(0) | relationSetOf(1), relationSetOf(2)));
    // And it is not a connector when both sides are inside one input.
    EXPECT_FALSE(hyper->connects(relationSetOf(0) | relationSetOf(1) | relationSetOf(2), 0));
}

// -------------------------------------------------------------- extraction ---

TEST(JoinGraph, ExtractionDoesNotMutateTheOriginalPlan) {
    auto r = runPipeline(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
        "JOIN products p ON o.product_id = p.id");
    ASSERT_TRUE(r.ok());
    PlanPrintOptions ids;
    ids.showNodeIds = true;
    const std::string before = printLogicalPlan(*r.plan, ids);
    auto region = regionOf(r);
    ASSERT_TRUE(region.has_value());
    EXPECT_EQ(printLogicalPlan(*r.plan, ids), before);
}

TEST(JoinGraph, LeafSubtreesCarryPushedDownFiltersAndProjections) {
    // After Milestone 4 a relation's input is Project(Filter(Scan)); the graph
    // node is that whole chain, so reordering cannot undo either rule.
    auto o = optimizeSql(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id WHERE o.amount > 100");
    ASSERT_TRUE(o.pipeline.ok());
    const PlanNode* join = nullptr;
    forEachNode(o.after(), [&](const PlanNode& n) {
        if (join == nullptr && n.op == L::LogicalJoin) join = &n;
    });
    ASSERT_NE(join, nullptr);
    auto region = extractJoinRegion(*join);
    ASSERT_TRUE(region.has_value());
    bool sawFilter = false;
    for (const auto& rel : region->graph.relations()) {
        forEachNode(*rel.subtree, [&](const PlanNode& n) {
            if (n.op == L::LogicalFilter) sawFilter = true;
        });
    }
    EXPECT_TRUE(sawFilter) << "the pushed-down filter travels with its relation";
}

TEST(JoinGraph, SingleRelationIsNotAJoinRegion) {
    auto r = runPipeline("SELECT name FROM users WHERE age > 20");
    ASSERT_TRUE(r.ok());
    EXPECT_FALSE(regionOf(r).has_value());
    EXPECT_FALSE(extractJoinRegion(r.root()).has_value());
}

TEST(JoinGraph, OuterJoinIsNotAJoinRegion) {
    PlanBuilder b(Catalog::sampleCatalog());
    b.declare(0, "users", "u");
    b.declare(1, "orders", "o");
    auto j = b.join(b.scan("users", 0, "u"), b.scan("orders", 1, "o"),
                    PlanBuilder::eq(b.col(0, "id"), b.col(1, "user_id")), JoinType::LeftOuter);
    const LogicalPlan plan = b.finish(b.project(std::move(j), exprs(b.col(0, "name"))));
    EXPECT_FALSE(extractJoinRegion(*plan.root().children[0]).has_value())
        << "outer joins are never reordered";
}

TEST(JoinGraph, SignatureIgnoresNodeIdsAndConditionOrder) {
    auto a = runPipeline(
        "SELECT u.name FROM users u JOIN accounts x ON u.id = x.id AND u.name = x.name");
    auto c = runPipeline(
        "SELECT u.name FROM users u JOIN accounts x ON u.name = x.name AND u.id = x.id");
    ASSERT_TRUE(a.ok());
    ASSERT_TRUE(c.ok());
    auto ra = regionOf(a);
    auto rc = regionOf(c);
    ASSERT_TRUE(ra.has_value());
    ASSERT_TRUE(rc.has_value());
    EXPECT_EQ(ra->originalSignature, rc->originalSignature)
        << "the same tree written with conditions in another order is the same plan";
}
