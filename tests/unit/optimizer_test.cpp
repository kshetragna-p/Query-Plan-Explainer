// The optimizer driver: fixpoint, event ownership, before/after, safety net.

#include <gtest/gtest.h>

#include "json/serialize_optimizer.hpp"
#include "opt_helpers.hpp"

using namespace qpe;
using namespace qpe::test;
using L = LogicalOperatorType;

namespace {
const char* kJoinQuery =
    "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
    "WHERE u.age > 30 AND o.amount > 100 AND (u.city = 'A' OR o.status = 'paid')";
}

// ---------------------------------------------------------------- fixpoint ---

TEST(Optimizer, ConvergesInTwoPassesWhenSomethingMoves) {
    auto o = optimizeSql(kJoinQuery);
    EXPECT_TRUE(o.result.reachedFixpoint);
    EXPECT_EQ(o.result.passes, 2);   // one to rewrite, one to confirm
}

TEST(Optimizer, ConvergesInOnePassWhenNothingMoves) {
    auto o = optimizeSql("SELECT name FROM users WHERE age > 1");
    EXPECT_TRUE(o.result.reachedFixpoint);
    EXPECT_EQ(o.result.passes, 1);
    EXPECT_TRUE(o.result.rulesApplied.empty());
}

TEST(Optimizer, IsIdempotent) {
    auto o = optimizeSql(kJoinQuery);
    const auto again = optimizePlan(*o.result.optimizedPlan);
    EXPECT_EQ(printLogicalPlan(o.after()), printLogicalPlan(again.optimizedPlan->root()));
    EXPECT_EQ(again.count(EventOutcome::Pushed), 0u);
    EXPECT_EQ(again.count(EventOutcome::MergedIntoJoin), 0u);
    EXPECT_EQ(again.count(EventOutcome::FiltersMerged), 0u);
    EXPECT_EQ(again.passes, 1);
}

namespace {
/// A rule that claims to change the plan forever — models a buggy rule pair.
class AlwaysChanges final : public OptimizationRule {
public:
    const char* name() const override { return "AlwaysChanges"; }
    RuleResult apply(PlanNodePtr root, RuleContext&) const override {
        return {std::move(root), true};
    }
};

/// A rule that breaks the plan: it points a filter at a column that does not
/// exist in its input.
class Corrupts final : public OptimizationRule {
public:
    const char* name() const override { return "Corrupts"; }
    RuleResult apply(PlanNodePtr root, RuleContext&) const override {
        auto f = std::make_unique<PlanNode>(LogicalOperatorType::LogicalFilter);
        f->id = 999;
        auto col = std::make_unique<BoundExpression>(BoundExprKind::ColumnRef);
        col->relation = 7;          // no such relation in the plan
        col->columnName = "ghost";
        col->type = DataType::Boolean;
        col->relations = relationSetOf(7);
        f->predicate = std::move(col);
        f->children.push_back(std::move(root));
        f->recomputeDerivedFields();
        return {std::move(f), true};
    }
};
}  // namespace

TEST(Optimizer, PassCapStopsANonConvergingRuleSet) {
    auto p = runPipeline("SELECT name FROM users");
    ASSERT_TRUE(p.ok());
    Optimizer opt;
    opt.addRule(std::make_unique<AlwaysChanges>());
    opt.setMaxPasses(5);
    const auto r = opt.optimize(*p.plan);
    EXPECT_FALSE(r.reachedFixpoint);
    EXPECT_EQ(r.passes, 5);
}

TEST(Optimizer, FallsBackToOriginalWhenARuleProducesAnInvalidPlan) {
    auto p = runPipeline("SELECT name FROM users WHERE age > 1");
    ASSERT_TRUE(p.ok());
    Optimizer opt;
    opt.addRule(std::make_unique<Corrupts>());
    opt.setMaxPasses(1);
    const auto r = opt.optimize(*p.plan);
    EXPECT_TRUE(r.fellBack);
    EXPECT_FALSE(r.validationErrors.empty());
    // A slower plan is acceptable; a wrong one is not.
    EXPECT_EQ(printLogicalPlan(r.optimizedPlan->root()), printLogicalPlan(p.plan->root()));
}

// ------------------------------------------------------------ before/after ---

TEST(Optimizer, DoesNotMutateItsInput) {
    auto p = runPipeline(kJoinQuery);
    ASSERT_TRUE(p.ok());
    PlanPrintOptions ids;
    ids.showNodeIds = true;
    const std::string before = printLogicalPlan(*p.plan, ids);
    (void)optimizePlan(*p.plan);
    EXPECT_EQ(printLogicalPlan(*p.plan, ids), before);
}

TEST(Optimizer, OriginalPlanInResultIsTheUnoptimizedPlan) {
    auto o = optimizeSql(kJoinQuery);
    PlanPrintOptions ids;
    ids.showNodeIds = true;
    EXPECT_EQ(printLogicalPlan(o.before(), ids), printLogicalPlan(*o.pipeline.plan, ids));
}

TEST(Optimizer, EveryNonFilterNodeKeepsItsId) {
    // Filters may dissolve and re-form; every other node is the same node.
    auto o = optimizeSql(kJoinQuery);
    forEachNode(o.before(), [&](const PlanNode& n) {
        if (n.op == L::LogicalFilter) return;
        const PlanNode* m = findNode(o.after(), n.id);
        ASSERT_NE(m, nullptr) << "node #" << n.id << " disappeared";
        EXPECT_EQ(m->op, n.op);
    });
}

TEST(Optimizer, NodeIdsStayUniqueAfterMinting) {
    auto o = optimizeSql(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id AND o.status = 'paid' "
        "AND u.active = TRUE JOIN accounts a ON a.id = u.id WHERE a.balance > 1 AND u.age > 1");
    ASSERT_TRUE(o.pipeline.ok());
    EXPECT_TRUE(o.result.validationErrors.empty());   // validator checks uniqueness
    std::set<NodeId> ids;
    forEachNode(o.after(), [&](const PlanNode& n) { EXPECT_TRUE(ids.insert(n.id).second); });
}

// ------------------------------------------------------------------ events ---

TEST(Optimizer, EventsAreSequencedByTheDriver) {
    auto o = optimizeSql(kJoinQuery);
    ASSERT_FALSE(o.result.events.empty());
    for (size_t i = 0; i < o.result.events.size(); ++i) {
        EXPECT_EQ(o.result.events[i].sequence, static_cast<int>(i + 1));
        EXPECT_TRUE(o.result.events[i].ruleName == "PredicatePushdown" ||
                    o.result.events[i].ruleName == "ProjectionPruning")
            << o.result.events[i].ruleName;
    }
}

TEST(Optimizer, EveryEventIsFullyExplained) {
    auto o = optimizeSql(kJoinQuery);
    for (const auto& e : o.result.events) {
        // A pruning event is about columns, not a predicate.
        // Braces are required: EXPECT_FALSE expands to an if/else, so an
        // unbraced body here binds the macro's else to our if.
        if (e.outcome != EventOutcome::ColumnsPruned) {
            EXPECT_FALSE(e.predicate.empty());
        }
        EXPECT_FALSE(e.before.empty());
        EXPECT_FALSE(e.after.empty());
        EXPECT_GT(e.reason.size(), 60u);
        EXPECT_NE(e.fromNode, 0u);
        EXPECT_NE(e.toNode, 0u);
        EXPECT_GE(e.affectedNodes.size(), 2u);
        EXPECT_FALSE(e.costImpact.has_value()) << "cost model is Milestone 6";
    }
}

TEST(Optimizer, ReasonsAreGeneratedFromStructure) {
    // Architecture Decision 10: the explanation must name the actual relation,
    // the actual join, and the actual law — not a canned sentence.
    auto o = optimizeSql(kJoinQuery);
    const auto* pushed = eventFor(o.result, "(o.amount > 100)");
    ASSERT_NE(pushed, nullptr);
    EXPECT_NE(pushed->reason.find("`orders AS o`"), std::string::npos);
    EXPECT_NE(pushed->reason.find("join #"), std::string::npos);
    EXPECT_NE(pushed->reason.find("σ_p(R ⋈ S)"), std::string::npos);

    const auto* merged = eventFor(o.result, "((u.city = 'A') OR (o.status = 'paid'))");
    ASSERT_NE(merged, nullptr);
    EXPECT_EQ(merged->outcome, EventOutcome::MergedIntoJoin);
    EXPECT_NE(merged->reason.find("`users AS u` and `orders AS o`"), std::string::npos);
}

TEST(Optimizer, BlockedNotesAppearOnceNotOncePerPass) {
    PlanBuilder b(Catalog::sampleCatalog());
    b.declare(0, "users", "u");
    b.declare(1, "orders", "o");
    auto j = b.join(b.scan("users", 0, "u"), b.scan("orders", 1, "o"),
                    PlanBuilder::eq(b.col(0, "id"), b.col(1, "user_id")));
    auto lim = b.limit(std::move(j), 3);
    auto f = b.filter(std::move(lim), PlanBuilder::gt(b.col(0, "age"), PlanBuilder::lit(1)));
    const LogicalPlan plan = b.finish(b.project(std::move(f), exprs(b.col(0, "name"))));
    const auto r = optimizePlan(plan);
    EXPECT_EQ(r.count(EventOutcome::Blocked), 1u);
}

TEST(Optimizer, EventNodesFollowTheDocumentedContract) {
    // See OptimizationEvent: which tree each ID refers to depends on the outcome,
    // because a later rule can narrow a node an earlier rule created.
    auto o = optimizeSql(kJoinQuery);
    ASSERT_FALSE(o.result.events.empty());
    for (const auto& e : o.result.events) {
        EXPECT_NE(findNode(o.after(), e.toNode), nullptr)
            << "toNode should be in the optimized plan (event " << e.sequence << ")";
        if (e.outcome == EventOutcome::ColumnsPruned) {
            EXPECT_NE(findNode(o.after(), e.fromNode), nullptr)
                << "a pruning event's fromNode is a node in the optimized plan";
        } else {
            EXPECT_NE(findNode(o.before(), e.fromNode), nullptr)
                << "a predicate event's fromNode is a node in the original plan";
        }
        for (NodeId id : e.affectedNodes) {
            EXPECT_TRUE(findNode(o.before(), id) != nullptr || findNode(o.after(), id) != nullptr)
                << "affected node #" << id << " is in neither plan";
        }
    }
}

// -------------------------------------------------------------------- JSON ---

TEST(OptimizerJson, CarriesBothPlansEventsAndSummary) {
    auto o = optimizeSql(kJoinQuery);
    const std::string doc = optimizationResultToJson(o.result, false);
    EXPECT_NE(doc.find(R"("originalPlan":{)"), std::string::npos);
    EXPECT_NE(doc.find(R"("optimizedPlan":{)"), std::string::npos);
    EXPECT_NE(doc.find(R"("events":[{)"), std::string::npos);
    EXPECT_NE(doc.find(R"("outcome":"Pushed")"), std::string::npos);
    EXPECT_NE(doc.find(R"("outcome":"MergedIntoJoin")"), std::string::npos);
    EXPECT_NE(doc.find(R"("rule":"PredicatePushdown")"), std::string::npos);
    EXPECT_NE(doc.find(R"("costImpact":null)"), std::string::npos);
    EXPECT_NE(doc.find(R"("summary":{"passes":2)"), std::string::npos);
    EXPECT_NE(doc.find(R"("fellBack":false)"), std::string::npos);
}

TEST(OptimizerJson, AffectedNodesAreIntegers) {
    auto o = optimizeSql(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id WHERE o.amount > 100");
    const std::string doc = optimizationResultToJson(o.result, false);
    EXPECT_NE(doc.find(R"("affectedNodes":[4,3,2])"), std::string::npos) << doc;
}
