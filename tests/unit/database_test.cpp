// The database abstraction, EXPLAIN parsing, and the statistics provider.
//
// All of this runs against `FakeAdapter`, with no server anywhere. That is the point of
// having the interface: a failure here means our code is wrong, not that a container did
// not start. The live-server tests are separate (postgres_live_test.cpp) and skip
// themselves when nothing is configured.

#include <gtest/gtest.h>

#include <algorithm>

#include "db/database.hpp"
#include "db/fake_adapter.hpp"
#include "db/postgres_adapter.hpp"
#include "db/postgres_plan.hpp"
#include "db/postgres_statistics.hpp"

using namespace qpe;

// --------------------------------------------------------- connection config ---

TEST(ConnectionConfig, DescribeNeverIncludesThePassword) {
    // This string reaches logs, CLI output and error messages. A password in it would
    // end up in a terminal scrollback, a CI log and a bug report.
    ConnectionConfig c;
    c.host     = "db.example.com";
    c.port     = 5433;
    c.database = "analytics";
    c.user     = "reader";
    c.password = "SuperSecret123!";

    const std::string described = c.describe();
    EXPECT_EQ(described.find("SuperSecret123!"), std::string::npos)
        << "the password leaked into: " << described;
    EXPECT_NE(described.find("db.example.com"), std::string::npos);
    EXPECT_NE(described.find("5433"), std::string::npos);
    EXPECT_NE(described.find("analytics"), std::string::npos);
    EXPECT_NE(described.find("reader"), std::string::npos);
}

TEST(ConnectionConfig, SocketDirectoryTakesPrecedenceOverHost) {
    ConnectionConfig c;
    c.host            = "ignored.example.com";
    c.socketDirectory = "/var/run/postgresql";
    EXPECT_NE(c.describe().find("/var/run/postgresql"), std::string::npos);
    EXPECT_EQ(c.describe().find("ignored.example.com"), std::string::npos);
}

TEST(ConnectionConfig, HasNoDefaultPassword) {
    // A default password would be a credential in source, which is the one thing the
    // security model forbids outright.
    EXPECT_TRUE(ConnectionConfig{}.password.empty());
}

// -------------------------------------------------------------- QueryResult ----

TEST(QueryResult, NullIsDistinctFromAnEmptyString) {
    // The reason a cell is a `Value` and not a `std::string`. A NULL statistic and a
    // zero statistic mean entirely different things downstream.
    QueryResult r = FakeAdapter::table({"a", "b"}, {{"\\N", ""}});
    ASSERT_EQ(r.rows.size(), 1u);
    EXPECT_TRUE(r.rows[0][0].isNull);
    EXPECT_FALSE(r.rows[0][1].isNull);
    EXPECT_EQ(r.rows[0][1].text, "");
}

TEST(QueryResult, ColumnLookupAndScalar) {
    QueryResult r = FakeAdapter::table({"name", "count"}, {{"alice", "3"}});
    EXPECT_EQ(r.columnIndex("count"), 1u);
    EXPECT_FALSE(r.columnIndex("missing").has_value());
    EXPECT_EQ(r.scalar(), "alice");
    EXPECT_EQ(r.rowCount(), 1u);
    EXPECT_EQ(r.columnCount(), 2u);
}

TEST(QueryResult, ScalarOfAnEmptyOrNullResultIsNullopt) {
    EXPECT_FALSE(FakeAdapter::table({"a"}, {}).scalar().has_value());
    EXPECT_FALSE(FakeAdapter::table({"a"}, {{"\\N"}}).scalar().has_value());
}

TEST(QueryResult, RenderedTableShowsNullsAndTruncates) {
    QueryResult r = FakeAdapter::table({"a"}, {{"\\N"}, {std::string(80, 'x')}});
    const std::string table = r.toTable();
    EXPECT_NE(table.find("NULL"), std::string::npos);
    EXPECT_NE(table.find("..."), std::string::npos) << "a long cell should be truncated";
    EXPECT_NE(table.find("(2 rows)"), std::string::npos);
}

// ------------------------------------------------------------- FakeAdapter -----

TEST(FakeAdapter, DistinguishesConnectionFailureFromQueryFailure) {
    // Three outcomes, not two. "Fix your SQL" and "the server is down" call for
    // completely different responses.
    FakeAdapter down;
    down.failConnection("the server refused the connection");
    const DatabaseError e = down.connect();
    EXPECT_EQ(e.status, DatabaseStatus::ConnectionFailed);
    EXPECT_FALSE(down.isConnected());

    FakeAdapter up;
    ASSERT_TRUE(up.connect().ok());
    DatabaseError queryError;
    queryError.status          = DatabaseStatus::QueryFailed;
    queryError.message         = "syntax error";
    queryError.databaseMessage = "ERROR: syntax error at or near \"FROM\"";
    up.failOn("SELECT", queryError);

    auto result = up.execute("SELECT bad syntax");
    EXPECT_FALSE(result.ok());
    EXPECT_EQ(result.error.status, DatabaseStatus::QueryFailed);
}

TEST(FakeAdapter, RefusesToRunWhenNotConnected) {
    FakeAdapter a;
    auto        r = a.execute("SELECT 1");
    EXPECT_EQ(r.error.status, DatabaseStatus::ConnectionFailed);
}

TEST(FakeAdapter, AppliesTheSamePolicyAsProduction) {
    // A fake more permissive than production would let a policy regression through every
    // test that uses it.
    FakeAdapter a;
    ASSERT_TRUE(a.connect().ok());
    a.respondTo("", FakeAdapter::table({"x"}, {{"1"}}));

    auto refused = a.execute("DROP TABLE users");
    EXPECT_FALSE(refused.ok());
    EXPECT_EQ(refused.error.status, DatabaseStatus::RejectedByPolicy);
}

TEST(FakeAdapter, ARefusedStatementIsNeverSentToTheBackend) {
    // The property that matters: the gate must run BEFORE the wire, not after.
    FakeAdapter a;
    ASSERT_TRUE(a.connect().ok());
    a.respondTo("", FakeAdapter::table({"x"}, {{"1"}}));

    a.execute("DELETE FROM users");
    ASSERT_EQ(a.calls().size(), 1u);
    EXPECT_EQ(a.calls()[0].sql, "DELETE FROM users");
    EXPECT_FALSE(a.calls()[0].reachedBackend)
        << "a refused statement must not reach the backend";

    a.execute("SELECT 1");
    ASSERT_EQ(a.calls().size(), 2u);
    EXPECT_TRUE(a.calls()[1].reachedBackend);
}

TEST(FakeAdapter, ExecuteInternalBypassesThePolicyForCatalogQueries) {
    // The statistics provider reads pg_stats, which is a SELECT and would pass anyway.
    // The distinction is that this path is documented as internal and is never reachable
    // from a user-supplied string.
    FakeAdapter a;
    ASSERT_TRUE(a.connect().ok());
    a.respondTo("SET", FakeAdapter::table({"x"}, {{"ok"}}));
    auto r = a.executeInternal("SET statement_timeout = 1000");
    EXPECT_TRUE(r.ok()) << "internal statements are not policy-checked";
}

TEST(FakeAdapter, LaterRulesOverrideEarlierOnes) {
    FakeAdapter a;
    ASSERT_TRUE(a.connect().ok());
    a.respondTo("SELECT", FakeAdapter::table({"x"}, {{"general"}}));
    a.respondTo("SELECT specific", FakeAdapter::table({"x"}, {{"specific"}}));
    EXPECT_EQ(a.execute("SELECT specific thing")->scalar(), "specific");
    EXPECT_EQ(a.execute("SELECT other thing")->scalar(), "general");
}

// -------------------------------------------------------- PostgresAdapter ------

TEST(PostgresAdapter, ReportsWhetherLibpqWasCompiledIn) {
    // Either answer is valid; what matters is that the build does not silently pretend.
    const bool compiled = postgresSupportCompiledIn();
    auto       adapter  = PostgresAdapter::create(ConnectionConfig{});
    if (compiled) {
        ASSERT_NE(adapter, nullptr);
        EXPECT_FALSE(adapter->isConnected()) << "create() must not connect";
    } else {
        EXPECT_EQ(adapter, nullptr) << "without libpq, create() must return nullptr";
    }
}

TEST(PostgresAdapter, ExplainAnalyzeRequiresExplicitAcknowledgement) {
    if (!postgresSupportCompiledIn()) GTEST_SKIP() << "libpq not compiled in";
    auto adapter = PostgresAdapter::create(ConnectionConfig{});
    ASSERT_NE(adapter, nullptr);

    // Refused BEFORE any connection is attempted, so the check is on the flag and not
    // on connectivity. Every other path in the adapter is guaranteed not to execute
    // anything; this one steps outside that guarantee and has to say so.
    auto r = adapter->explainAnalyze("SELECT 1", /*acknowledgeExecution=*/false);
    EXPECT_FALSE(r.ok());
    EXPECT_EQ(r.error.status, DatabaseStatus::RejectedByPolicy);
    EXPECT_NE(r.error.message.find("executes the query"), std::string::npos)
        << r.error.message;
}

TEST(PostgresAdapter, RefusesAWritingStatementWithoutConnecting) {
    if (!postgresSupportCompiledIn()) GTEST_SKIP() << "libpq not compiled in";
    ConnectionConfig unreachable;
    unreachable.host                  = "127.0.0.1";
    unreachable.port                  = 1;      // nothing listens here
    unreachable.connectTimeoutSeconds = 1;
    auto adapter = PostgresAdapter::create(unreachable);
    ASSERT_NE(adapter, nullptr);

    // If the policy ran after connecting, this would report ConnectionFailed. It
    // reports RejectedByPolicy, which proves the ordering.
    auto r = adapter->execute("DROP TABLE users");
    EXPECT_EQ(r.error.status, DatabaseStatus::RejectedByPolicy);
}

// ---------------------------------------------------------- EXPLAIN parsing ----

namespace {

/// A realistic EXPLAIN (FORMAT JSON) document, trimmed to the fields we read.
const char* kExplainJson = R"JSON([
  {
    "Plan": {
      "Node Type": "Hash Join",
      "Parallel Aware": false,
      "Join Type": "Inner",
      "Startup Cost": 1783.00,
      "Total Cost": 6230.01,
      "Plan Rows": 172296,
      "Plan Width": 18,
      "Hash Cond": "(o.user_id = u.id)",
      "Plans": [
        {
          "Node Type": "Seq Scan",
          "Parent Relationship": "Outer",
          "Relation Name": "orders",
          "Alias": "o",
          "Startup Cost": 0.00,
          "Total Cost": 3971.00,
          "Plan Rows": 181162,
          "Plan Width": 10,
          "Filter": "(amount > 100)"
        },
        {
          "Node Type": "Hash",
          "Parent Relationship": "Inner",
          "Startup Cost": 1189.00,
          "Total Cost": 1189.00,
          "Plan Rows": 47553,
          "Plans": [
            {
              "Node Type": "Seq Scan",
              "Relation Name": "users",
              "Alias": "u",
              "Total Cost": 1189.00,
              "Plan Rows": 47553,
              "Filter": "(age > 25)"
            }
          ]
        }
      ]
    }
  }
])JSON";

const char* kExplainAnalyzeJson = R"JSON([
  {
    "Plan": {
      "Node Type": "Nested Loop",
      "Total Cost": 100.5,
      "Plan Rows": 12,
      "Actual Startup Time": 0.031,
      "Actual Total Time": 4.512,
      "Actual Rows": 3,
      "Actual Loops": 5,
      "Plans": [
        {
          "Node Type": "Index Scan",
          "Relation Name": "users",
          "Index Name": "users_pkey",
          "Index Cond": "(id = 42)",
          "Total Cost": 8.3,
          "Plan Rows": 1,
          "Actual Rows": 1,
          "Actual Loops": 1,
          "Sort Key": ["u.name", "u.age DESC"]
        }
      ]
    },
    "Planning Time": 0.512,
    "Execution Time": 6.001
  }
])JSON";

}  // namespace

TEST(PostgresPlan, ParsesAPlanTree) {
    auto parsed = parseExplainJson(kExplainJson);
    ASSERT_TRUE(parsed.ok()) << (parsed.errors().empty() ? "" : parsed.errors()[0].message);

    const PostgresPlan& plan = *parsed;
    ASSERT_NE(plan.root, nullptr);
    EXPECT_EQ(plan.root->nodeType, "Hash Join");
    EXPECT_EQ(plan.root->joinType, "Inner");
    EXPECT_EQ(*plan.root->totalCost, 6230.01);
    EXPECT_EQ(*plan.root->planRows, 172296);
    EXPECT_EQ(plan.root->hashCondition, "(o.user_id = u.id)");
    ASSERT_EQ(plan.root->children.size(), 2u);
    EXPECT_EQ(plan.root->children[0]->relationName, "orders");
    EXPECT_EQ(plan.root->children[0]->alias, "o");
    EXPECT_EQ(plan.root->children[0]->filter, "(amount > 100)");
    EXPECT_EQ(plan.nodeCount(), 4u);
}

TEST(PostgresPlan, PlainExplainHasNoActuals) {
    auto parsed = parseExplainJson(kExplainJson);
    ASSERT_TRUE(parsed.ok());
    // The distinction the whole comparison rests on: an estimate is not a measurement.
    EXPECT_FALSE(parsed->analyzed);
    EXPECT_FALSE(parsed->root->actualRows.has_value());
    EXPECT_FALSE(parsed->executionTimeMs.has_value());
}

TEST(PostgresPlan, ExplainAnalyzeCarriesActualsAndIsMarkedAsExecuted) {
    auto parsed = parseExplainJson(kExplainAnalyzeJson);
    ASSERT_TRUE(parsed.ok());
    EXPECT_TRUE(parsed->analyzed);
    EXPECT_EQ(*parsed->executionTimeMs, 6.001);
    EXPECT_EQ(*parsed->planningTimeMs, 0.512);
    EXPECT_EQ(*parsed->root->actualRows, 3);
    EXPECT_EQ(*parsed->root->actualLoops, 5);
}

TEST(PostgresPlan, ActualRowsArePerLoopAndMustBeMultiplied) {
    // The single most common mistake when reading EXPLAIN ANALYZE. PostgreSQL reports
    // rows PER LOOP, so a nested loop's inner side showing "rows=3 loops=5" produced 15
    // rows in total, not 3.
    auto parsed = parseExplainJson(kExplainAnalyzeJson);
    ASSERT_TRUE(parsed.ok());
    EXPECT_EQ(*parsed->root->actualRows, 3) << "per loop";
    EXPECT_EQ(*parsed->root->totalActualRows(), 15) << "3 rows x 5 loops";

    // With one loop the two agree, which is why the bug is easy to miss.
    EXPECT_EQ(*parsed->root->children[0]->totalActualRows(), 1);
}

TEST(PostgresPlan, KeepsNodeTypesWeHaveNoEquivalentFor) {
    // An Index Scan has no counterpart in our engine. It must survive the round trip
    // with its name intact rather than being mapped to something we do have — the
    // divergence is the interesting part of the comparison.
    auto parsed = parseExplainJson(kExplainAnalyzeJson);
    ASSERT_TRUE(parsed.ok());
    ASSERT_EQ(parsed->root->children.size(), 1u);
    EXPECT_EQ(parsed->root->children[0]->nodeType, "Index Scan");
    EXPECT_EQ(parsed->root->children[0]->indexName, "users_pkey");
    EXPECT_EQ(parsed->root->children[0]->indexCondition, "(id = 42)");
}

TEST(PostgresPlan, ReadsSortKeys) {
    auto parsed = parseExplainJson(kExplainAnalyzeJson);
    ASSERT_TRUE(parsed.ok());
    const auto& keys = parsed->root->children[0]->sortKeys;
    ASSERT_EQ(keys.size(), 2u);
    EXPECT_EQ(keys[0], "u.name");
    EXPECT_EQ(keys[1], "u.age DESC");
}

TEST(PostgresPlan, MissingFieldsAreAbsentRatherThanZero) {
    // Which fields appear depends on node type, options and server version. An
    // integration that breaks when a field moves is not much of an integration.
    auto parsed = parseExplainJson(R"([{"Plan": {"Node Type": "Result"}}])");
    ASSERT_TRUE(parsed.ok());
    EXPECT_EQ(parsed->root->nodeType, "Result");
    EXPECT_FALSE(parsed->root->totalCost.has_value());
    EXPECT_FALSE(parsed->root->planRows.has_value());
    EXPECT_FALSE(parsed->root->actualRows.has_value());
    EXPECT_TRUE(parsed->root->relationName.empty());
}

TEST(PostgresPlan, AcceptsABareObjectAsWellAsAnArray) {
    auto asArray  = parseExplainJson(R"([{"Plan": {"Node Type": "Result"}}])");
    auto asObject = parseExplainJson(R"({"Plan": {"Node Type": "Result"}})");
    EXPECT_TRUE(asArray.ok());
    EXPECT_TRUE(asObject.ok()) << "a caller that already unwrapped it is not punished";
}

TEST(PostgresPlan, RejectsMalformedExplainOutput) {
    for (const char* json : {
             "not json",
             "[]",                                   // empty array
             R"([{"NotAPlan": {}}])",                // no Plan key
             R"("just a string")",                   // neither array nor object
             R"([{"Plan": "not an object"}])",
         }) {
        auto parsed = parseExplainJson(json);
        EXPECT_FALSE(parsed.ok()) << json;
        EXPECT_FALSE(parsed.errors().empty()) << json;
    }
}

TEST(PostgresPlan, KeepsTheRawJsonSoNothingIsSilentlyLost) {
    auto parsed = parseExplainJson(kExplainJson);
    ASSERT_TRUE(parsed.ok());
    EXPECT_EQ(parsed->rawJson, kExplainJson)
        << "the raw document is kept so a developer can see what was parsed from what";
}

TEST(PostgresPlan, RendersATreeWithEstimatesAndActuals) {
    auto parsed = parseExplainJson(kExplainAnalyzeJson);
    ASSERT_TRUE(parsed.ok());
    const std::string rendered = parsed->render();
    EXPECT_NE(rendered.find("Nested Loop"), std::string::npos);
    EXPECT_NE(rendered.find("Index Scan"), std::string::npos);
    EXPECT_NE(rendered.find("pg rows="), std::string::npos);
    EXPECT_NE(rendered.find("actual rows="), std::string::npos);
    EXPECT_NE(rendered.find("loops"), std::string::npos) << "loops must be visible";
    EXPECT_NE(rendered.find("Execution Time"), std::string::npos);
}

TEST(PostgresPlan, CloneIsADeepCopy) {
    auto parsed = parseExplainJson(kExplainJson);
    ASSERT_TRUE(parsed.ok());
    PostgresPlanNodePtr copy = parsed->root->clone();
    ASSERT_NE(copy, nullptr);
    EXPECT_NE(copy.get(), parsed->root.get());
    EXPECT_EQ(copy->nodeType, parsed->root->nodeType);
    ASSERT_EQ(copy->children.size(), parsed->root->children.size());
    EXPECT_NE(copy->children[0].get(), parsed->root->children[0].get());
    EXPECT_EQ(copy->children[0]->relationName, "orders");
}

// ----------------------------------------------- the n_distinct sign convention --

TEST(PostgresStatistics, PositiveNDistinctIsAnAbsoluteCount) {
    EXPECT_EQ(PostgresStatisticsProvider::resolveDistinctValues(70.0, 50000.0), 70.0);
    EXPECT_EQ(PostgresStatisticsProvider::resolveDistinctValues(4.0, 200000.0), 4.0);
}

TEST(PostgresStatistics, NegativeNDistinctIsAFractionOfTheRowCount) {
    // PostgreSQL's documented convention, and the conversion that matters most: loading
    // it raw would hand the cost model a NEGATIVE distinct count, and 1/NDV would then
    // produce a negative selectivity.
    //
    //   -1    means every value is distinct (a unique column)
    //   -0.5  means half as many distinct values as rows
    EXPECT_EQ(PostgresStatisticsProvider::resolveDistinctValues(-1.0, 50000.0), 50000.0);
    EXPECT_EQ(PostgresStatisticsProvider::resolveDistinctValues(-0.5, 200000.0), 100000.0);
    EXPECT_EQ(PostgresStatisticsProvider::resolveDistinctValues(-0.25395, 200000.0),
              0.25395 * 200000.0);
}

TEST(PostgresStatistics, ZeroNDistinctMeansUnknownNotZeroDistinctValues) {
    // A column with zero distinct values is impossible; zero is PostgreSQL's "unknown".
    // Returning 0 would make 1/NDV a division by zero.
    EXPECT_FALSE(PostgresStatisticsProvider::resolveDistinctValues(0.0, 50000.0).has_value());
}

TEST(PostgresStatistics, ANegativeFractionWithNoRowCountCannotBeResolved) {
    // The fraction has nothing to scale by, so the honest answer is "unknown" and the
    // documented default applies.
    EXPECT_FALSE(PostgresStatisticsProvider::resolveDistinctValues(-1.0, std::nullopt)
                     .has_value());
    EXPECT_FALSE(PostgresStatisticsProvider::resolveDistinctValues(-1.0, 0.0).has_value());
}

// -------------------------------------------------------------- array bounds ---

TEST(PostgresStatistics, HistogramBoundsComeFromTheOrderedEndpoints) {
    const auto b = PostgresStatisticsProvider::parseHistogramBounds("{1,17,33,49,99}");
    ASSERT_TRUE(b.has_value());
    EXPECT_EQ(b->minimum, 1.0);
    EXPECT_EQ(b->maximum, 99.0);
}

TEST(PostgresStatistics, NonNumericHistogramBoundsAreRefusedRatherThanGuessed) {
    // A lexicographic range needs a string-to-fraction mapping this project does not
    // have, so a text column gets no range and the default range selectivity applies.
    EXPECT_FALSE(PostgresStatisticsProvider::parseHistogramBounds("{alpha,beta,gamma}")
                     .has_value());
    EXPECT_FALSE(
        PostgresStatisticsProvider::parseHistogramBounds("{2024-01-01,2024-06-01}")
            .has_value());
}

TEST(PostgresStatistics, MalformedArraysAreRefused) {
    for (const char* literal : {"", "{}", "{1}", "not an array", "1,2,3", "{1,2"}) {
        EXPECT_FALSE(PostgresStatisticsProvider::parseHistogramBounds(literal).has_value())
            << literal;
    }
}

TEST(PostgresStatistics, MostCommonValuesNeedMinMaxOverTheWholeArray) {
    // most_common_vals is ordered by FREQUENCY, not by value, so the endpoints mean
    // nothing. This is the array PostgreSQL gives for a low-cardinality column — and it
    // gives NO histogram for those, so this is the only source of a range for them.
    const auto b = PostgresStatisticsProvider::parseUnorderedBounds("{51,52,55,18,87,50}");
    ASSERT_TRUE(b.has_value());
    EXPECT_EQ(b->minimum, 18.0) << "not the first element";
    EXPECT_EQ(b->maximum, 87.0) << "not the last element";
}

TEST(PostgresStatistics, OneNonNumericElementMakesTheWholeMcvArrayUnusable) {
    // Skipping the bad element and using the rest would silently narrow the range.
    EXPECT_FALSE(
        PostgresStatisticsProvider::parseUnorderedBounds("{1,2,notanumber,4}").has_value());
}

TEST(PostgresStatistics, ArrayElementsRespectQuoting) {
    const auto parts = PostgresStatisticsProvider::parseArrayElements(R"({a,"b,c",d})");
    ASSERT_EQ(parts.size(), 3u) << "a quoted comma is not a separator";
    EXPECT_EQ(parts[0], "a");
    EXPECT_EQ(parts[1], "b,c");
    EXPECT_EQ(parts[2], "d");
}

// ------------------------------------------------------------- SQL quoting -----

TEST(PostgresStatistics, QuotingALiteralDoublesInternalQuotes) {
    EXPECT_EQ(quoteSqlLiteral("users"), "'users'");
    EXPECT_EQ(quoteSqlLiteral("it's"), "'it''s'");
    // The obvious injection attempt, neutralised: the closing quote is doubled, so the
    // whole thing stays one literal.
    EXPECT_EQ(quoteSqlLiteral("x'; DROP TABLE users; --"), "'x''; DROP TABLE users; --'");
}

TEST(PostgresStatistics, TableNamesAreQuotedInTheCatalogQueries) {
    const std::string sql = PostgresStatisticsProvider::tableStatisticsQuery(
        "public", {"users", "x'; DROP TABLE users; --"});

    // The attempted injection survives only as a quoted literal, with its closing quote
    // doubled.
    EXPECT_NE(sql.find("'x''; DROP TABLE users; --'"), std::string::npos) << sql;

    // And the literal is never closed early. The test that matters: every occurrence of
    // `'` that is followed by `;` must be part of a DOUBLED quote — a lone `';` would
    // mean the literal ended and the rest became executable SQL.
    for (size_t i = sql.find("';"); i != std::string::npos; i = sql.find("';", i + 1)) {
        ASSERT_GT(i, 0u) << sql;
        EXPECT_EQ(sql[i - 1], '\'')
            << "a single quote before ';' at offset " << i
            << " closes the literal and makes the rest executable:\n"
            << sql;
    }

    // Every quote in the statement is paired.
    EXPECT_EQ(std::count(sql.begin(), sql.end(), '\'') % 2, 0) << sql;
}

TEST(PostgresStatistics, AnEmptyTableListDoesNotProduceInvalidSql) {
    // `IN ()` is a syntax error. `IN (NULL)` matches nothing, which is the intent.
    const std::string sql = PostgresStatisticsProvider::tableStatisticsQuery("public", {});
    EXPECT_EQ(sql.find("IN ()"), std::string::npos) << sql;
    EXPECT_NE(sql.find("(NULL)"), std::string::npos) << sql;
}

// ------------------------------------------------------- statistics import -----

namespace {

/// A fake adapter primed with realistic pg_class and pg_stats responses.
std::shared_ptr<FakeAdapter> statisticsAdapter() {
    auto a = std::make_shared<FakeAdapter>();
    a->connect();

    a->respondTo("FROM pg_class",
                 FakeAdapter::table({"table_name", "reltuples", "relpages"},
                                    {
                                        {"users", "50000", "564"},
                                        {"orders", "200000", "1471"},
                                        // Never ANALYZEd: reltuples is -1, relpages 0.
                                        {"fresh", "-1", "0"},
                                    }));

    a->respondTo(
        "FROM pg_stats",
        FakeAdapter::table(
            {"table_name", "column_name", "n_distinct", "null_frac", "histogram_bounds",
             "most_common_vals", "mcv_count", "correlation"},
            {
                // A unique column: the negative-fraction convention, plus a histogram.
                {"users", "id", "-1", "0", "{2,550,1052,49999}", "\\N", "\\N", "1"},
                // Low cardinality: NO histogram, a COMPLETE mcv list.
                {"users", "age", "70", "0.019", "\\N", "{51,52,18,87}", "70", "0.1"},
                // Text: an mcv list that is complete but not numeric.
                {"users", "city", "30", "0.0105", "\\N", "{city_0,city_3}", "30", "0"},
                // A column with nothing usable at all.
                {"users", "email", "0", "\\N", "\\N", "\\N", "\\N", "\\N"},
                {"orders", "user_id", "-0.25395", "0", "{9,1000,50000}", "\\N", "\\N", "0"},
            }));
    return a;
}

}  // namespace

TEST(PostgresStatistics, ImportsRowAndPageCounts) {
    PostgresStatisticsProvider provider(statisticsAdapter());
    StatisticsImportReport     report;
    const DatabaseStatistics   stats = provider.import({"users", "orders", "fresh"}, &report);

    ASSERT_NE(stats.table("users"), nullptr);
    EXPECT_EQ(*stats.table("users")->rowCount, 50000.0);
    EXPECT_EQ(*stats.table("users")->pageCount, 564.0);
    EXPECT_EQ(*stats.table("orders")->rowCount, 200000.0);
}

TEST(PostgresStatistics, ReltuplesOfMinusOneMeansNeverAnalyzedNotMinusOneRows) {
    // Loading -1 as a row count would give the table a negative cardinality, and every
    // cost above it would be nonsense.
    PostgresStatisticsProvider provider(statisticsAdapter());
    StatisticsImportReport     report;
    const DatabaseStatistics   stats = provider.import({"fresh"}, &report);

    ASSERT_NE(stats.table("fresh"), nullptr);
    EXPECT_FALSE(stats.table("fresh")->rowCount.has_value())
        << "absent, so Milestone 6's default applies and the estimate is marked defaulted";
    EXPECT_FALSE(stats.table("fresh")->pageCount.has_value());

    bool sawNeverAnalyzed = false;
    for (const auto& t : report.tables) {
        if (t.table == "fresh") sawNeverAnalyzed = t.neverAnalyzed;
    }
    EXPECT_TRUE(sawNeverAnalyzed) << "the report must say why";
    EXPECT_TRUE(report.anyFallback);
}

TEST(PostgresStatistics, AppliesTheNDistinctSignConventionDuringImport) {
    PostgresStatisticsProvider provider(statisticsAdapter());
    const DatabaseStatistics   stats = provider.import({"users", "orders"});

    // -1 x 50000 rows = 50000 distinct
    const ColumnStatistics* id = stats.table("users")->column("id");
    ASSERT_NE(id, nullptr);
    ASSERT_TRUE(id->distinctValues.has_value());
    EXPECT_DOUBLE_EQ(*id->distinctValues, 50000.0);
    EXPECT_GT(*id->distinctValues, 0.0) << "never negative after conversion";

    // -0.25395 x 200000 = 50790
    const ColumnStatistics* userId = stats.table("orders")->column("user_id");
    ASSERT_NE(userId, nullptr);
    EXPECT_NEAR(*userId->distinctValues, 50790.0, 0.5);
}

TEST(PostgresStatistics, TakesBoundsFromAHistogramWhenThereIsOne) {
    PostgresStatisticsProvider provider(statisticsAdapter());
    const DatabaseStatistics   stats = provider.import({"users"});
    const ColumnStatistics*    id    = stats.table("users")->column("id");
    ASSERT_NE(id, nullptr);
    ASSERT_TRUE(id->hasRange());
    EXPECT_EQ(*id->minimumValue, 2.0);
    EXPECT_EQ(*id->maximumValue, 49999.0);
}

TEST(PostgresStatistics, FallsBackToACompleteMcvListWhenThereIsNoHistogram) {
    // The finding that made this necessary: PostgreSQL builds NO histogram for a column
    // whose distinct values all fit in the most-common-values list — which is every
    // low-cardinality column, and so most columns a range predicate targets. Without
    // this fallback, `users.age` would have no range and every `age > n` estimate would
    // use the default 1/3.
    PostgresStatisticsProvider provider(statisticsAdapter());
    const DatabaseStatistics   stats = provider.import({"users"});
    const ColumnStatistics*    age   = stats.table("users")->column("age");
    ASSERT_NE(age, nullptr);
    ASSERT_TRUE(age->hasRange()) << "no histogram, but a complete MCV list";
    EXPECT_EQ(*age->minimumValue, 18.0) << "min over the whole array, not the first element";
    EXPECT_EQ(*age->maximumValue, 87.0);
    EXPECT_EQ(*age->distinctValues, 70.0);
    EXPECT_EQ(*age->nullFraction, 0.019);
}

TEST(PostgresStatistics, ANonNumericMcvListGivesNoRange) {
    PostgresStatisticsProvider provider(statisticsAdapter());
    const DatabaseStatistics   stats = provider.import({"users"});
    const ColumnStatistics*    city  = stats.table("users")->column("city");
    ASSERT_NE(city, nullptr);
    EXPECT_FALSE(city->hasRange()) << "a text range is refused, not guessed";
    // But the NDV and null fraction are still usable.
    EXPECT_EQ(*city->distinctValues, 30.0);
    EXPECT_EQ(*city->nullFraction, 0.0105);
}

TEST(PostgresStatistics, AColumnWithNothingUsableIsReportedAsHavingNoStatistics) {
    PostgresStatisticsProvider provider(statisticsAdapter());
    StatisticsImportReport     report;
    const DatabaseStatistics   stats = provider.import({"users"}, &report);

    EXPECT_EQ(stats.table("users")->column("email"), nullptr)
        << "n_distinct 0 and everything else NULL: nothing to record";

    bool listed = false;
    for (const auto& t : report.tables) {
        if (t.table != "users") continue;
        for (const auto& c : t.columnsWithoutStatistics) {
            if (c == "email") listed = true;
        }
    }
    EXPECT_TRUE(listed) << "the report must name the columns it could not cover";
}

TEST(PostgresStatistics, AConnectionFailureYieldsNoStatisticsRatherThanInventedOnes) {
    // Milestone 6's estimator handles an empty catalog correctly and marks every
    // estimate as defaulted. Inventing figures here would present a fallback as real
    // data, which is exactly what the specification forbids.
    auto adapter = std::make_shared<FakeAdapter>();
    adapter->failConnection("no server");

    PostgresStatisticsProvider provider(adapter);
    StatisticsImportReport     report;
    const DatabaseStatistics   stats = provider.import({"users"}, &report);

    EXPECT_TRUE(stats.tables.empty());
    EXPECT_TRUE(report.connectionFailed);
    EXPECT_TRUE(report.anyFallback);
    EXPECT_NE(report.render().find("FAILED"), std::string::npos);
}

TEST(PostgresStatistics, TheCatalogLabelSaysWhenStatisticsAreIncomplete) {
    // `--stats` shows this label. Presenting a partially-defaulted set as "PostgreSQL
    // statistics" is what the specification forbids.
    PostgresStatisticsProvider provider(statisticsAdapter());
    StatisticsImportReport     report;
    auto catalog = provider.importCatalog({"users", "orders", "fresh"}, &report);

    ASSERT_NE(catalog, nullptr);
    EXPECT_TRUE(report.anyFallback);
    const std::string label = catalog->name();
    EXPECT_NE(label.find("incomplete"), std::string::npos) << label;
    EXPECT_NE(label.find("default"), std::string::npos) << label;
}

TEST(PostgresStatistics, AFullyCoveredImportIsNotLabelledIncomplete) {
    auto adapter = std::make_shared<FakeAdapter>();
    adapter->connect();
    adapter->respondTo("FROM pg_class",
                       FakeAdapter::table({"table_name", "reltuples", "relpages"},
                                          {{"t", "100", "2"}}));
    adapter->respondTo("FROM pg_stats",
                       FakeAdapter::table({"table_name", "column_name", "n_distinct",
                                           "null_frac", "histogram_bounds",
                                           "most_common_vals", "mcv_count", "correlation"},
                                          {{"t", "c", "10", "0", "{1,10}", "\\N", "\\N", "0"}}));

    PostgresStatisticsProvider provider(adapter);
    StatisticsImportReport     report;
    auto catalog = provider.importCatalog({"t"}, &report);
    EXPECT_FALSE(report.anyFallback);
    EXPECT_EQ(std::string(catalog->name()).find("incomplete"), std::string::npos)
        << catalog->name();
    EXPECT_NE(report.render().find("Every statistic came from PostgreSQL"),
              std::string::npos);
}

TEST(PostgresStatistics, TheImportedCatalogDrivesTheCostModel) {
    // The end of the chain: PostgreSQL metadata -> our StatisticsCatalog -> estimates.
    PostgresStatisticsProvider provider(statisticsAdapter());
    auto catalog = provider.importCatalog({"users", "orders"});

    EXPECT_EQ(*catalog->rowCount("users"), 50000.0);
    EXPECT_EQ(*catalog->distinctValues("users", "age"), 70.0);
    EXPECT_FALSE(catalog->rowCount("nonexistent").has_value());
}
