// The plan comparison layer.
//
// The property under test throughout: **our cost units and PostgreSQL's cost units are
// never combined**. Everything else here is bookkeeping; that one thing is the reason
// the layer exists in this shape.

#include <gtest/gtest.h>

#include <memory>

#include "compare/plan_comparison.hpp"
#include "cost/statistics_cost_estimator.hpp"
#include "db/postgres_plan.hpp"
#include "opt/optimizer.hpp"
#include "physical/physical_planner.hpp"
#include "plan_helpers.hpp"

using namespace qpe;
using namespace qpe::test;

namespace {

/// Build our optimized physical plan for a query, against the fixture statistics.
struct OurSide {
    PipelineResult                           pipeline;
    std::shared_ptr<StatisticsCostEstimator> estimator;
    OptimizationResult                       optimization;
    PhysicalPlanPtr                          plan;

    bool ok() const { return plan != nullptr; }
};

OurSide ourPlanFor(const std::string& sql) {
    OurSide out;
    out.pipeline = runPipeline(sql);
    if (!out.pipeline.ok()) return out;

    auto stats = std::make_shared<InMemoryStatisticsCatalog>(
        InMemoryStatisticsCatalog::sampleStatistics());
    out.estimator = std::make_shared<StatisticsCostEstimator>(stats);
    out.estimator->setRelationNames(
        CardinalityEstimator::collectRelationNames(out.pipeline.plan->root()));

    out.optimization = Optimizer::withDefaultRules(out.estimator).optimize(*out.pipeline.plan);
    PhysicalPlanner planner(*out.estimator);
    out.plan = planner.plan(*out.optimization.optimizedPlan).plan;
    return out;
}

const char* kPgExplain = R"JSON([
  {
    "Plan": {
      "Node Type": "Hash Join",
      "Join Type": "Inner",
      "Total Cost": 6230.01,
      "Plan Rows": 172296,
      "Plans": [
        { "Node Type": "Seq Scan", "Relation Name": "orders", "Alias": "o",
          "Total Cost": 3971.00, "Plan Rows": 181162 },
        { "Node Type": "Hash", "Total Cost": 1189.00, "Plan Rows": 47553,
          "Plans": [
            { "Node Type": "Seq Scan", "Relation Name": "users", "Alias": "u",
              "Total Cost": 1189.00, "Plan Rows": 47553 }
          ]
        }
      ]
    }
  }
])JSON";

const char* kPgExplainAnalyze = R"JSON([
  {
    "Plan": {
      "Node Type": "Hash Join",
      "Join Type": "Inner",
      "Total Cost": 6230.01,
      "Plan Rows": 172296,
      "Actual Rows": 172464,
      "Actual Loops": 1,
      "Actual Total Time": 129.742,
      "Plans": [
        { "Node Type": "Seq Scan", "Relation Name": "orders", "Alias": "o",
          "Total Cost": 3971.00, "Plan Rows": 181162,
          "Actual Rows": 181186, "Actual Loops": 1, "Actual Total Time": 34.132 },
        { "Node Type": "Seq Scan", "Relation Name": "users", "Alias": "u",
          "Total Cost": 1189.00, "Plan Rows": 47553,
          "Actual Rows": 47591, "Actual Loops": 1, "Actual Total Time": 10.096 }
      ]
    },
    "Planning Time": 1.141,
    "Execution Time": 135.979
  }
])JSON";

const std::string kSql =
    "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id "
    "WHERE u.age > 25 AND o.amount > 100";

}  // namespace

// ------------------------------------------------------------- Measurement -----

TEST(Measurement, RowsAreComparableAcrossSources) {
    // A row is a row, whoever counted it. This is what makes estimate-vs-actual
    // meaningful at all.
    const Measurement ourRows{Measurement::Source::OurEstimate, Measurement::Unit::Rows, 100};
    const Measurement pgRows{Measurement::Source::PostgresEstimate, Measurement::Unit::Rows, 110};
    const Measurement actual{Measurement::Source::PostgresActual, Measurement::Unit::Rows, 105};

    EXPECT_TRUE(Measurement::comparable(ourRows, pgRows));
    EXPECT_TRUE(Measurement::comparable(ourRows, actual));
    EXPECT_TRUE(Measurement::comparable(pgRows, actual));
}

TEST(Measurement, CostUnitsAreNotComparableAcrossSources) {
    // The central rule of this milestone, enforced by the type rather than by a comment.
    const Measurement ourCost{Measurement::Source::OurEstimate,
                              Measurement::Unit::OurCostUnits, 10136.92};
    const Measurement pgCost{Measurement::Source::PostgresEstimate,
                             Measurement::Unit::PostgresCostUnits, 6230.01};

    EXPECT_FALSE(Measurement::comparable(ourCost, pgCost))
        << "our cost units and PostgreSQL's are unrelated scales";
    // Comparable with another measurement of the same kind from the same model.
    const Measurement ourOtherCost{Measurement::Source::OurEstimate,
                                   Measurement::Unit::OurCostUnits, 500.0};
    EXPECT_TRUE(Measurement::comparable(ourCost, ourOtherCost));
}

TEST(Measurement, MillisecondsAreComparableBecauseTimeIsPhysical) {
    const Measurement a{Measurement::Source::PostgresActual, Measurement::Unit::Milliseconds,
                        10.0};
    const Measurement b{Measurement::Source::PostgresActual, Measurement::Unit::Milliseconds,
                        20.0};
    EXPECT_TRUE(Measurement::comparable(a, b));
}

TEST(Measurement, DescribeNamesBothTheUnitAndTheSource) {
    const Measurement m{Measurement::Source::OurEstimate, Measurement::Unit::OurCostUnits,
                        1234.5};
    const std::string described = m.describe();
    EXPECT_NE(described.find("our cost units"), std::string::npos) << described;
    EXPECT_NE(described.find("our estimate"), std::string::npos) << described;
}

// ------------------------------------------------- our plan is preserved -------

TEST(PlanComparison, OurPlanIsPreservedIntact) {
    OurSide ours = ourPlanFor(kSql);
    ASSERT_TRUE(ours.ok()) << ours.pipeline.firstError();

    auto pgParsed = parseExplainJson(kPgExplain);
    ASSERT_TRUE(pgParsed.ok());

    PlanComparison c = PlanComparer::compare(kSql, ours.plan->root(), &*pgParsed);

    ASSERT_NE(c.ourPlan, nullptr);
    // Owned, so the comparison outlives the planner that built it.
    EXPECT_NE(c.ourPlan.get(), &ours.plan->root());
    EXPECT_EQ(c.ourPlan->label(), ours.plan->root().label());
    EXPECT_EQ(c.ourNodeCount(), 8u);
}

TEST(PlanComparison, PostgresPlanIsPreservedInItsOwnVocabulary) {
    OurSide ours = ourPlanFor(kSql);
    ASSERT_TRUE(ours.ok());
    auto pgParsed = parseExplainJson(kPgExplain);
    ASSERT_TRUE(pgParsed.ok());

    PlanComparison c = PlanComparer::compare(kSql, ours.plan->root(), &*pgParsed);

    ASSERT_NE(c.postgresPlan, nullptr);
    // "Hash Join" and "Hash", not PhysicalHashJoin. PostgreSQL's node names survive,
    // including `Hash`, which we have no counterpart for at all.
    EXPECT_EQ(c.postgresPlan->nodeType, "Hash Join");
    EXPECT_EQ(c.postgresNodeCount(), 4u);
    bool sawHashNode = false;
    for (const auto& child : c.postgresPlan->children) {
        if (child->nodeType == "Hash") sawHashNode = true;
    }
    EXPECT_TRUE(sawHashNode) << "a node we do not model must not be dropped";
}

// -------------------------------------------- estimates stay separate ----------

TEST(PlanComparison, EstimatedCostsAreKeptApartWithTheirUnits) {
    OurSide ours = ourPlanFor(kSql);
    ASSERT_TRUE(ours.ok());
    auto pgParsed = parseExplainJson(kPgExplain);
    ASSERT_TRUE(pgParsed.ok());

    PlanComparison c = PlanComparer::compare(kSql, ours.plan->root(), &*pgParsed);

    ASSERT_TRUE(c.ourEstimatedCost.has_value());
    ASSERT_TRUE(c.postgresEstimatedCost.has_value());
    EXPECT_EQ(c.ourEstimatedCost->unit, Measurement::Unit::OurCostUnits);
    EXPECT_EQ(c.postgresEstimatedCost->unit, Measurement::Unit::PostgresCostUnits);
    EXPECT_EQ(c.ourEstimatedCost->source, Measurement::Source::OurEstimate);
    EXPECT_EQ(c.postgresEstimatedCost->source, Measurement::Source::PostgresEstimate);
    EXPECT_FALSE(Measurement::comparable(*c.ourEstimatedCost, *c.postgresEstimatedCost));
}

TEST(PlanComparison, NoCostRatioIsEverComputedOrRendered) {
    // The specification is explicit: do not divide our cost by PostgreSQL's and call it
    // a performance improvement. This checks the rendered output for any sign of it.
    OurSide ours = ourPlanFor(kSql);
    ASSERT_TRUE(ours.ok());
    auto pgParsed = parseExplainJson(kPgExplainAnalyze);
    ASSERT_TRUE(pgParsed.ok());

    PlanComparison    c        = PlanComparer::compare(kSql, ours.plan->root(), &*pgParsed);
    const std::string rendered = c.render();

    for (const char* forbidden : {"speedup", "faster", "x faster", "% improvement",
                                  "improvement over", "better than PostgreSQL",
                                  "cost ratio"}) {
        EXPECT_EQ(rendered.find(forbidden), std::string::npos)
            << "the comparison must not claim '" << forbidden << "'";
    }
    // And it must state the reason positively.
    EXPECT_NE(rendered.find("NOT\ncomparable"), std::string::npos) << rendered;
    EXPECT_NE(rendered.find("no ratio between them is computed"), std::string::npos);
}

TEST(PlanComparison, RowRatiosAreComputedBecauseRowsAreCommensurable) {
    // The one comparison that IS meaningful: estimated rows against actual rows.
    OurSide ours = ourPlanFor(kSql);
    ASSERT_TRUE(ours.ok());
    auto pgParsed = parseExplainJson(kPgExplainAnalyze);
    ASSERT_TRUE(pgParsed.ok());

    PlanComparison c = PlanComparer::compare(kSql, ours.plan->root(), &*pgParsed);

    bool sawARatio = false;
    for (const auto& op : c.operators) {
        if (op.ourRowEstimateRatio.has_value()) {
            sawARatio = true;
            EXPECT_GT(*op.ourRowEstimateRatio, 0.0);
        }
        // A cost ratio does not exist on the struct at all, which is the point.
    }
    EXPECT_TRUE(sawARatio) << "with actuals available, row accuracy should be reported";
    EXPECT_NE(c.renderOperatorTable().find("divided by ACTUAL rows"), std::string::npos);
}

// ------------------------------------------- actuals only when they exist ------

TEST(PlanComparison, PlainExplainLeavesEveryActualFieldEmpty) {
    // Nothing is filled with a zero or a placeholder: a zero here would be read as a
    // measurement of zero rows.
    OurSide ours = ourPlanFor(kSql);
    ASSERT_TRUE(ours.ok());
    auto pgParsed = parseExplainJson(kPgExplain);
    ASSERT_TRUE(pgParsed.ok());

    PlanComparison c = PlanComparer::compare(kSql, ours.plan->root(), &*pgParsed);

    EXPECT_FALSE(c.postgresExecuted);
    EXPECT_FALSE(c.actualRows.has_value());
    EXPECT_FALSE(c.actualExecutionTime.has_value());
    for (const auto& op : c.operators) {
        EXPECT_FALSE(op.postgresActualRows.has_value()) << op.relation;
        EXPECT_FALSE(op.ourRowEstimateRatio.has_value())
            << "no actual means no ratio, not a ratio of one";
    }
    EXPECT_NE(c.render().find("EXPLAIN ANALYZE not run"), std::string::npos);
}

TEST(PlanComparison, ExplainAnalyzePopulatesActualsAndSaysTheQueryRan) {
    OurSide ours = ourPlanFor(kSql);
    ASSERT_TRUE(ours.ok());
    auto pgParsed = parseExplainJson(kPgExplainAnalyze);
    ASSERT_TRUE(pgParsed.ok());

    PlanComparison c = PlanComparer::compare(kSql, ours.plan->root(), &*pgParsed);

    EXPECT_TRUE(c.postgresExecuted);
    ASSERT_TRUE(c.actualRows.has_value());
    EXPECT_EQ(c.actualRows->value, 172464.0);
    EXPECT_EQ(c.actualRows->source, Measurement::Source::PostgresActual);
    ASSERT_TRUE(c.actualExecutionTime.has_value());
    EXPECT_EQ(c.actualExecutionTime->unit, Measurement::Unit::Milliseconds);
    EXPECT_NE(c.render().find("PostgreSQL EXECUTED this query"), std::string::npos);
}

TEST(PlanComparison, WithoutAPostgresPlanOnlyOurSideIsPopulated) {
    OurSide ours = ourPlanFor(kSql);
    ASSERT_TRUE(ours.ok());

    PlanComparison c =
        PlanComparer::ourPlanOnly(kSql, ours.plan->root(), "the database was unreachable");

    ASSERT_NE(c.ourPlan, nullptr);
    EXPECT_EQ(c.postgresPlan, nullptr);
    EXPECT_TRUE(c.ourEstimatedCost.has_value());
    EXPECT_FALSE(c.postgresEstimatedCost.has_value());
    EXPECT_FALSE(c.actualRows.has_value());
    EXPECT_EQ(c.postgresUnavailableReason, "the database was unreachable");
    // The comparison carries its own explanation rather than needing a second channel.
    EXPECT_NE(c.render().find("the database was unreachable"), std::string::npos);
}

// -------------------------------------------------- operator pairing ----------

TEST(PlanComparison, ScansArePairedByRelationAlias) {
    OurSide ours = ourPlanFor(kSql);
    ASSERT_TRUE(ours.ok());
    auto pgParsed = parseExplainJson(kPgExplainAnalyze);
    ASSERT_TRUE(pgParsed.ok());

    PlanComparison c = PlanComparer::compare(kSql, ours.plan->root(), &*pgParsed);

    bool sawUsers  = false;
    bool sawOrders = false;
    for (const auto& op : c.operators) {
        if (op.relation == "u") {
            sawUsers = true;
            EXPECT_FALSE(op.ourOperator.empty());
            EXPECT_EQ(op.postgresOperator, "Seq Scan");
        }
        if (op.relation == "o") sawOrders = true;
    }
    EXPECT_TRUE(sawUsers);
    EXPECT_TRUE(sawOrders);
}

TEST(PlanComparison, OurScanRowsAreTakenAfterTheFilterToMatchPostgres) {
    // PostgreSQL has no separate Filter node: it folds the filter into the scan, so
    // `Seq Scan on orders` reports rows AFTER filtering. Our tree keeps Filter separate,
    // so our PhysicalSeqScan reports rows BEFORE filtering.
    //
    // Pairing the two scan nodes directly compares a pre-filter count against a
    // post-filter one and reports an estimation error where there is none. On this query
    // it made a near-perfect estimate look 10% out.
    OurSide ours = ourPlanFor(kSql);
    ASSERT_TRUE(ours.ok());
    auto pgParsed = parseExplainJson(kPgExplainAnalyze);
    ASSERT_TRUE(pgParsed.ok());

    PlanComparison c = PlanComparer::compare(kSql, ours.plan->root(), &*pgParsed);

    for (const auto& op : c.operators) {
        if (op.relation != "u") continue;
        ASSERT_TRUE(op.ourEstimatedRows.has_value());
        // These estimates come from the Milestone 6 FIXTURE statistics, where `users`
        // has 100,000 rows — not from the seeded PostgreSQL database, which has 50,000.
        // `age > 25` keeps about 89% of them, so the post-filter figure is around
        // 89,375. A pre-filter pairing would report exactly 100,000.
        EXPECT_LT(op.ourEstimatedRows->value, 100000.0)
            << "our figure must be post-filter to be comparable with PostgreSQL's";
        EXPECT_GT(op.ourEstimatedRows->value, 1000.0);
        // And the label says so, or a reader could not find the number in our plan.
        EXPECT_NE(op.ourOperator.find("+filter"), std::string::npos) << op.ourOperator;
    }
}

TEST(PlanComparison, OperatorKindMappingIsConservative) {
    // Both planners chose the same kind of join.
    EXPECT_EQ(PlanComparer::sameOperatorKind("PhysicalHashJoin", "Hash Join"), true);
    EXPECT_EQ(PlanComparer::sameOperatorKind("PhysicalNestedLoopJoin", "Nested Loop"), true);
    EXPECT_EQ(PlanComparer::sameOperatorKind("PhysicalSeqScan", "Seq Scan"), true);

    // They chose differently, and that is a real difference worth reporting.
    EXPECT_EQ(PlanComparer::sameOperatorKind("PhysicalHashJoin", "Nested Loop"), false);
    EXPECT_EQ(PlanComparer::sameOperatorKind("PhysicalSeqScan", "Bitmap Heap Scan"), false);

    // Aggregate has several PostgreSQL spellings that all mean the same thing.
    EXPECT_EQ(PlanComparer::sameOperatorKind("PhysicalAggregate", "HashAggregate"), true);
    EXPECT_EQ(PlanComparer::sameOperatorKind("PhysicalAggregate", "GroupAggregate"), true);

    // Unknown on both sides rather than a guess: our Filter and Project have no
    // PostgreSQL node at all, so reporting a mismatch would be an artefact of plan
    // representation rather than a difference of strategy.
    EXPECT_FALSE(PlanComparer::sameOperatorKind("PhysicalFilter", "Seq Scan").has_value());
    EXPECT_FALSE(PlanComparer::sameOperatorKind("PhysicalProject", "Seq Scan").has_value());
    EXPECT_FALSE(PlanComparer::sameOperatorKind("", "Seq Scan").has_value());
    EXPECT_FALSE(PlanComparer::sameOperatorKind("PhysicalSeqScan", "").has_value());
    EXPECT_FALSE(PlanComparer::sameOperatorKind("PhysicalSomethingNew", "Gather").has_value());
}

TEST(PlanComparison, JoinsAreReportedAsASetNotPairedPositionally) {
    // Two independent planners can produce different join trees. A positional pairing
    // would produce confident nonsense exactly when the shapes diverge — which is when a
    // comparison is most interesting.
    const std::string sql =
        "SELECT u.name, o.amount, p.name FROM users u "
        "JOIN orders o ON u.id = o.user_id JOIN products p ON p.id = o.product_id";
    OurSide ours = ourPlanFor(sql);
    ASSERT_TRUE(ours.ok()) << ours.pipeline.firstError();

    // PostgreSQL's plan has ONE join where ours has two — a deliberately mismatched
    // shape.
    auto pgParsed = parseExplainJson(R"JSON([{"Plan": {
        "Node Type": "Hash Join", "Total Cost": 100, "Plan Rows": 10,
        "Plans": [{"Node Type": "Seq Scan", "Relation Name": "users", "Alias": "u",
                   "Total Cost": 5, "Plan Rows": 5}]
    }}])JSON");
    ASSERT_TRUE(pgParsed.ok());

    PlanComparison c = PlanComparer::compare(sql, ours.plan->root(), &*pgParsed);

    int joinRows = 0;
    for (const auto& op : c.operators) {
        if (op.relation.rfind("(join", 0) == 0) joinRows++;
    }
    // max(ours, theirs) rows, with the missing side left empty rather than invented.
    EXPECT_EQ(joinRows, 2) << "two of ours, one of theirs, so two rows";
    EXPECT_NO_THROW(c.render());
}

// ---------------------------------------------------------- provenance --------

TEST(PlanComparison, CarriesWhetherOurEstimatesUsedDefaults) {
    // A reader of the comparison must not treat a defaulted estimate as a considered one.
    OurSide withStats = ourPlanFor(kSql);
    ASSERT_TRUE(withStats.ok());
    PlanComparison covered = PlanComparer::ourPlanOnly(kSql, withStats.plan->root(), "n/a");
    EXPECT_FALSE(covered.ourEstimatesUsedDefaults)
        << "users and orders are fully covered by the fixture";

    // A table the fixture has no column statistics for.
    OurSide partial = ourPlanFor("SELECT a.name FROM accounts a WHERE a.balance > 100");
    ASSERT_TRUE(partial.ok()) << partial.pipeline.firstError();
    PlanComparison defaulted = PlanComparer::ourPlanOnly(
        "SELECT a.name FROM accounts a WHERE a.balance > 100", partial.plan->root(), "n/a");
    EXPECT_TRUE(defaulted.ourEstimatesUsedDefaults);
    EXPECT_NE(defaulted.render().find("documented default"), std::string::npos);
}

TEST(PlanComparison, RendersBothTreesSideBySide) {
    OurSide ours = ourPlanFor(kSql);
    ASSERT_TRUE(ours.ok());
    auto pgParsed = parseExplainJson(kPgExplain);
    ASSERT_TRUE(pgParsed.ok());

    PlanComparison    c    = PlanComparer::compare(kSql, ours.plan->root(), &*pgParsed);
    const std::string side = c.renderSideBySide();

    EXPECT_NE(side.find("OUR OPTIMIZER"), std::string::npos);
    EXPECT_NE(side.find("POSTGRESQL"), std::string::npos);
    EXPECT_NE(side.find("PhysicalHashJoin"), std::string::npos);
    EXPECT_NE(side.find("Hash Join"), std::string::npos);
    EXPECT_NE(side.find("Seq Scan on orders"), std::string::npos);
}

TEST(PlanComparison, TheFullReportStatesThatPostgresIsTheReference) {
    OurSide ours = ourPlanFor(kSql);
    ASSERT_TRUE(ours.ok());
    auto pgParsed = parseExplainJson(kPgExplainAnalyze);
    ASSERT_TRUE(pgParsed.ok());

    const std::string rendered =
        PlanComparer::compare(kSql, ours.plan->root(), &*pgParsed).render();
    EXPECT_NE(rendered.find("educational implementation"), std::string::npos);
    EXPECT_NE(rendered.find("PostgreSQL is the reference"), std::string::npos);
}

TEST(PlanComparison, TheUnitsDisclaimerIsDefinedInOnePlace) {
    // The CLI, the JSON and any future UI must not drift apart on this.
    const std::string disclaimer = PlanComparison::unitsDisclaimer();
    EXPECT_NE(disclaimer.find("OUR cost units"), std::string::npos);
    EXPECT_NE(disclaimer.find("PostgreSQL's cost units"), std::string::npos);
    EXPECT_NE(disclaimer.find("no ratio"), std::string::npos);
    EXPECT_NE(disclaimer.find("Row counts ARE comparable"), std::string::npos);
}
