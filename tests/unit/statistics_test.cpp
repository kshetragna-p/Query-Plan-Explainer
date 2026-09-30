// Statistics layer: the structures, the catalog, the JSON loader, and — most
// importantly — the difference between "absent" and "zero".

#include <gtest/gtest.h>

#include "json/json_value.hpp"
#include "stats/statistics.hpp"
#include "stats/statistics_json.hpp"

using namespace qpe;

// ------------------------------------------------------------- structures ----

TEST(Statistics, AbsentIsNotZero) {
    ColumnStatistics c;
    EXPECT_FALSE(c.distinctValues.has_value());
    EXPECT_FALSE(c.anyKnown());

    c.nullFraction = 0.0;
    EXPECT_TRUE(c.nullFraction.has_value());
    EXPECT_TRUE(c.anyKnown());
    // The whole point of std::optional here: "no NULLs" and "nobody told us"
    // must not be the same value.
    EXPECT_EQ(*c.nullFraction, 0.0);
    EXPECT_FALSE(c.distinctValues.has_value());
}

TEST(Statistics, RangeNeedsBothBounds) {
    ColumnStatistics c;
    EXPECT_FALSE(c.hasRange());
    c.minimumValue = 1.0;
    EXPECT_FALSE(c.hasRange()) << "a one-sided bound is not a range";
    c.maximumValue = 10.0;
    EXPECT_TRUE(c.hasRange());
}

TEST(Statistics, EmptyCatalogKnowsNothingWithoutCrashing) {
    EmptyStatisticsCatalog empty;
    EXPECT_EQ(empty.tableStatistics("users"), nullptr);
    EXPECT_EQ(empty.columnStatistics("users", "age"), nullptr);
    EXPECT_FALSE(empty.rowCount("users").has_value());
    EXPECT_FALSE(empty.distinctValues("users", "age").has_value());
}

TEST(Statistics, SampleFixtureHasTheExpectedShape) {
    const InMemoryStatisticsCatalog s = InMemoryStatisticsCatalog::sampleStatistics();
    ASSERT_NE(s.tableStatistics("users"), nullptr);
    EXPECT_EQ(*s.rowCount("users"), 100000.0);
    EXPECT_EQ(*s.rowCount("orders"), 1000000.0);
    EXPECT_EQ(*s.rowCount("products"), 2000.0);
    EXPECT_EQ(*s.distinctValues("users", "age"), 73.0);

    const ColumnStatistics* age = s.columnStatistics("users", "age");
    ASSERT_NE(age, nullptr);
    ASSERT_TRUE(age->hasRange());
    EXPECT_EQ(*age->minimumValue, 18.0);
    EXPECT_EQ(*age->maximumValue, 90.0);
}

TEST(Statistics, SampleFixtureLeavesAccountsWithoutColumnStatistics) {
    // Deliberate: `accounts` has a row count and no column statistics, so the
    // partially-defaulted path is exercised by ordinary queries and not only by
    // tests that go looking for it.
    const InMemoryStatisticsCatalog s = InMemoryStatisticsCatalog::sampleStatistics();
    ASSERT_NE(s.tableStatistics("accounts"), nullptr);
    EXPECT_TRUE(s.tableStatistics("accounts")->rowCount.has_value());
    EXPECT_TRUE(s.tableStatistics("accounts")->columns.empty());
    EXPECT_EQ(s.columnStatistics("accounts", "balance"), nullptr);
}

TEST(Statistics, UnknownTableAndColumnReturnNullptr) {
    const InMemoryStatisticsCatalog s = InMemoryStatisticsCatalog::sampleStatistics();
    EXPECT_EQ(s.tableStatistics("nonexistent"), nullptr);
    EXPECT_EQ(s.columnStatistics("users", "nonexistent"), nullptr);
}

// ------------------------------------------------------------ JSON parser ----

TEST(JsonParser, ParsesEachValueKind) {
    auto r = parseJson(R"({"a":1,"b":"x","c":true,"d":null,"e":[1,2,3],"f":{"g":2.5}})");
    ASSERT_TRUE(r.ok()) << (r.errors().empty() ? "" : r.errors()[0].message);
    const JsonValue& v = **r;
    ASSERT_TRUE(v.isObject());
    EXPECT_EQ(*v.numberMember("a"), 1.0);
    EXPECT_EQ(*v.stringMember("b"), "x");
    EXPECT_EQ(*v.boolMember("c"), true);
    ASSERT_NE(v.member("d"), nullptr);
    EXPECT_TRUE(v.member("d")->isNull());
    ASSERT_NE(v.member("e"), nullptr);
    EXPECT_EQ(v.member("e")->arrayItems.size(), 3u);
    ASSERT_NE(v.member("f"), nullptr);
    EXPECT_EQ(*v.member("f")->numberMember("g"), 2.5);
}

TEST(JsonParser, TypedAccessorsReturnNulloptOnTypeMismatch) {
    auto r = parseJson(R"({"n":1,"s":"x"})");
    ASSERT_TRUE(r.ok());
    // Present but wrong type is nullopt, same as absent — a caller that needs the
    // difference uses member() directly.
    EXPECT_FALSE((*r)->stringMember("n").has_value());
    EXPECT_FALSE((*r)->numberMember("s").has_value());
    EXPECT_FALSE((*r)->numberMember("missing").has_value());
}

TEST(JsonParser, HandlesEscapesAndNegativeAndExponentNumbers) {
    auto r = parseJson(R"({"s":"a\"b\\c\ndA","n":-1.5e3})");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(*(*r)->stringMember("s"), "a\"b\\c\nd" "A");
    EXPECT_EQ(*(*r)->numberMember("n"), -1500.0);
}

TEST(JsonParser, RejectsMalformedInputWithALocation) {
    struct Case { const char* text; };
    const Case bad[] = {
        {R"({"a":)"},              // truncated
        {R"({a:1})"},              // unquoted key
        {R"({"a" 1})"},            // missing colon
        {R"([1,2)"},               // unterminated array
        {R"({"a":1} extra)"},      // trailing content
        {R"("unterminated)"},      // unterminated string
        {R"({"a":\x})"},           // not a value
    };
    for (const Case& c : bad) {
        auto r = parseJson(c.text);
        EXPECT_FALSE(r.ok()) << "should have rejected: " << c.text;
        ASSERT_FALSE(r.errors().empty()) << c.text;
        EXPECT_EQ(r.errors()[0].stage, DiagnosticStage::Statistics);
    }
}

TEST(JsonParser, RejectsExcessiveNestingRatherThanOverflowingTheStack) {
    // A recursive-descent parser reading a user-supplied file needs a depth cap,
    // or deeply nested input crashes the process instead of being rejected.
    std::string deep;
    for (int i = 0; i < 500; ++i) deep += "[";
    for (int i = 0; i < 500; ++i) deep += "]";
    auto r = parseJson(deep);
    EXPECT_FALSE(r.ok());
    ASSERT_FALSE(r.errors().empty());
    EXPECT_NE(r.errors()[0].message.find("too deep"), std::string::npos);
}

// ------------------------------------------------------- statistics loader ---

TEST(StatisticsJson, LoadsTablesAndColumns) {
    const std::string text = R"({
      "tables": {
        "users": {
          "rowCount": 100000,
          "pageCount": 1000,
          "columns": {
            "id":  { "distinctValues": 100000, "nullFraction": 0 },
            "age": { "distinctValues": 70, "min": 18, "max": 90 }
          }
        },
        "orders": { "rowCount": 1000000 }
      }
    })";
    auto r = parseStatisticsJson(text);
    ASSERT_TRUE(r.ok()) << (r.errors().empty() ? "" : r.errors()[0].message);
    const DatabaseStatistics& db = *r;

    ASSERT_NE(db.table("users"), nullptr);
    EXPECT_EQ(*db.table("users")->rowCount, 100000.0);
    EXPECT_EQ(*db.table("users")->pageCount, 1000.0);
    ASSERT_NE(db.table("users")->column("age"), nullptr);
    EXPECT_EQ(*db.table("users")->column("age")->distinctValues, 70.0);
    EXPECT_EQ(*db.table("users")->column("age")->minimumValue, 18.0);
    EXPECT_EQ(*db.table("users")->column("age")->maximumValue, 90.0);

    // A table with only a row count keeps its columns absent, not defaulted.
    ASSERT_NE(db.table("orders"), nullptr);
    EXPECT_EQ(*db.table("orders")->rowCount, 1000000.0);
    EXPECT_TRUE(db.table("orders")->columns.empty());
    EXPECT_FALSE(db.table("orders")->pageCount.has_value());
}

TEST(StatisticsJson, AbsentFieldsStayAbsentRatherThanBeingDefaultedAtLoadTime) {
    auto r = parseStatisticsJson(R"({"tables":{"t":{"columns":{"c":{}}}}})");
    ASSERT_TRUE(r.ok());
    const TableStatistics* t = (*r).table("t");
    ASSERT_NE(t, nullptr);
    // If the loader substituted a default here, the estimator could never mark an
    // estimate as defaulted — the information would already be gone.
    EXPECT_FALSE(t->rowCount.has_value());
    EXPECT_FALSE(t->pageCount.has_value());
    ASSERT_NE(t->column("c"), nullptr);
    EXPECT_FALSE(t->column("c")->distinctValues.has_value());
    EXPECT_FALSE(t->column("c")->anyKnown());
}

TEST(StatisticsJson, AcceptsBothRangeSpellings) {
    auto shortForm = parseStatisticsJson(
        R"({"tables":{"t":{"columns":{"c":{"min":1,"max":9}}}}})");
    auto longForm = parseStatisticsJson(
        R"({"tables":{"t":{"columns":{"c":{"minimumValue":1,"maximumValue":9}}}}})");
    ASSERT_TRUE(shortForm.ok());
    ASSERT_TRUE(longForm.ok());
    EXPECT_EQ(*(*shortForm).table("t")->column("c")->minimumValue, 1.0);
    EXPECT_EQ(*(*longForm).table("t")->column("c")->minimumValue, 1.0);
}

TEST(StatisticsJson, RejectsInvalidValues) {
    struct Case {
        const char* text;
        const char* expectedFragment;
    };
    const Case bad[] = {
        {R"({"tables":{"t":{"rowCount":-1}}})", "must not be negative"},
        {R"({"tables":{"t":{"columns":{"c":{"distinctValues":-5}}}}})", "must not be negative"},
        {R"({"tables":{"t":{"columns":{"c":{"nullFraction":1.5}}}}})", "must be in [0, 1]"},
        {R"({"tables":{"t":{"columns":{"c":{"nullFraction":-0.1}}}}})", "must be in [0, 1]"},
        {R"({"tables":{"t":{"columns":{"c":{"min":9,"max":1}}}}})", "is greater than"},
        {R"({"tables":{"t":{"columns":{"c":{"min":1}}}}})", "supplied together"},
        {R"({"tables":{"t":{"columns":{"c":{"max":1}}}}})", "supplied together"},
        {R"({"tables":{"t":{"rowCount":"lots"}}})", "must be a number"},
        {R"({"tables":[]})", "keyed by table name"},
        {R"({"stats":{}})", "no 'tables' member"},
        {R"([])", "must be a JSON object"},
    };
    for (const Case& c : bad) {
        auto r = parseStatisticsJson(c.text);
        EXPECT_FALSE(r.ok()) << "should have rejected: " << c.text;
        ASSERT_FALSE(r.errors().empty()) << c.text;
        bool found = false;
        for (const auto& d : r.errors()) {
            if (d.message.find(c.expectedFragment) != std::string::npos) found = true;
        }
        EXPECT_TRUE(found) << "for " << c.text << " expected a message containing '"
                           << c.expectedFragment << "', got: " << r.errors()[0].message;
    }
}

TEST(StatisticsJson, StringRangesAreRejectedRatherThanGuessed) {
    // A lexicographic range would need a string-to-fraction mapping this project
    // has no honest way to build, so it is refused rather than half-used.
    auto r = parseStatisticsJson(
        R"({"tables":{"t":{"columns":{"c":{"min":"a","max":"z"}}}}})");
    EXPECT_FALSE(r.ok());
    ASSERT_FALSE(r.errors().empty());
    EXPECT_NE(r.errors()[0].message.find("must be numbers"), std::string::npos);
}

TEST(StatisticsJson, RoundTripsThroughTheWriter) {
    const DatabaseStatistics original =
        InMemoryStatisticsCatalog::sampleStatistics().statistics();
    const std::string text = writeStatisticsJson(original);

    auto reparsed = parseStatisticsJson(text);
    ASSERT_TRUE(reparsed.ok()) << (reparsed.errors().empty() ? "" : reparsed.errors()[0].message);

    const DatabaseStatistics& back = *reparsed;
    ASSERT_EQ(back.tables.size(), original.tables.size());
    for (const auto& [name, t] : original.tables) {
        ASSERT_NE(back.table(name), nullptr) << name;
        EXPECT_EQ(back.table(name)->rowCount, t.rowCount) << name;
        EXPECT_EQ(back.table(name)->pageCount, t.pageCount) << name;
        ASSERT_EQ(back.table(name)->columns.size(), t.columns.size()) << name;
        for (const auto& [colName, c] : t.columns) {
            const ColumnStatistics* b = back.table(name)->column(colName);
            ASSERT_NE(b, nullptr) << name << "." << colName;
            EXPECT_EQ(b->distinctValues, c.distinctValues) << name << "." << colName;
            EXPECT_EQ(b->nullFraction, c.nullFraction) << name << "." << colName;
            EXPECT_EQ(b->minimumValue, c.minimumValue) << name << "." << colName;
            EXPECT_EQ(b->maximumValue, c.maximumValue) << name << "." << colName;
        }
    }
}

TEST(StatisticsJson, AnEmptyTablesObjectIsValidAndYieldsNoStatistics) {
    auto r = parseStatisticsJson(R"({"tables":{}})");
    ASSERT_TRUE(r.ok());
    EXPECT_TRUE((*r).tables.empty());
}

TEST(Statistics, RenderIncludesTheSourceAndMarksMissingValues) {
    const InMemoryStatisticsCatalog s = InMemoryStatisticsCatalog::sampleStatistics();
    const std::string out = renderStatistics(s, {"users", "accounts", "nonexistent"});
    EXPECT_NE(out.find("sample statistics"), std::string::npos);
    EXPECT_NE(out.find("rowCount  = 100000"), std::string::npos);
    EXPECT_NE(out.find("(no column statistics)"), std::string::npos);
    EXPECT_NE(out.find("(no statistics)"), std::string::npos);
}
