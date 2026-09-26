#include <gtest/gtest.h>

#include "opt_helpers.hpp"

using namespace qpe;
using namespace qpe::test;

namespace {
BoundExprPtr whereOf(const std::string& sql) {
    auto r = runPipeline(sql);
    EXPECT_TRUE(r.ok()) << r.firstError();
    return r.bound->whereClause->clone();
}
}  // namespace

TEST(PredicateUtils, SplitSingle) {
    auto w = whereOf("SELECT name FROM users WHERE age > 1");
    EXPECT_EQ(splitConjuncts(*w).size(), 1u);
}

TEST(PredicateUtils, SplitFlattensNestedAnds) {
    auto w = whereOf("SELECT name FROM users WHERE age > 1 AND (age < 9 AND (city = 'A' AND active))");
    EXPECT_EQ(splitConjuncts(*w).size(), 4u);
}

TEST(PredicateUtils, SplitNeverBreaksAnOr) {
    auto w = whereOf("SELECT name FROM users WHERE (age > 1 AND age < 9) OR city = 'A'");
    EXPECT_EQ(splitConjuncts(*w).size(), 1u);
}

TEST(PredicateUtils, SplitThenCombineRoundTrips) {
    auto w = whereOf("SELECT name FROM users WHERE age > 1 AND city = 'A' AND active");
    auto combined = combineConjuncts(splitConjuncts(*w));
    EXPECT_EQ(boundExpressionToString(*combined), boundExpressionToString(*w));
    EXPECT_EQ(combined->relations, w->relations);
    EXPECT_EQ(combined->type, DataType::Boolean);
}

TEST(PredicateUtils, CombineEmptyIsNull) {
    EXPECT_EQ(combineConjuncts({}), nullptr);
}

TEST(PredicateUtils, ComputabilityIsByRelationNotByName) {
    // o1.amount and o2.amount share a name; only relation id tells them apart.
    auto r = runPipeline(
        "SELECT o1.id FROM orders o1 JOIN orders o2 ON o1.user_id = o2.user_id "
        "WHERE o2.amount > 5");
    ASSERT_TRUE(r.ok());
    const auto& join = *childAt(r.root(), 2);
    ASSERT_EQ(join.op, LogicalOperatorType::LogicalJoin);
    const auto& o1 = join.children[0]->outputSchema;
    const auto& o2 = join.children[1]->outputSchema;
    EXPECT_FALSE(isComputableFrom(*r.bound->whereClause, o1));
    EXPECT_TRUE(isComputableFrom(*r.bound->whereClause, o2));
}

TEST(PredicateUtils, DetectsScalarFunctions) {
    auto yes = whereOf("SELECT name FROM users WHERE LENGTH(name) > 1");
    auto no  = whereOf("SELECT name FROM users WHERE age > 1");
    EXPECT_TRUE(containsScalarFunction(*yes));
    EXPECT_FALSE(containsScalarFunction(*no));
}
