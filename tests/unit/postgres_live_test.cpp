// Integration tests against a REAL PostgreSQL server.
//
// ### Why these are separate, and why they skip
//
// Everything in `database_test.cpp` runs against `FakeAdapter` and tests *our* logic: the
// policy, the EXPLAIN parser, the statistics conversions. Those must pass on any machine,
// so they never need a server.
//
// These tests check the one thing a fake cannot: that we speak the real protocol
// correctly, and that our assumptions about `pg_class`, `pg_stats` and EXPLAIN's JSON are
// true of an actual PostgreSQL rather than of a fixture we wrote ourselves. They are the
// tests that would have caught, for example, the fact that PostgreSQL emits no histogram
// for a low-cardinality column.
//
// They SKIP rather than fail when no database is configured, so `ctest` is green on a
// machine with nothing running. That is a deliberate trade: a suite that fails for
// environmental reasons gets ignored, and an ignored suite protects nothing.
//
//   eval "$(./scripts/local-postgres.sh env)"   # or: set -a; . ./.env; set +a
//   ./scripts/local-postgres.sh load
//   ctest --test-dir build
//
// They are also strictly read-only. Every statement goes through the same policy gate as
// production, so a bug in these tests cannot damage the database they run against.

#include <gtest/gtest.h>

#include <memory>

#include "compare/plan_comparison.hpp"
#include "cost/statistics_cost_estimator.hpp"
#include "db/postgres_adapter.hpp"
#include "db/postgres_catalog.hpp"
#include "db/postgres_statistics.hpp"
#include "opt/optimizer.hpp"
#include "physical/physical_planner.hpp"
#include "plan_helpers.hpp"

using namespace qpe;
using namespace qpe::test;

namespace {

/// Is a live database available for these tests?
bool liveDatabaseAvailable() {
    return postgresSupportCompiledIn() && ConnectionConfig::configuredInEnvironment();
}

#define REQUIRE_LIVE_DATABASE()                                                        \
    do {                                                                               \
        if (!postgresSupportCompiledIn()) {                                            \
            GTEST_SKIP() << "libpq was not compiled in";                               \
        }                                                                              \
        if (!ConnectionConfig::configuredInEnvironment()) {                             \
            GTEST_SKIP() << "no database configured: set PGDATABASE and PGHOST "        \
                            "(see scripts/local-postgres.sh env)";                     \
        }                                                                              \
    } while (0)

/// A connected adapter, or nullptr with the test already skipped.
std::shared_ptr<PostgresAdapter> connect() {
    auto adapter = PostgresAdapter::create(ConnectionConfig::fromEnvironment());
    if (!adapter) return nullptr;
    const DatabaseError e = adapter->connect();
    if (!e.ok()) {
        // A configured-but-unreachable server is worth reporting rather than skipping
        // silently: the developer meant for it to work.
        ADD_FAILURE() << "could not connect to the configured database: " << e.message
                      << (e.databaseMessage.empty() ? "" : " (" + e.databaseMessage + ")");
        return nullptr;
    }
    return adapter;
}

const std::vector<std::string> kTables = {"users", "orders", "products", "order_items"};

const char* kJoinQuery =
    "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id "
    "WHERE u.age > 25 AND o.amount > 100";

}  // namespace

// ------------------------------------------------------------- connection ------

TEST(PostgresLive, ConnectsAndReportsTheServerVersion) {
    REQUIRE_LIVE_DATABASE();
    auto adapter = connect();
    ASSERT_NE(adapter, nullptr);

    EXPECT_TRUE(adapter->isConnected());
    EXPECT_FALSE(adapter->serverVersion().empty());
    EXPECT_NE(adapter->describe().find("PostgreSQL"), std::string::npos);
}

TEST(PostgresLive, ConnectIsIdempotent) {
    REQUIRE_LIVE_DATABASE();
    auto adapter = connect();
    ASSERT_NE(adapter, nullptr);
    EXPECT_TRUE(adapter->connect().ok()) << "connecting twice must be harmless";
    EXPECT_TRUE(adapter->isConnected());
}

TEST(PostgresLive, InvalidCredentialsFailAsAConnectionErrorNotAQueryError) {
    if (!postgresSupportCompiledIn()) GTEST_SKIP() << "libpq was not compiled in";

    ConnectionConfig bad = ConnectionConfig::fromEnvironment();
    bad.user                  = "definitely_not_a_real_role_qpe";
    bad.password              = "wrong";
    bad.socketDirectory.clear();
    bad.host                  = "127.0.0.1";
    bad.port                  = 1;    // nothing listens here
    bad.connectTimeoutSeconds = 1;

    auto adapter = PostgresAdapter::create(bad);
    ASSERT_NE(adapter, nullptr);
    const DatabaseError e = adapter->connect();
    EXPECT_FALSE(e.ok());
    EXPECT_EQ(e.status, DatabaseStatus::ConnectionFailed)
        << "unreachable is a connection failure, not a rejected query";
    EXPECT_FALSE(adapter->isConnected());
    // The message must not contain the password we just supplied.
    EXPECT_EQ(e.message.find("wrong"), std::string::npos);
    EXPECT_EQ(e.databaseMessage.find("password=wrong"), std::string::npos);
}

TEST(PostgresLive, TheSessionIsReadOnlyAtTheServerLevelToo) {
    // Layer three of the read-only story. Even a statement that somehow passed our gate
    // could not write, because the session itself refuses.
    REQUIRE_LIVE_DATABASE();
    auto adapter = connect();
    ASSERT_NE(adapter, nullptr);

    auto r = adapter->execute("SELECT current_setting('default_transaction_read_only')");
    ASSERT_TRUE(r.ok()) << r.error.message;
    EXPECT_EQ(r->scalar(), "on");

    auto timeout = adapter->execute("SELECT current_setting('statement_timeout')");
    ASSERT_TRUE(timeout.ok());
    EXPECT_NE(timeout->scalar(), "0") << "a query-analysis tool must not be able to "
                                         "pin the server";
}

// ------------------------------------------------------------ SELECT ----------

TEST(PostgresLive, ExecutesSelectsAndReturnsStructuredResults) {
    REQUIRE_LIVE_DATABASE();
    auto adapter = connect();
    ASSERT_NE(adapter, nullptr);

    auto r = adapter->execute("SELECT 1 AS one, 'two' AS two, NULL AS three");
    ASSERT_TRUE(r.ok()) << r.error.message;
    ASSERT_EQ(r->columnCount(), 3u);
    ASSERT_EQ(r->rowCount(), 1u);
    EXPECT_EQ(r->columns[0].name, "one");
    EXPECT_EQ(r->rows[0][0].text, "1");
    EXPECT_FALSE(r->rows[0][1].isNull);
    EXPECT_TRUE(r->rows[0][2].isNull) << "NULL must be distinguishable from empty";
    EXPECT_TRUE(r->roundTripMs.has_value());
}

TEST(PostgresLive, ReadsTheSeededTables) {
    REQUIRE_LIVE_DATABASE();
    auto adapter = connect();
    ASSERT_NE(adapter, nullptr);

    for (const std::string& table : kTables) {
        auto r = adapter->execute("SELECT count(*) FROM " + table);
        ASSERT_TRUE(r.ok()) << table << ": " << r.error.message
                            << "\nDid you run ./scripts/local-postgres.sh load ?";
        const auto count = r->scalar();
        ASSERT_TRUE(count.has_value()) << table;
        EXPECT_GT(std::stoll(*count), 0) << table << " is empty";
    }
}

TEST(PostgresLive, AJoinQueryReturnsRows) {
    REQUIRE_LIVE_DATABASE();
    auto adapter = connect();
    ASSERT_NE(adapter, nullptr);

    auto r = adapter->execute(std::string(kJoinQuery) + " LIMIT 10");
    ASSERT_TRUE(r.ok()) << r.error.message;
    EXPECT_EQ(r->columnCount(), 2u);
    EXPECT_GT(r->rowCount(), 0u);
    EXPECT_LE(r->rowCount(), 10u);
}

TEST(PostgresLive, InvalidSqlIsAQueryFailureWithASqlState) {
    REQUIRE_LIVE_DATABASE();
    auto adapter = connect();
    ASSERT_NE(adapter, nullptr);

    auto r = adapter->execute("SELECT nosuchcolumn FROM users");
    EXPECT_FALSE(r.ok());
    EXPECT_EQ(r.error.status, DatabaseStatus::QueryFailed);
    EXPECT_FALSE(r.error.databaseMessage.empty()) << "the server's own message is kept";
    EXPECT_FALSE(r.error.sqlState.empty()) << "SQLSTATE lets a caller branch precisely";
    // Our message and the server's stay separate, so a frontend can show one or both.
    EXPECT_NE(r.error.message, r.error.databaseMessage);
}

TEST(PostgresLive, TheAdapterStaysUsableAfterAFailedQuery) {
    REQUIRE_LIVE_DATABASE();
    auto adapter = connect();
    ASSERT_NE(adapter, nullptr);

    adapter->execute("SELECT nosuchcolumn FROM users");
    EXPECT_TRUE(adapter->isConnected()) << "a query error must not drop the connection";
    auto after = adapter->execute("SELECT 1");
    EXPECT_TRUE(after.ok()) << "the connection must still work";
}

// -------------------------------------------- the read-only gate, for real ----

TEST(PostgresLive, DestructiveStatementsAreRefusedAndTheDataSurvives) {
    // The test that matters most. Every one of these is attempted against a real server
    // holding real rows; if the gate leaked, the row counts afterwards would change.
    REQUIRE_LIVE_DATABASE();
    auto adapter = connect();
    ASSERT_NE(adapter, nullptr);

    auto countUsers = [&]() -> long long {
        auto r = adapter->execute("SELECT count(*) FROM users");
        if (!r.ok()) return -1;
        return std::stoll(r->scalar().value_or("-1"));
    };

    const long long before = countUsers();
    ASSERT_GT(before, 0) << "the fixture must be loaded for this test to mean anything";

    for (const char* sql : {
             "DROP TABLE users",
             "DELETE FROM users",
             "UPDATE users SET age = 1",
             "TRUNCATE users",
             "INSERT INTO users VALUES (999999, 'x', 1, 'x', 'x', true, now())",
             "ALTER TABLE users ADD COLUMN injected int",
             "GRANT ALL ON users TO public",
             "SELECT 1; DROP TABLE users",
             "SELECT * INTO users_backup FROM users",
             "WITH d AS (DELETE FROM users RETURNING *) SELECT * FROM d",
             "CREATE TABLE injected (i int)",
         }) {
        auto r = adapter->execute(sql);
        EXPECT_FALSE(r.ok()) << "NOT REFUSED: " << sql;
        EXPECT_EQ(r.error.status, DatabaseStatus::RejectedByPolicy)
            << sql << " was refused, but for the wrong reason: " << r.error.message;
    }

    EXPECT_EQ(countUsers(), before) << "the data changed: the gate leaked";

    // And no table was created.
    auto injected = adapter->execute(
        "SELECT count(*) FROM information_schema.tables WHERE table_name IN "
        "('injected', 'users_backup')");
    ASSERT_TRUE(injected.ok());
    EXPECT_EQ(injected->scalar(), "0");
}

// ------------------------------------------------------------- EXPLAIN --------

TEST(PostgresLive, ExplainReturnsAPlanWithoutExecutingTheQuery) {
    REQUIRE_LIVE_DATABASE();
    auto adapter = connect();
    ASSERT_NE(adapter, nullptr);

    auto plan = adapter->explain(kJoinQuery);
    ASSERT_TRUE(plan.ok()) << plan.error.message << " " << plan.error.databaseMessage;

    ASSERT_NE(plan->root, nullptr);
    EXPECT_FALSE(plan->root->nodeType.empty());
    EXPECT_TRUE(plan->root->totalCost.has_value()) << "PostgreSQL's own cost estimate";
    EXPECT_TRUE(plan->root->planRows.has_value());
    EXPECT_GT(plan->nodeCount(), 1u);

    // Nothing ran, so there are no measurements.
    EXPECT_FALSE(plan->analyzed);
    EXPECT_FALSE(plan->root->actualRows.has_value());
    EXPECT_FALSE(plan->executionTimeMs.has_value());
    EXPECT_FALSE(plan->rawJson.empty()) << "the raw document is kept";
}

TEST(PostgresLive, ExplainAnalyzeCarriesRealMeasurements) {
    REQUIRE_LIVE_DATABASE();
    auto adapter = connect();
    ASSERT_NE(adapter, nullptr);

    auto plan = adapter->explainAnalyze(kJoinQuery, /*acknowledgeExecution=*/true);
    ASSERT_TRUE(plan.ok()) << plan.error.message;

    EXPECT_TRUE(plan->analyzed);
    ASSERT_TRUE(plan->root->actualRows.has_value());
    EXPECT_GT(*plan->root->actualRows, 0.0);
    ASSERT_TRUE(plan->executionTimeMs.has_value());
    EXPECT_GT(*plan->executionTimeMs, 0.0) << "a real measurement, in real milliseconds";
    EXPECT_TRUE(plan->planningTimeMs.has_value());
}

TEST(PostgresLive, ExplainAnalyzeIsRefusedWithoutAcknowledgement) {
    REQUIRE_LIVE_DATABASE();
    auto adapter = connect();
    ASSERT_NE(adapter, nullptr);

    auto plan = adapter->explainAnalyze(kJoinQuery, /*acknowledgeExecution=*/false);
    EXPECT_FALSE(plan.ok());
    EXPECT_EQ(plan.error.status, DatabaseStatus::RejectedByPolicy);
}

TEST(PostgresLive, ExplainOfADestructiveStatementIsRefused) {
    REQUIRE_LIVE_DATABASE();
    auto adapter = connect();
    ASSERT_NE(adapter, nullptr);

    // Plain EXPLAIN of a DELETE does not execute it — but EXPLAIN ANALYZE does, and
    // allowing one while refusing the other is a distinction one refactor from being lost.
    EXPECT_FALSE(adapter->explain("DELETE FROM users").ok());
    EXPECT_FALSE(adapter->explainAnalyze("DELETE FROM users", true).ok());
}

TEST(PostgresLive, PostgresChoosesOperatorsWeDoNotModelAndWeKeepTheirNames) {
    // The most interesting thing the comparison can show. `users.age` has an index, so
    // for a selective predicate PostgreSQL may pick a Bitmap Heap Scan or an Index Scan —
    // operators our engine has no counterpart for at all. Their names must survive.
    REQUIRE_LIVE_DATABASE();
    auto adapter = connect();
    ASSERT_NE(adapter, nullptr);

    auto plan = adapter->explain("SELECT u.name FROM users u WHERE u.id = 42");
    ASSERT_TRUE(plan.ok()) << plan.error.message;

    std::string types;
    std::function<void(const PostgresPlanNode&)> walk = [&](const PostgresPlanNode& n) {
        types += n.nodeType + " ";
        for (const auto& c : n.children) walk(*c);
    };
    walk(*plan->root);

    // Whatever it chose, the name is preserved verbatim rather than mapped onto one of
    // our eight operators.
    EXPECT_FALSE(types.empty());
    EXPECT_EQ(types.find("Physical"), std::string::npos)
        << "PostgreSQL's vocabulary must not be rewritten into ours: " << types;
}

// ---------------------------------------------------------- statistics --------

TEST(PostgresLive, ImportsStatisticsFromTheCatalog) {
    REQUIRE_LIVE_DATABASE();
    auto adapter = connect();
    ASSERT_NE(adapter, nullptr);

    PostgresStatisticsProvider provider(adapter);
    StatisticsImportReport     report;
    const DatabaseStatistics   stats = provider.import(kTables, &report);

    EXPECT_FALSE(report.connectionFailed);
    for (const std::string& table : kTables) {
        ASSERT_NE(stats.table(table), nullptr) << table;
        ASSERT_TRUE(stats.table(table)->rowCount.has_value())
            << table << " has no row count; has ANALYZE been run?";
        EXPECT_GT(*stats.table(table)->rowCount, 0.0) << table;
        EXPECT_TRUE(stats.table(table)->pageCount.has_value()) << table;
    }
}

TEST(PostgresLive, TheNegativeNDistinctConventionAppearsInRealData) {
    // `users.id` is unique, so PostgreSQL stores n_distinct = -1. This test exists
    // because the convention is easy to read about and easy to get wrong, and only real
    // data proves the conversion is applied.
    REQUIRE_LIVE_DATABASE();
    auto adapter = connect();
    ASSERT_NE(adapter, nullptr);

    // Confirm the raw catalog really does hold a negative value, so the test is not
    // vacuous if PostgreSQL's behaviour changes.
    auto raw = adapter->executeInternal(
        "SELECT n_distinct FROM pg_stats WHERE tablename = 'users' AND attname = 'id'");
    ASSERT_TRUE(raw.ok()) << raw.error.message;
    ASSERT_TRUE(raw->scalar().has_value()) << "no pg_stats row for users.id";
    const double rawNDistinct = std::stod(*raw->scalar());
    EXPECT_LT(rawNDistinct, 0.0) << "expected the negative-fraction form for a unique column";

    // And that we converted it to a sensible absolute count.
    PostgresStatisticsProvider provider(adapter);
    const DatabaseStatistics   stats = provider.import({"users"});
    const ColumnStatistics*    id    = stats.table("users")->column("id");
    ASSERT_NE(id, nullptr);
    ASSERT_TRUE(id->distinctValues.has_value());
    EXPECT_GT(*id->distinctValues, 0.0) << "a negative NDV would make 1/NDV negative";
    EXPECT_NEAR(*id->distinctValues, *stats.table("users")->rowCount, 1.0)
        << "a unique column has as many distinct values as rows";
}

TEST(PostgresLive, LowCardinalityColumnsHaveNoHistogramSoBoundsComeFromTheMcvList) {
    // The finding that drove a real design change. PostgreSQL builds a histogram only for
    // values the most-common-values list does not already cover, so a column with few
    // distinct values has NO histogram at all — and those are exactly the columns range
    // predicates target.
    REQUIRE_LIVE_DATABASE();
    auto adapter = connect();
    ASSERT_NE(adapter, nullptr);

    auto raw = adapter->executeInternal(
        "SELECT (histogram_bounds IS NULL) AS no_histogram, "
        "       array_length(most_common_vals, 1) AS mcv_count, n_distinct "
        "FROM pg_stats WHERE tablename = 'users' AND attname = 'age'");
    ASSERT_TRUE(raw.ok()) << raw.error.message;
    ASSERT_EQ(raw->rowCount(), 1u) << "no pg_stats row for users.age";
    EXPECT_EQ(raw->rows[0][0].text, "t")
        << "expected NO histogram for a low-cardinality column";

    // Despite that, we still obtain a range — from the complete MCV list.
    PostgresStatisticsProvider provider(adapter);
    const DatabaseStatistics   stats = provider.import({"users"});
    const ColumnStatistics*    age   = stats.table("users")->column("age");
    ASSERT_NE(age, nullptr);
    EXPECT_TRUE(age->hasRange())
        << "without the MCV fallback, every `age > n` estimate would use the default 1/3";
    EXPECT_LT(*age->minimumValue, *age->maximumValue);

    // And the bounds match the truth, which is the whole claim.
    auto truth = adapter->execute("SELECT min(age), max(age) FROM users");
    ASSERT_TRUE(truth.ok());
    EXPECT_DOUBLE_EQ(*age->minimumValue, std::stod(truth->rows[0][0].text));
    EXPECT_DOUBLE_EQ(*age->maximumValue, std::stod(truth->rows[0][1].text));
}

TEST(PostgresLive, NullFractionsAreRealAndNonZeroWhereTheDataHasNulls) {
    REQUIRE_LIVE_DATABASE();
    auto adapter = connect();
    ASSERT_NE(adapter, nullptr);

    PostgresStatisticsProvider provider(adapter);
    const DatabaseStatistics   stats = provider.import({"users"});
    const ColumnStatistics*    age   = stats.table("users")->column("age");
    ASSERT_NE(age, nullptr);
    ASSERT_TRUE(age->nullFraction.has_value());
    // The seed deliberately nulls about 1 in 53 ages, so the (1 - nullFraction) factor
    // in our selectivity model has something to do.
    EXPECT_GT(*age->nullFraction, 0.0);
    EXPECT_LT(*age->nullFraction, 0.1);
}

TEST(PostgresLive, ImportedStatisticsMatchTheActualRowCounts) {
    // reltuples is an ESTIMATE, refreshed by ANALYZE. On a freshly analyzed table it
    // should be very close to the truth — and if it is wildly off, every cost above it is
    // too, so this is worth asserting.
    REQUIRE_LIVE_DATABASE();
    auto adapter = connect();
    ASSERT_NE(adapter, nullptr);

    PostgresStatisticsProvider provider(adapter);
    const DatabaseStatistics   stats = provider.import(kTables);

    for (const std::string& table : kTables) {
        auto actual = adapter->execute("SELECT count(*) FROM " + table);
        ASSERT_TRUE(actual.ok()) << table;
        const double trueCount = std::stod(*actual->scalar());
        const double estimated = *stats.table(table)->rowCount;
        EXPECT_NEAR(estimated, trueCount, trueCount * 0.05)
            << table << ": reltuples " << estimated << " vs actual " << trueCount
            << " — run ANALYZE";
    }
}

// --------------------------------------------- the full comparison, live ------

TEST(PostgresLive, ProducesAStructuredComparisonAgainstTheRealPlanner) {
    REQUIRE_LIVE_DATABASE();
    auto adapter = connect();
    ASSERT_NE(adapter, nullptr);

    // Our plan, costed with statistics imported from this very database.
    PostgresStatisticsProvider provider(adapter);
    auto                       statistics = provider.importCatalog(kTables);

    PipelineResult pipeline = runPipeline(kJoinQuery);
    ASSERT_TRUE(pipeline.ok()) << pipeline.firstError();

    auto estimator = std::make_shared<StatisticsCostEstimator>(statistics);
    estimator->setRelationNames(
        CardinalityEstimator::collectRelationNames(pipeline.plan->root()));
    const OptimizationResult optimization =
        Optimizer::withDefaultRules(estimator).optimize(*pipeline.plan);
    ASSERT_FALSE(optimization.fellBack);

    PhysicalPlanner planner(*estimator);
    auto            ours = planner.plan(*optimization.optimizedPlan);
    ASSERT_NE(ours.plan, nullptr);

    // PostgreSQL's plan, with measurements.
    auto pgPlan = adapter->explainAnalyze(kJoinQuery, true);
    ASSERT_TRUE(pgPlan.ok()) << pgPlan.error.message;

    PlanComparison c = PlanComparer::compare(kJoinQuery, ours.plan->root(), &*pgPlan);
    c.ourStatisticsSource = statistics->name();

    // Both plans present, in their own vocabularies.
    ASSERT_NE(c.ourPlan, nullptr);
    ASSERT_NE(c.postgresPlan, nullptr);
    EXPECT_GT(c.ourNodeCount(), 0u);
    EXPECT_GT(c.postgresNodeCount(), 0u);

    // Estimates kept apart, with their units.
    ASSERT_TRUE(c.ourEstimatedCost.has_value());
    ASSERT_TRUE(c.postgresEstimatedCost.has_value());
    EXPECT_FALSE(Measurement::comparable(*c.ourEstimatedCost, *c.postgresEstimatedCost));

    // Actuals present, and comparable with both estimates because rows are rows.
    ASSERT_TRUE(c.actualRows.has_value());
    ASSERT_TRUE(c.ourEstimatedRows.has_value());
    EXPECT_TRUE(Measurement::comparable(*c.ourEstimatedRows, *c.actualRows));
    EXPECT_TRUE(c.postgresExecuted);

    // Our estimate should be in the right ballpark against a real measurement. A factor
    // of four either way is generous, and deliberately so: the point is to catch an
    // estimator that is wrong by orders of magnitude, not to pin a number that depends
    // on the data.
    const double ratio = c.ourEstimatedRows->value / c.actualRows->value;
    EXPECT_GT(ratio, 0.25) << "our estimate is more than 4x too low";
    EXPECT_LT(ratio, 4.0) << "our estimate is more than 4x too high";
}

TEST(PostgresLive, SkewedDataExposesOurUniformityAssumption) {
    // The instructive failure, asserted rather than merely observed.
    //
    // The seed gives `city_0` about 17% of users while the other 29 cities hold about 3%
    // each. Our model assumes uniformity, so it estimates every `city = ...` predicate at
    // 1/30 of the table. PostgreSQL keeps a most-common-values list with real
    // frequencies, so it gets `city_0` nearly exactly.
    //
    // This test asserts that our estimate is LOW, which documents a known limitation
    // where it can be seen — and would fail if someone later added MCV-based selectivity
    // without updating the documentation.
    REQUIRE_LIVE_DATABASE();
    auto adapter = connect();
    ASSERT_NE(adapter, nullptr);

    const char* skewed = "SELECT u.name FROM users u WHERE u.city = 'city_0'";

    auto truth = adapter->execute("SELECT count(*) FROM users WHERE city = 'city_0'");
    ASSERT_TRUE(truth.ok()) << truth.error.message;
    const double actualRows = std::stod(*truth->scalar());
    ASSERT_GT(actualRows, 0.0) << "the fixture must contain city_0";

    PostgresStatisticsProvider provider(adapter);
    auto                       statistics = provider.importCatalog({"users"});

    PipelineResult pipeline = runPipeline(skewed);
    ASSERT_TRUE(pipeline.ok()) << pipeline.firstError();
    auto estimator = std::make_shared<StatisticsCostEstimator>(statistics);
    estimator->setRelationNames(
        CardinalityEstimator::collectRelationNames(pipeline.plan->root()));
    const OptimizationResult optimization =
        Optimizer::withDefaultRules(estimator).optimize(*pipeline.plan);
    PhysicalPlanner planner(*estimator);
    auto            ours = planner.plan(*optimization.optimizedPlan);
    ASSERT_NE(ours.plan, nullptr);

    const double ourEstimate = ours.plan->root().cardinality.rows;

    // Our estimate is 1/NDV of the table, and the true share is far larger.
    EXPECT_LT(ourEstimate, actualRows * 0.5)
        << "our uniformity assumption should underestimate this skewed predicate: "
        << "we said " << ourEstimate << ", the truth is " << actualRows
        << ". If this now passes, MCV-based selectivity has been added and the "
           "documented limitation needs updating.";

    // PostgreSQL, for contrast, is close.
    auto pgPlan = adapter->explain(skewed);
    ASSERT_TRUE(pgPlan.ok());
    ASSERT_TRUE(pgPlan->root->planRows.has_value());
    const double pgEstimate = *pgPlan->root->planRows;
    EXPECT_GT(pgEstimate, actualRows * 0.5)
        << "PostgreSQL keeps most-common-value frequencies and should be close";
    EXPECT_LT(pgEstimate, actualRows * 2.0);
}

TEST(PostgresLive, TheComparisonRendersWithoutClaimingACostRatio) {
    REQUIRE_LIVE_DATABASE();
    auto adapter = connect();
    ASSERT_NE(adapter, nullptr);

    PostgresStatisticsProvider provider(adapter);
    auto                       statistics = provider.importCatalog(kTables);
    PipelineResult             pipeline   = runPipeline(kJoinQuery);
    ASSERT_TRUE(pipeline.ok());

    auto estimator = std::make_shared<StatisticsCostEstimator>(statistics);
    estimator->setRelationNames(
        CardinalityEstimator::collectRelationNames(pipeline.plan->root()));
    const OptimizationResult optimization =
        Optimizer::withDefaultRules(estimator).optimize(*pipeline.plan);
    PhysicalPlanner planner(*estimator);
    auto            ours = planner.plan(*optimization.optimizedPlan);
    auto            pgPlan = adapter->explainAnalyze(kJoinQuery, true);
    ASSERT_TRUE(pgPlan.ok());

    const std::string rendered =
        PlanComparer::compare(kJoinQuery, ours.plan->root(), &*pgPlan).render();

    for (const char* forbidden : {"speedup", "faster", "% improvement", "cost ratio"}) {
        EXPECT_EQ(rendered.find(forbidden), std::string::npos) << forbidden;
    }
    EXPECT_NE(rendered.find("no ratio between them is computed"), std::string::npos);
    EXPECT_NE(rendered.find("PostgreSQL is the reference"), std::string::npos);
}

TEST(PostgresLive, AnnouncesWhenNoDatabaseIsConfigured) {
    // Not a test of the database but of the developer experience: the suite must say why
    // it skipped, so an absent server is obvious rather than silent.
    if (liveDatabaseAvailable()) {
        SUCCEED() << "a live database IS configured; the live tests above ran";
    } else {
        SUCCEED() << "no live database configured — the PostgresLive tests skipped. "
                     "Run: eval \"$(./scripts/local-postgres.sh env)\" "
                     "&& ./scripts/local-postgres.sh load";
    }
}

// ------------------------------------------------- layer 3: the read-only role ---
//
// SECURITY.md describes three independent layers and says layer 3 — a PostgreSQL role
// without write privileges — is "the only one PostgreSQL itself enforces, so it is the
// one to rely on". For two milestones the project recommended it and never created it.
// `db/readonly-role.sql` now creates it and `scripts/local-postgres.sh load` runs it.
//
// These tests are the proof, and the only way to write them honestly is to **bypass
// our own gate**: `executeInternal` skips `SqlPolicy`, and the first statement turns
// off the read-only session setting. Whatever refuses the write afterwards is the
// server, enforcing a privilege. A test that went through `execute()` would be
// testing layer 1 again and learning nothing about layer 3.
//
// Skipped rather than failed when the role does not exist, because the role belongs to
// the database setup and not every environment will have run `load`.

namespace {

/// A connection as `qpe_ro`, or nullopt when that role is not available here.
std::shared_ptr<PostgresAdapter> connectReadOnlyRole() {
    ConnectionConfig config = ConnectionConfig::fromEnvironment();
    config.user = "qpe_ro";
    // No password: the development cluster uses trust authentication over a Unix
    // socket. A deployment supplies one through the environment like any other.
    config.password.clear();

    auto adapter = PostgresAdapter::create(config);
    if (!adapter) return nullptr;
    if (!adapter->connect().ok()) return nullptr;
    return adapter;
}

}  // namespace

TEST(PostgresLive, TheReadOnlyRoleCanReadEverythingTheToolNeeds) {
    REQUIRE_LIVE_DATABASE();
    auto adapter = connectReadOnlyRole();
    if (!adapter) {
        GTEST_SKIP() << "the qpe_ro role is not available; run scripts/local-postgres.sh load";
    }

    // The whole application must work as this role, or recommending it would be
    // advice nobody could follow. Three things it needs: table data, the catalog,
    // and the statistics.
    auto rows = adapter->execute("SELECT count(*) FROM users");
    ASSERT_TRUE(rows.ok()) << rows.error.message;
    EXPECT_GT(std::stoll(rows->scalar().value_or("0")), 0);

    PostgresCatalogProvider catalog(adapter);
    const PostgresCatalogProvider::Result schema = catalog.read();
    EXPECT_TRUE(schema.ok) << schema.error;
    EXPECT_FALSE(schema.tables.empty());

    PostgresStatisticsProvider statistics(adapter);
    StatisticsImportReport report;
    auto imported = statistics.importCatalog(kTables, &report);
    EXPECT_FALSE(report.connectionFailed) << report.failureMessage;
    EXPECT_FALSE(report.tables.empty());
}

TEST(PostgresLive, PostgresItselfRefusesAWriteFromTheReadOnlyRole) {
    REQUIRE_LIVE_DATABASE();
    auto adapter = connectReadOnlyRole();
    if (!adapter) {
        GTEST_SKIP() << "the qpe_ro role is not available; run scripts/local-postgres.sh load";
    }

    // Turn OFF layer 2, deliberately. With the read-only session setting gone and
    // `executeInternal` skipping layer 1, nothing of ours is left in the way.
    auto relaxed = adapter->executeInternal("SET default_transaction_read_only = off");
    ASSERT_TRUE(relaxed.ok()) << "the role must be able to change its own session "
                                 "setting, or this test proves nothing: "
                              << relaxed.error.message;

    const long long before = [&] {
        auto r = adapter->executeInternal("SELECT count(*) FROM users");
        return r.ok() ? std::stoll(r->scalar().value_or("-1")) : -1;
    }();
    ASSERT_GT(before, 0);

    for (const char* sql : {
             "INSERT INTO users (id, name, email, age, city, active, created_at) "
             "VALUES (9999999, 'x', 'x@example.com', 1, 'x', true, now())",
             "UPDATE users SET age = 1 WHERE id = 1",
             "DELETE FROM users WHERE id = 1",
             "CREATE TABLE qpe_should_not_exist (i int)",
             "DROP TABLE orders",
         }) {
        auto result = adapter->executeInternal(sql);
        EXPECT_FALSE(result.ok())
            << "PostgreSQL ALLOWED a write from the read-only role: " << sql;
        // And it must be refused BY THE AUTHORISATION SYSTEM, not by some unrelated
        // failure that happens to look like one. PostgreSQL has two phrasings here and
        // both are layer 3 doing its job: a missing table privilege gives "permission
        // denied", while DROP is gated on ownership and gives "must be owner of". An
        // assertion on the first phrasing alone failed on DROP — the write was
        // refused, and the test was too specific about why.
        const std::string& why = result.error.databaseMessage;
        EXPECT_TRUE(why.find("permission denied") != std::string::npos ||
                    why.find("must be owner") != std::string::npos)
            << sql << " was refused, but not for the reason this layer exists: " << why;
    }

    const long long after = [&] {
        auto r = adapter->executeInternal("SELECT count(*) FROM users");
        return r.ok() ? std::stoll(r->scalar().value_or("-1")) : -1;
    }();
    EXPECT_EQ(before, after) << "the table changed despite every write being refused";
}

TEST(PostgresLive, TheOwningRoleCanStillWrite) {
    // The counterpart, and the reason the test above means something: the same
    // statements through the OWNER succeed, so the refusals are the role's doing
    // rather than something about the statements or the fixture.
    REQUIRE_LIVE_DATABASE();
    auto adapter = connect();
    ASSERT_NE(adapter, nullptr);

    if (ConnectionConfig::fromEnvironment().user == "qpe_ro") {
        GTEST_SKIP() << "the environment is already configured as the read-only role";
    }

    ASSERT_TRUE(adapter->executeInternal("SET default_transaction_read_only = off").ok());
    auto created = adapter->executeInternal("CREATE TEMP TABLE qpe_owner_check (i int)");
    EXPECT_TRUE(created.ok())
        << "the owning role should be able to create a temporary table: "
        << created.error.databaseMessage;
    adapter->executeInternal("DROP TABLE IF EXISTS qpe_owner_check");
}
