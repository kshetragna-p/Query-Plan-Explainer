// JSON for the PostgreSQL side of the boundary — the Milestone 8 wire format.
//
// Two properties matter more than the field-by-field bookkeeping:
//
//   1. **Absent is not zero.** PostgreSQL omits what does not apply, every parsed
//      field is `std::optional`, and the JSON has to preserve that distinction all the
//      way to the browser. A `null` says "not reported"; a `0` says "reported as zero".
//      Collapsing the two is how a UI ends up claiming a never-ANALYZEd table is empty.
//
//   2. **Our cost units and PostgreSQL's are never combined.** The C++ `Measurement`
//      type makes the ratio impossible to write; this file checks the serialized form
//      does not hand a frontend the same mistake on a plate.

#include <gtest/gtest.h>

#include <memory>
#include <string>

#include "compare/plan_comparison.hpp"
#include "cost/statistics_cost_estimator.hpp"
#include "db/postgres_plan.hpp"
#include "json/json_value.hpp"
#include "json/serialize_postgres.hpp"
#include "opt/optimizer.hpp"
#include "physical/physical_planner.hpp"
#include "plan_helpers.hpp"

using namespace qpe;
using namespace qpe::test;

namespace {

std::string writeWith(const std::function<void(JsonWriter&)>& f) {
    JsonWriter w(false);
    f(w);
    return w.str();
}

/// Parse with our own parser. Every test here round-trips, which also means the
/// engine's output is checked against the engine's reader rather than against my
/// reading of the output.
JsonValuePtr parsed(const std::string& json) {
    auto result = parseJson(json);
    EXPECT_TRUE(result.ok()) << json;
    if (!result.ok()) return nullptr;
    return std::move(*result);
}

Measurement rows(double v, Measurement::Source s) {
    return Measurement{s, Measurement::Unit::Rows, v};
}

}  // namespace

// ------------------------------------------------------------------ measurements --

TEST(SerializePostgres, AMeasurementCarriesItsUnitAndSource) {
    const auto json = writeWith([](JsonWriter& w) {
        serializeMeasurement(w, Measurement{Measurement::Source::OurEstimate,
                                            Measurement::Unit::OurCostUnits, 1234.5});
    });
    auto v = parsed(json);
    ASSERT_TRUE(v);
    EXPECT_EQ(v->numberMember("value").value_or(0), 1234.5);
    EXPECT_EQ(v->stringMember("unit").value_or(""), "our cost units");
    EXPECT_EQ(v->stringMember("source").value_or(""), "our estimate");
    // A bare number would let a frontend treat it as dimensionless. The whole point of
    // the type is that the unit travels with the value.
    EXPECT_TRUE(v->isObject());
}

TEST(SerializePostgres, OnlyRowCountsAreMarkedComparableAcrossSystems) {
    const auto comparable = [](Measurement::Unit unit) {
        const auto json = writeWith([unit](JsonWriter& w) {
            serializeMeasurement(w, Measurement{Measurement::Source::OurEstimate, unit, 1.0});
        });
        auto v = parsed(json);
        return v && v->boolMember("comparableAcrossSystems").value_or(false);
    };

    // A row is a row, whoever counted it.
    EXPECT_TRUE(comparable(Measurement::Unit::Rows));
    // These three are not. Our cost units and PostgreSQL's measure different things on
    // different scales, and a millisecond is a measurement of something else entirely.
    EXPECT_FALSE(comparable(Measurement::Unit::OurCostUnits));
    EXPECT_FALSE(comparable(Measurement::Unit::PostgresCostUnits));
    EXPECT_FALSE(comparable(Measurement::Unit::Milliseconds));
}

TEST(SerializePostgres, AnAbsentMeasurementIsNullRatherThanZero) {
    const auto json = writeWith([](JsonWriter& w) {
        w.beginObject();
        serializeOptionalMeasurement(w, "present", rows(42, Measurement::Source::PostgresActual));
        serializeOptionalMeasurement(w, "absent", std::nullopt);
        w.endObject();
    });
    auto v = parsed(json);
    ASSERT_TRUE(v);
    ASSERT_TRUE(v->member("present"));
    EXPECT_TRUE(v->member("present")->isObject());
    ASSERT_TRUE(v->member("absent"));
    EXPECT_TRUE(v->member("absent")->isNull());
}

// ----------------------------------------------------------------------- errors --

TEST(SerializePostgres, TheDatabasesOwnMessageIsWithheldByDefault) {
    DatabaseError e;
    e.status          = DatabaseStatus::QueryFailed;
    e.message         = "The query failed.";
    e.databaseMessage = "ERROR: relation \"secret_internal\" does not exist at character 15";
    e.sqlState        = "42P01";

    auto withheld = parsed(writeWith([&](JsonWriter& w) { serializeDatabaseError(w, e); }));
    ASSERT_TRUE(withheld);
    EXPECT_EQ(withheld->stringMember("message").value_or(""), "The query failed.");
    EXPECT_EQ(withheld->stringMember("sqlState").value_or(""), "42P01");
    // The server's own text can name schemas, functions and internal queries. The
    // browser gets our message; the field exists and is null.
    ASSERT_TRUE(withheld->member("databaseMessage"));
    EXPECT_TRUE(withheld->member("databaseMessage")->isNull());

    auto included =
        parsed(writeWith([&](JsonWriter& w) { serializeDatabaseError(w, e, true); }));
    ASSERT_TRUE(included);
    // "42P01" lives in sqlState, not in the message — the message is the server's
    // prose. (My first version of this assertion looked for the code in the wrong
    // field and failed for that reason, not because the code was wrong.)
    EXPECT_EQ(included->stringMember("databaseMessage").value_or(""), e.databaseMessage)
        << "the trusted-side form should carry PostgreSQL's text verbatim";
}

TEST(SerializePostgres, APolicyVerdictSerializesWithItsRuleAndExecutionFlag) {
    const auto refused =
        parsed(writeWith([](JsonWriter& w) {
            serializePolicyVerdict(w, SqlPolicy::check("DROP TABLE users"));
        }));
    ASSERT_TRUE(refused);
    EXPECT_FALSE(refused->boolMember("allowed").value_or(true));
    EXPECT_EQ(refused->stringMember("rule").value_or(""), "statement-kind");
    EXPECT_EQ(refused->stringMember("message").value_or("").rfind(
                  "Only read-only SELECT queries are currently supported.", 0),
              0u)
        << "the required message must survive serialization unchanged";

    const auto analyze =
        parsed(writeWith([](JsonWriter& w) {
            serializePolicyVerdict(w, SqlPolicy::check("EXPLAIN ANALYZE SELECT 1 FROM users"));
        }));
    ASSERT_TRUE(analyze);
    EXPECT_TRUE(analyze->boolMember("allowed").value_or(false));
    // The flag a UI must warn on before the user clicks.
    EXPECT_TRUE(analyze->boolMember("executesQuery").value_or(false));
}

// ----------------------------------------------------------------- query result --

TEST(SerializePostgres, ANullValueIsJsonNullAndNotAnEmptyString) {
    QueryResult r;
    r.columns = {{"name", "text"}, {"age", "integer"}};
    r.rows    = {{Value::of("Ada"), Value::null()}, {Value::of(""), Value::of("31")}};

    auto v = parsed(writeWith([&](JsonWriter& w) { serializeQueryResult(w, r); }));
    ASSERT_TRUE(v);
    const JsonValue* rows = v->member("rows");
    ASSERT_TRUE(rows && rows->isArray());
    ASSERT_EQ(rows->arrayItems.size(), 2u);

    // Row 0: a value and a NULL.
    EXPECT_EQ(rows->arrayItems[0]->arrayItems[0]->stringValue, "Ada");
    EXPECT_TRUE(rows->arrayItems[0]->arrayItems[1]->isNull());
    // Row 1 column 0 is the empty string, which is a value. If both serialized the
    // same way a UI could not tell "no city recorded" from "city recorded as blank".
    EXPECT_TRUE(rows->arrayItems[1]->arrayItems[0]->isString());
    EXPECT_EQ(rows->arrayItems[1]->arrayItems[0]->stringValue, "");

    EXPECT_EQ(v->numberMember("rowCount").value_or(-1), 2);
    EXPECT_EQ(v->numberMember("columnCount").value_or(-1), 2);
    ASSERT_TRUE(v->member("roundTripMs"));
    EXPECT_TRUE(v->member("roundTripMs")->isNull()) << "unset, so null";
}

TEST(SerializePostgres, TheRoundTripIsLabelledAsNotTheServersExecutionTime) {
    QueryResult r;
    r.roundTripMs = 12.5;
    auto v = parsed(writeWith([&](JsonWriter& w) { serializeQueryResult(w, r); }));
    ASSERT_TRUE(v);
    EXPECT_EQ(v->numberMember("roundTripMs").value_or(0), 12.5);
    // A figure in milliseconds sitting beside a plan invites being read as the
    // query's execution time. The note travels with it.
    const std::string note = v->stringMember("roundTripNote").value_or("");
    EXPECT_NE(note.find("NOT the server's execution time"), std::string::npos) << note;
}

// -------------------------------------------------------------- PostgreSQL plan --

namespace {

/// A two-level plan with the per-loop subtlety built in.
std::string nestedLoopExplain() {
    return R"JSON([
      {"Plan": {
         "Node Type": "Nested Loop",
         "Startup Cost": 0.5, "Total Cost": 820.0, "Plan Rows": 50, "Plan Width": 8,
         "Actual Startup Time": 0.1, "Actual Total Time": 31.2,
         "Actual Rows": 50, "Actual Loops": 1,
         "Plans": [
           {"Node Type": "Seq Scan", "Parent Relationship": "Outer",
            "Relation Name": "users", "Alias": "u",
            "Total Cost": 100.0, "Plan Rows": 10,
            "Actual Rows": 10, "Actual Loops": 1},
           {"Node Type": "Index Scan", "Parent Relationship": "Inner",
            "Relation Name": "orders", "Alias": "o", "Index Name": "orders_user_id_idx",
            "Index Cond": "(o.user_id = u.id)",
            "Total Cost": 7.0, "Plan Rows": 5,
            "Actual Rows": 5, "Actual Loops": 10}
         ]}},
      {"Planning Time": 0.3, "Execution Time": 33.0}
    ])JSON";
}

}  // namespace

TEST(SerializePostgres, ActualRowsAreMultipliedByLoopsInTheSerializedForm) {
    auto plan = parseExplainJson(nestedLoopExplain());
    ASSERT_TRUE(plan.ok()) << "the fixture must parse for this test to mean anything";

    auto v = parsed(writeWith([&](JsonWriter& w) { serializePostgresPlan(w, *plan); }));
    ASSERT_TRUE(v);
    const JsonValue* root = v->member("root");
    ASSERT_TRUE(root);
    const JsonValue* children = root->member("children");
    ASSERT_TRUE(children && children->arrayItems.size() == 2u);
    const JsonValue* inner = children->arrayItems[1].get();

    // The trap: PostgreSQL reports rows PER LOOP. 5 rows over 10 loops is 50 rows.
    EXPECT_EQ(inner->numberMember("actualRowsPerLoop").value_or(-1), 5);
    EXPECT_EQ(inner->numberMember("actualLoops").value_or(-1), 10);
    EXPECT_EQ(inner->numberMember("actualRowsTotal").value_or(-1), 50)
        << "a UI reading actualRowsPerLoop as the row count would be 10x wrong here";
}

TEST(SerializePostgres, FieldsPostgresDidNotReportAreNullAndEmptyStringsAreOmitted) {
    auto plan = parseExplainJson(
        R"JSON([{"Plan": {"Node Type": "Seq Scan", "Relation Name": "users",
                          "Total Cost": 100.0, "Plan Rows": 10}}])JSON");
    ASSERT_TRUE(plan.ok());

    auto v = parsed(writeWith([&](JsonWriter& w) { serializePostgresPlan(w, *plan); }));
    ASSERT_TRUE(v);
    const JsonValue* root = v->member("root");
    ASSERT_TRUE(root);

    // Plain EXPLAIN: no measurements at all. Null, not zero — a plan that was never
    // executed did not return zero rows.
    ASSERT_TRUE(root->member("actualRowsTotal"));
    EXPECT_TRUE(root->member("actualRowsTotal")->isNull());
    ASSERT_TRUE(root->member("actualTotalTimeMs"));
    EXPECT_TRUE(root->member("actualTotalTimeMs")->isNull());

    // A sequential scan has no index name. The key is absent rather than "", so a UI
    // cannot render an empty row for it.
    EXPECT_EQ(root->member("indexName"), nullptr);
    EXPECT_EQ(root->member("hashCondition"), nullptr);
    // What IS set is present.
    EXPECT_EQ(root->stringMember("relationName").value_or(""), "users");

    EXPECT_FALSE(v->boolMember("analyzed").value_or(true));
    const std::string units = v->stringMember("costUnits").value_or("");
    EXPECT_NE(units.find("Not comparable"), std::string::npos) << units;
}

TEST(SerializePostgres, TheRawExplainDocumentIsOptional) {
    auto plan = parseExplainJson(nestedLoopExplain());
    ASSERT_TRUE(plan.ok());

    auto without = parsed(postgresPlanToJson(*plan, false, false));
    ASSERT_TRUE(without);
    EXPECT_EQ(without->member("rawExplainJson"), nullptr);

    auto with = parsed(postgresPlanToJson(*plan, false, true));
    ASSERT_TRUE(with);
    EXPECT_NE(with->stringMember("rawExplainJson").value_or("").find("Nested Loop"),
              std::string::npos);
}

// ------------------------------------------------------------------- statistics --

TEST(SerializePostgres, AFallbackIsReportedRatherThanPassedOffAsPostgresData) {
    StatisticsImportReport report;
    StatisticsImportReport::TableReport users;
    users.table                 = "users";
    users.foundInCatalog        = true;
    users.rowCountOrigin        = StatisticOrigin::PostgresCatalog;
    users.pageCountOrigin       = StatisticOrigin::PostgresCatalog;
    users.columnsWithStatistics = {"age", "city"};
    StatisticsImportReport::TableReport fresh;
    fresh.table                    = "audit";
    fresh.foundInCatalog           = true;
    fresh.neverAnalyzed            = true;
    fresh.rowCountOrigin           = StatisticOrigin::Fallback;
    fresh.columnsWithoutStatistics = {"id"};
    report.tables     = {users, fresh};
    report.anyFallback = true;

    auto v = parsed(
        writeWith([&](JsonWriter& w) { serializeStatisticsImportReport(w, report); }));
    ASSERT_TRUE(v);
    EXPECT_TRUE(v->boolMember("anyFallback").value_or(false));
    // The single boolean a UI keys its badge off. False here, because one table's row
    // count came from our default rather than from PostgreSQL.
    EXPECT_FALSE(v->boolMember("everyStatisticFromPostgres").value_or(true));

    const JsonValue* tables = v->member("tables");
    ASSERT_TRUE(tables && tables->arrayItems.size() == 2u);
    EXPECT_EQ(tables->arrayItems[0]->stringMember("rowCountOrigin").value_or(""),
              "PostgreSQL catalog");
    // reltuples == -1. Surfaced as its own flag: it is not an empty table.
    EXPECT_TRUE(tables->arrayItems[1]->boolMember("neverAnalyzed").value_or(false));
}

TEST(SerializePostgres, AnImportWithNoFallbackSaysSo) {
    StatisticsImportReport report;
    StatisticsImportReport::TableReport t;
    t.table                 = "users";
    t.foundInCatalog        = true;
    t.rowCountOrigin        = StatisticOrigin::PostgresCatalog;
    t.pageCountOrigin       = StatisticOrigin::PostgresCatalog;
    t.columnsWithStatistics = {"age"};
    report.tables           = {t};

    auto v = parsed(
        writeWith([&](JsonWriter& w) { serializeStatisticsImportReport(w, report); }));
    ASSERT_TRUE(v);
    EXPECT_TRUE(v->boolMember("everyStatisticFromPostgres").value_or(false));
}

// ------------------------------------------------------------------- comparison --

namespace {

/// Our optimized physical plan for a query, against the fixture statistics.
struct OurSide {
    PipelineResult  pipeline;
    PhysicalPlanPtr plan;
    std::shared_ptr<StatisticsCostEstimator> estimator;
    OptimizationResult optimization;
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

}  // namespace

TEST(SerializePostgres, AComparisonCarriesBothPlansAndNoCostRatio) {
    OurSide ours = ourPlanFor(
        "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE u.age > 25");
    ASSERT_TRUE(ours.plan) << "our side must plan for this test to mean anything";

    auto pg = parseExplainJson(nestedLoopExplain());
    ASSERT_TRUE(pg.ok());

    PlanComparison comparison =
        PlanComparer::compare("SELECT ...", ours.plan->root(), &*pg);
    comparison.ourStatisticsSource = "fixture";

    const std::string json = planComparisonToJson(comparison, false);
    auto v = parsed(json);
    ASSERT_TRUE(v);

    // Both trees are in one document, in the shapes the frontend already renders.
    ASSERT_TRUE(v->member("ourPlan"));
    EXPECT_TRUE(v->member("ourPlan")->isObject());
    EXPECT_FALSE(v->member("ourPlan")->stringMember("type").value_or("").empty());
    ASSERT_TRUE(v->member("postgresPlan"));
    EXPECT_EQ(v->member("postgresPlan")->stringMember("nodeType").value_or(""),
              "Nested Loop");
    EXPECT_TRUE(v->boolMember("postgresAvailable").value_or(false));

    // The property this whole layer exists to protect. No key anywhere in the
    // document may offer a ratio between the two cost models, under any spelling.
    for (const char* forbidden : {"speedup", "costRatio", "improvement", "timesFaster",
                                  "percentFaster", "ourVsPostgresCost"}) {
        EXPECT_EQ(json.find(forbidden), std::string::npos)
            << "the serialized comparison must not offer '" << forbidden << "'";
    }
    // And the caveat ships with the data, so a UI rewrite cannot drop it.
    EXPECT_NE(v->stringMember("unitsDisclaimer").value_or("").find("NOT"),
              std::string::npos);
}

TEST(SerializePostgres, OnlyRowEstimateRatiosAreComputedPerOperator) {
    OperatorComparison op;
    op.relation                 = "u";
    op.ourOperator              = "PhysicalSeqScan";
    op.postgresOperator         = "Seq Scan";
    op.sameOperatorKind         = true;
    op.ourEstimatedRows         = rows(100, Measurement::Source::OurEstimate);
    op.postgresActualRows       = rows(50, Measurement::Source::PostgresActual);
    op.ourRowEstimateRatio      = 2.0;
    op.ourEstimatedCost =
        Measurement{Measurement::Source::OurEstimate, Measurement::Unit::OurCostUnits, 10};
    op.postgresEstimatedCost    = Measurement{Measurement::Source::PostgresEstimate,
                                           Measurement::Unit::PostgresCostUnits, 7};

    auto v = parsed(writeWith([&](JsonWriter& w) { serializeOperatorComparison(w, op); }));
    ASSERT_TRUE(v);
    // Estimated rows over actual rows: a dimensionless comparison of a prediction with
    // a measurement of the same quantity. 2.0 means a twofold overestimate.
    EXPECT_EQ(v->numberMember("ourRowEstimateRatio").value_or(0), 2.0);
    // Both cost figures are present, each with its own unit, and there is no third
    // field dividing one by the other.
    EXPECT_EQ(v->member("ourEstimatedCost")->stringMember("unit").value_or(""),
              "our cost units");
    EXPECT_EQ(v->member("postgresEstimatedCost")->stringMember("unit").value_or(""),
              "PostgreSQL cost units");
    EXPECT_EQ(v->member("costRatio"), nullptr);
}

TEST(SerializePostgres, AnUnavailableDatabaseIsReportedWithOurPlanStillPresent) {
    OurSide ours = ourPlanFor("SELECT u.name FROM users u WHERE u.age > 25");
    ASSERT_TRUE(ours.plan);

    PlanComparison comparison = PlanComparer::ourPlanOnly(
        "SELECT ...", ours.plan->root(), "Could not connect to the database.");

    auto v = parsed(planComparisonToJson(comparison, false));
    ASSERT_TRUE(v);
    // Analysis does not need a database, so losing one must not cost the user their
    // plan — it costs them the right-hand column.
    EXPECT_TRUE(v->member("ourPlan")->isObject());
    EXPECT_TRUE(v->member("postgresPlan")->isNull());
    EXPECT_FALSE(v->boolMember("postgresAvailable").value_or(true));
    EXPECT_EQ(v->stringMember("postgresUnavailableReason").value_or(""),
              "Could not connect to the database.");
}
