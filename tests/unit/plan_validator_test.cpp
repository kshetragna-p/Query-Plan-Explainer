#include <gtest/gtest.h>

#include "opt_helpers.hpp"

using namespace qpe;
using namespace qpe::test;

TEST(PlanValidator, AcceptsPlannerOutput) {
    auto r = runPipeline("SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id WHERE o.amount > 1");
    ASSERT_TRUE(r.ok());
    EXPECT_TRUE(validatePlan(*r.plan).empty());
}

TEST(PlanValidator, RejectsPredicateOnMissingColumn) {
    PlanBuilder b(Catalog::sampleCatalog());
    b.declare(0, "users", "u");
    b.declare(1, "orders", "o");
    auto users  = b.scan("users", 0, "u");
    auto orders = b.scan("orders", 1, "o");
    auto amount = b.col(1, "amount");
    // A filter on `orders` placed above the `users` scan: exactly the bug a
    // wrong pushdown would introduce.
    auto bad = b.filter(std::move(users), PlanBuilder::gt(std::move(amount), PlanBuilder::lit(1)));
    auto j = b.join(std::move(bad), std::move(orders), PlanBuilder::eq(b.col(0, "id"), b.col(1, "user_id")));
    const LogicalPlan plan = b.finish(std::move(j));
    const auto problems = validatePlan(plan);
    ASSERT_EQ(problems.size(), 1u);
    EXPECT_NE(problems[0].find("not computable"), std::string::npos);
}

TEST(PlanValidator, RejectsDuplicateIds) {
    PlanBuilder b(Catalog::sampleCatalog());
    b.declare(0, "users", "u");
    auto s = b.scan("users", 0, "u");
    auto f = b.filter(std::move(s), PlanBuilder::gt(b.col(0, "age"), PlanBuilder::lit(1)));
    f->id = f->children[0]->id;
    const LogicalPlan plan = b.finish(std::move(f));
    bool sawDuplicate = false;
    for (const auto& p : validatePlan(plan)) sawDuplicate |= p.find("duplicate") != std::string::npos;
    EXPECT_TRUE(sawDuplicate);
}

TEST(PlanValidator, RejectsStaleRelationSet) {
    PlanBuilder b(Catalog::sampleCatalog());
    b.declare(0, "users", "u");
    b.declare(1, "orders", "o");
    auto j = b.join(b.scan("users", 0, "u"), b.scan("orders", 1, "o"),
                    PlanBuilder::eq(b.col(0, "id"), b.col(1, "user_id")));
    j->relations = relationSetOf(0);   // forgot to recompute after a rewrite
    const LogicalPlan plan = b.finish(std::move(j));
    EXPECT_FALSE(validatePlan(plan).empty());
}

TEST(PlanValidator, RejectsIdAtOrAboveNextNodeId) {
    PlanBuilder b(Catalog::sampleCatalog());
    b.declare(0, "users", "u");
    auto s = b.scan("users", 0, "u");
    const LogicalPlan plan(std::move(s), 1);   // scan has id 1, next is also 1
    EXPECT_FALSE(validatePlan(plan).empty());
}
