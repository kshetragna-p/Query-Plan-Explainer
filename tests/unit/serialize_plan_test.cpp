// JSON serialization of relational algebra and logical plans.
//
// These assert on the CONTRACT the frontend will consume. Nothing
// implementation-specific may leak across: no pointers, no enum integers, no
// raw bitmasks that JavaScript cannot represent exactly.

#include <gtest/gtest.h>

#include "json/serialize_plan.hpp"
#include "plan_helpers.hpp"

using namespace qpe;
using namespace qpe::test;

namespace {
bool has(const std::string& doc, const std::string& fragment) {
    return doc.find(fragment) != std::string::npos;
}
}  // namespace

TEST(PlanJson, MatchesDocumentedShape) {
    auto r = runPipeline(
        "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE o.amount > 100");
    ASSERT_TRUE(r.ok()) << r.firstError();
    const std::string doc = logicalPlanToJson(*r.plan, false);

    EXPECT_TRUE(has(doc, R"("type":"LogicalProject")"));
    EXPECT_TRUE(has(doc, R"("type":"LogicalFilter")"));
    EXPECT_TRUE(has(doc, R"("type":"LogicalJoin")"));
    EXPECT_TRUE(has(doc, R"("type":"LogicalScan")"));
    EXPECT_TRUE(has(doc, R"("id":)"));
    EXPECT_TRUE(has(doc, R"("children":)"));
    EXPECT_TRUE(has(doc, R"("outputSchema":)"));
}

TEST(PlanJson, FilterCarriesStructuredPredicate) {
    // The milestone's example: a predicate as a tree, not a string.
    auto r = runPipeline("SELECT name FROM users WHERE age > 20");
    ASSERT_TRUE(r.ok());
    const std::string doc = logicalPlanToJson(*r.plan, false);
    EXPECT_TRUE(has(doc, R"("predicate":)"));
    EXPECT_TRUE(has(doc, R"("type":"BinaryExpression")"));
    EXPECT_TRUE(has(doc, R"("symbol":">")"));
    EXPECT_TRUE(has(doc, R"("type":"ColumnRef")"));
    EXPECT_TRUE(has(doc, R"("value":20)"));
}

TEST(PlanJson, ColumnRefIsResolvedNotAString) {
    // The whole value of binding: a JSON column reference carries the resolved
    // relation and index, so the frontend never has to re-resolve names.
    auto r = runPipeline("SELECT u.name FROM users u");
    ASSERT_TRUE(r.ok());
    const std::string doc = logicalPlanToJson(*r.plan, false);
    EXPECT_TRUE(has(doc, R"("relation":0)"));
    EXPECT_TRUE(has(doc, R"("columnIndex":1)"));
    EXPECT_TRUE(has(doc, R"("column":"name")"));
    EXPECT_TRUE(has(doc, R"("qualifier":"u")"));
}

TEST(PlanJson, RelationSetIsAnArrayNotABitmask) {
    // A 64-bit bitmask would lose precision as a JavaScript number. Emitting
    // an array of ids keeps it exact and readable.
    auto r = runPipeline(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id");
    ASSERT_TRUE(r.ok());
    const std::string doc = logicalPlanToJson(*r.plan, false);
    EXPECT_TRUE(has(doc, R"("relations":[0,1])"));
}

TEST(PlanJson, EstimatesPresentButNull) {
    // Stable shape: the key always exists, so the frontend never tests for
    // presence as well as null.
    auto r = runPipeline("SELECT name FROM users");
    ASSERT_TRUE(r.ok());
    const std::string doc = logicalPlanToJson(*r.plan, false);
    EXPECT_TRUE(has(doc, R"("estimates":{"rows":null)"));
    EXPECT_TRUE(has(doc, R"("totalCost":null)"));
    EXPECT_TRUE(has(doc, R"("actualRows":null)"));
}

TEST(PlanJson, SchemaColumnsCarryTypeAndOrigin) {
    auto r = runPipeline("SELECT u.name FROM users u");
    ASSERT_TRUE(r.ok());
    const std::string doc = logicalPlanToJson(*r.plan, false);
    EXPECT_TRUE(has(doc, R"("type":"STRING")"));
    EXPECT_TRUE(has(doc, R"("displayName":"u.name")"));
    EXPECT_TRUE(has(doc, R"("derived":false)"));
}

TEST(PlanJson, DerivedColumnIsMarked) {
    auto r = runPipeline("SELECT age + 1 AS next FROM users");
    ASSERT_TRUE(r.ok());
    const std::string doc = logicalPlanToJson(*r.plan, false);
    EXPECT_TRUE(has(doc, R"("derived":true)"));
    EXPECT_TRUE(has(doc, R"("displayName":"next")"));
}

TEST(PlanJson, AggregateSeparatesKeysFromAggregates) {
    auto r = runPipeline("SELECT user_id, COUNT(*) FROM orders GROUP BY user_id");
    ASSERT_TRUE(r.ok());
    const std::string doc = logicalPlanToJson(*r.plan, false);
    EXPECT_TRUE(has(doc, R"("groupingKeys":)"));
    EXPECT_TRUE(has(doc, R"("aggregates":)"));
    EXPECT_TRUE(has(doc, R"("function":"COUNT")"));
    EXPECT_TRUE(has(doc, R"("countStar":true)"));
}

TEST(PlanJson, SortCarriesDirection) {
    auto r = runPipeline("SELECT name FROM users ORDER BY name DESC");
    ASSERT_TRUE(r.ok());
    EXPECT_TRUE(has(logicalPlanToJson(*r.plan, false), R"("direction":"DESC")"));
}

TEST(PlanJson, LimitCarriesCount) {
    auto r = runPipeline("SELECT name FROM users LIMIT 42");
    ASSERT_TRUE(r.ok());
    EXPECT_TRUE(has(logicalPlanToJson(*r.plan, false), R"("count":42)"));
}

TEST(PlanJson, JoinCarriesTypeAndCondition) {
    auto r = runPipeline(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id");
    ASSERT_TRUE(r.ok());
    const std::string doc = logicalPlanToJson(*r.plan, false);
    EXPECT_TRUE(has(doc, R"("joinType":"INNER")"));
    EXPECT_TRUE(has(doc, R"("condition":)"));
}

TEST(PlanJson, EnumsAreStringsNotIntegers) {
    // Emitting enum integers would couple the frontend to C++ declaration order.
    auto r = runPipeline("SELECT name FROM users WHERE age > 20");
    ASSERT_TRUE(r.ok());
    const std::string doc = logicalPlanToJson(*r.plan, false);
    EXPECT_TRUE(has(doc, R"("operator":"Greater")"));
    EXPECT_TRUE(has(doc, R"("dataType":"INTEGER")"));
    EXPECT_FALSE(has(doc, R"("operator":3)"));
}

TEST(PlanJson, CarriesAlgebraOperatorAlongsideLogicalType) {
    // Both views in one document, so the frontend needs only one traversal.
    auto r = runPipeline("SELECT name FROM users WHERE age > 1");
    ASSERT_TRUE(r.ok());
    const std::string doc = logicalPlanToJson(*r.plan, false);
    EXPECT_TRUE(has(doc, R"("algebraOperator":"Selection")"));
    EXPECT_TRUE(has(doc, R"("algebraOperator":"Projection")"));
}

TEST(AlgebraJson, SerializesWithSymbols) {
    auto r = runPipeline("SELECT name FROM users WHERE age > 20");
    ASSERT_TRUE(r.ok());
    const std::string doc = relationalAlgebraToJson(*r.algebra, false);
    EXPECT_TRUE(has(doc, R"("type":"Projection")"));
    EXPECT_TRUE(has(doc, R"("type":"Selection")"));
    EXPECT_TRUE(has(doc, R"("type":"TableScan")"));
    EXPECT_TRUE(has(doc, R"("symbol":")"));
}

TEST(AlgebraJson, TableScanCarriesAliasAndRelation) {
    auto r = runPipeline("SELECT u.name FROM users u");
    ASSERT_TRUE(r.ok());
    const std::string doc = relationalAlgebraToJson(*r.algebra, false);
    EXPECT_TRUE(has(doc, R"("table":"users")"));
    EXPECT_TRUE(has(doc, R"("alias":"u")"));
    EXPECT_TRUE(has(doc, R"("relation":0)"));
}

TEST(PlanJson, NoRawPointersOrAddressesLeak) {
    auto r = runPipeline("SELECT name FROM users");
    ASSERT_TRUE(r.ok());
    const std::string doc = logicalPlanToJson(*r.plan, false);
    EXPECT_FALSE(has(doc, "0x"));
}

TEST(PlanJson, SelfJoinColumnsAreDistinguishable) {
    // In JSON, the two `amount` columns of a self-join must be tellable apart —
    // which only the relation id can do.
    auto r = runPipeline(
        "SELECT o1.amount, o2.amount FROM orders o1 JOIN orders o2 "
        "ON o1.user_id = o2.user_id");
    ASSERT_TRUE(r.ok()) << r.firstError();
    const std::string doc = logicalPlanToJson(*r.plan, false);
    EXPECT_TRUE(has(doc, R"("qualifier":"o1")"));
    EXPECT_TRUE(has(doc, R"("qualifier":"o2")"));
    EXPECT_TRUE(has(doc, R"("relations":[0,1])"));
}
