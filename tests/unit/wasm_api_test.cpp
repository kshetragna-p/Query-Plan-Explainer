// The WebAssembly boundary's C ABI, tested natively.
//
// ### Why this can be tested without a browser
//
// The boundary is a plain C ABI — `const char*` in, `const char*` out — so the same
// `qpe_api.cpp` that becomes the wasm module also compiles into a native static library
// that this file links. Every behaviour of the contract is therefore covered by `ctest`,
// on every developer machine, with no wasm toolchain installed.
//
// That is the practical argument for a C ABI over Embind: an Embind-exposed C++ class
// can only be exercised through a JavaScript runtime, so its contract gets tested late,
// slowly, or not at all.
//
// `ts/smoke-test.mjs` covers what this cannot — the actual .wasm, loaded from disk,
// called across the real boundary, with its JSON parsed by a JavaScript runtime.

#include <gtest/gtest.h>

#include <cstring>
#include <set>
#include <string>

#include "json/json_value.hpp"
#include "qpe_api.h"

using namespace qpe;

namespace {

/// Call the C ABI and return the JSON, freeing the engine's allocation.
///
/// Every test goes through this, so every test also exercises the ownership protocol:
/// the engine allocates, the caller frees with `qpe_free`. A leak here would show up
/// under the sanitizer build.
std::string analyze(const std::string& sql, const std::string& options = "") {
    const char* raw = qpe_analyze_query(sql.c_str(), options.empty() ? nullptr : options.c_str());
    if (!raw) return {};
    std::string out(raw);
    qpe_free(raw);
    return out;
}

std::string checkPolicy(const std::string& sql) {
    const char* raw = qpe_check_policy(sql.c_str());
    if (!raw) return {};
    std::string out(raw);
    qpe_free(raw);
    return out;
}

/// Parse the response, failing the test if it is not valid JSON.
JsonValuePtr parse(const std::string& json) {
    Result<JsonValuePtr> doc = parseJson(json);
    if (!doc.ok()) {
        ADD_FAILURE() << "the boundary returned invalid JSON: "
                      << (doc.errors().empty() ? "" : doc.errors()[0].message)
                      << "\n--- payload ---\n"
                      << json.substr(0, 400);
        return nullptr;
    }
    return doc.release();
}

const char* kWorkedExample =
    "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id "
    "WHERE u.age > 25 AND o.amount > 100";

}  // namespace

// ---------------------------------------------------------------- versioning ---

TEST(WasmApi, ReportsAnEngineAndContractVersion) {
    const char* version = qpe_engine_version();
    ASSERT_NE(version, nullptr);
    EXPECT_GT(std::strlen(version), 0u);
    // Statically allocated: calling qpe_free on it would be a double-free, so the header
    // says not to and this test documents that it is safe to hold.
    EXPECT_EQ(qpe_engine_version(), version) << "the same pointer every call";

    EXPECT_EQ(qpe_contract_version(), 1);
}

// ------------------------------------------------------------ the happy path ---

TEST(WasmApi, ReturnsEveryStageTheContractPromises) {
    JsonValuePtr doc = parse(analyze(kWorkedExample));
    ASSERT_NE(doc, nullptr);

    EXPECT_EQ(doc->boolMember("success"), true);
    EXPECT_EQ(doc->numberMember("contractVersion"), 1.0);
    EXPECT_TRUE(doc->stringMember("engineVersion").has_value());
    EXPECT_EQ(doc->stringMember("sql"), kWorkedExample);

    // The stages §16 of the specification asks for.
    for (const char* key : {"ast", "logicalPlan", "optimization", "optimizedPlan",
                            "physicalPlan", "costSummary", "relationalAlgebra"}) {
        EXPECT_NE(doc->member(key), nullptr) << "missing stage: " << key;
    }
}

TEST(WasmApi, ExposesNoCppTypesOnlyJson) {
    // The response must be a self-describing document. Any pointer, handle or type name
    // leaking through would couple the frontend to the engine's internals.
    const std::string json = analyze(kWorkedExample);
    EXPECT_EQ(json.find("0x"), std::string::npos) << "a raw pointer appears in the payload";
    EXPECT_EQ(json.find("std::"), std::string::npos);
    EXPECT_EQ(json.find("qpe::"), std::string::npos);
    EXPECT_EQ(json.find("unique_ptr"), std::string::npos);
    // It should parse as one complete JSON object.
    ASSERT_NE(parse(json), nullptr);
    EXPECT_EQ(json.front(), '{');
    EXPECT_EQ(json.back(), '}');
}

TEST(WasmApi, TokensAreOmittedByDefaultAndIncludedOnRequest) {
    // §23: avoid serializing what nobody reads. Tokens are the largest and least used
    // part of the response.
    JsonValuePtr without = parse(analyze(kWorkedExample));
    ASSERT_NE(without, nullptr);
    EXPECT_EQ(without->member("tokens"), nullptr);

    JsonValuePtr with = parse(analyze(kWorkedExample, R"({"includeTokens":true})"));
    ASSERT_NE(with, nullptr);
    const JsonValue* tokens = with->member("tokens");
    ASSERT_NE(tokens, nullptr);
    ASSERT_TRUE(tokens->isArray());
    EXPECT_GT(tokens->arrayItems.size(), 10u);

    // And omitting them is a real saving, not a nominal one.
    EXPECT_LT(analyze(kWorkedExample).size(),
              analyze(kWorkedExample, R"({"includeTokens":true})").size());
}

TEST(WasmApi, OptionsControlTheResponseSize) {
    const size_t lean = analyze(kWorkedExample,
                                R"({"includeRelationalAlgebra":false})").size();
    const size_t full = analyze(kWorkedExample,
                                R"({"includeRelationalAlgebra":true})").size();
    EXPECT_LT(lean, full);

    // Pretty-printing is off by default: it roughly doubles the payload for no benefit
    // to a machine consumer.
    EXPECT_LT(analyze(kWorkedExample, R"({"pretty":false})").size(),
              analyze(kWorkedExample, R"({"pretty":true})").size());
}

TEST(WasmApi, MalformedOptionsFallBackToDefaultsRatherThanFailing) {
    // Options are a convenience. Failing an entire analysis because a caller sent
    // `{pretty: tru}` would be a poor trade.
    for (const char* options : {"not json", "{", "[]", "null", "{\"pretty\": \"yes\"}",
                               "{\"unknownFutureOption\": 42}"}) {
        JsonValuePtr doc = parse(analyze(kWorkedExample, options));
        ASSERT_NE(doc, nullptr) << options;
        EXPECT_EQ(doc->boolMember("success"), true) << "options: " << options;
    }
}

TEST(WasmApi, AnUnknownOptionIsIgnoredSoNewerCallersStillWork) {
    // Forward compatibility: a frontend built against a later engine can pass an option
    // this one does not know, and the analysis still runs.
    JsonValuePtr doc = parse(analyze(
        kWorkedExample, R"({"includeTokens":true,"somethingFromTheFuture":true})"));
    ASSERT_NE(doc, nullptr);
    EXPECT_EQ(doc->boolMember("success"), true);
    EXPECT_NE(doc->member("tokens"), nullptr) << "the known option still took effect";
}

// ------------------------------------------------------- errors, not throws ----

TEST(WasmApi, AParseErrorIsAStructuredResultNotAnException) {
    JsonValuePtr doc = parse(analyze("SELECT FROM users"));
    ASSERT_NE(doc, nullptr);
    EXPECT_EQ(doc->boolMember("success"), false);

    const JsonValue* error = doc->member("error");
    ASSERT_NE(error, nullptr);
    EXPECT_EQ(error->stringMember("type"), "ParseError");
    EXPECT_TRUE(error->stringMember("message").has_value());
    EXPECT_FALSE(error->stringMember("message")->empty());
    // A position, so an editor can underline the problem.
    EXPECT_TRUE(error->numberMember("line").has_value());
    EXPECT_TRUE(error->numberMember("column").has_value());
}

TEST(WasmApi, EveryErrorCategoryIsReachableAndCorrectlyLabelled) {
    struct Case {
        const char* sql;
        const char* expectedType;
    };
    const Case cases[] = {
        {"SELECT FROM users", "ParseError"},
        {"SELECT !!! FROM users", "ParseError"},
        {"SELECT nosuchcolumn FROM users", "SemanticError"},
        {"SELECT name FROM nosuchtable", "SemanticError"},
        {"DROP TABLE users", "UnsupportedQuery"},
        {"DELETE FROM orders", "UnsupportedQuery"},
        {"SELECT 1; DROP TABLE users", "UnsupportedQuery"},
    };
    for (const Case& c : cases) {
        JsonValuePtr doc = parse(analyze(c.sql));
        ASSERT_NE(doc, nullptr) << c.sql;
        EXPECT_EQ(doc->boolMember("success"), false) << c.sql;
        const JsonValue* error = doc->member("error");
        ASSERT_NE(error, nullptr) << c.sql;
        EXPECT_EQ(error->stringMember("type"), c.expectedType) << c.sql;
    }
}

TEST(WasmApi, TheErrorTypeSetIsClosedSoTypeScriptCanSwitchExhaustively) {
    // The contract declares a union of literals. If the engine emitted a category the
    // union does not list, a TypeScript `switch` would silently fall through.
    const std::set<std::string> declared = {
        "None", "ParseError", "SemanticError", "UnsupportedQuery",
        "OptimizationError", "DatabaseError", "InternalError",
    };
    for (const char* sql : {"SELECT FROM users", "SELECT nosuch FROM users",
                            "DROP TABLE users", "", "SELECT $$unterminated",
                            "SELECT * FROM users UNION SELECT * FROM orders"}) {
        JsonValuePtr doc = parse(analyze(sql));
        ASSERT_NE(doc, nullptr) << sql;
        if (doc->boolMember("success") == true) continue;
        const JsonValue* error = doc->member("error");
        ASSERT_NE(error, nullptr) << sql;
        const std::string type = error->stringMember("type").value_or("");
        EXPECT_TRUE(declared.count(type) == 1) << "undeclared error type '" << type
                                               << "' for: " << sql;
    }
}

TEST(WasmApi, AllDiagnosticsAreReportedNotJustTheFirst) {
    JsonValuePtr doc = parse(analyze("SELECT nosuchcolumn FROM users"));
    ASSERT_NE(doc, nullptr);
    const JsonValue* diagnostics = doc->member("diagnostics");
    ASSERT_NE(diagnostics, nullptr);
    ASSERT_TRUE(diagnostics->isArray());
    ASSERT_GE(diagnostics->arrayItems.size(), 1u);

    const JsonValue& first = *diagnostics->arrayItems[0];
    EXPECT_TRUE(first.stringMember("stage").has_value());
    EXPECT_TRUE(first.stringMember("message").has_value());
    // The rendered form with a caret, so a plain-text consumer need not lay it out.
    const std::string rendered = first.stringMember("rendered").value_or("");
    EXPECT_NE(rendered.find('^'), std::string::npos) << rendered;
}

TEST(WasmApi, RawDatabaseOrCppMessagesNeverReachTheBoundary) {
    // A server or runtime message can name schemas, columns and file paths. The boundary
    // must publish only our own text.
    for (const char* sql : {"SELECT FROM users", "DROP TABLE users",
                            "SELECT nosuch FROM users", ""}) {
        const std::string json = analyze(sql);
        EXPECT_EQ(json.find("terminate called"), std::string::npos) << sql;
        EXPECT_EQ(json.find("std::bad"), std::string::npos) << sql;
        EXPECT_EQ(json.find("Assertion"), std::string::npos) << sql;
        EXPECT_EQ(json.find("/home/"), std::string::npos) << "a build path leaked: " << sql;
        EXPECT_EQ(json.find(".cpp"), std::string::npos) << "a source file leaked: " << sql;
    }
}

TEST(WasmApi, NullAndEmptyInputAreHandled) {
    // A null pointer must not be dereferenced, and must still produce a JSON answer.
    const char* raw = qpe_analyze_query(nullptr, nullptr);
    ASSERT_NE(raw, nullptr);
    const std::string json(raw);
    qpe_free(raw);
    JsonValuePtr doc = parse(json);
    ASSERT_NE(doc, nullptr);
    EXPECT_EQ(doc->boolMember("success"), false);

    JsonValuePtr emptyDoc = parse(analyze(""));
    ASSERT_NE(emptyDoc, nullptr);
    EXPECT_EQ(emptyDoc->boolMember("success"), false);
}

TEST(WasmApi, FreeingNullIsSafe) {
    // Callers do this, so it must be defined behaviour rather than a crash.
    qpe_free(nullptr);
}

// -------------------------------------------------- the analysis is honest ----

TEST(WasmApi, TheCostSummaryDeclaresItsStatisticsSource) {
    // Without supplied statistics the engine plans against the fixture. A frontend that
    // showed those costs as describing the user's database would be actively misleading.
    JsonValuePtr doc = parse(analyze(kWorkedExample));
    ASSERT_NE(doc, nullptr);
    const JsonValue* summary = doc->member("costSummary");
    ASSERT_NE(summary, nullptr);

    EXPECT_EQ(summary->boolMember("usingSampleStatistics"), true);
    EXPECT_TRUE(summary->stringMember("statisticsSource").has_value());
    EXPECT_TRUE(summary->boolMember("anyDefaultedEstimate").has_value());
    EXPECT_TRUE(summary->stringMember("confidence").has_value());

    // And the units caveat travels with the numbers.
    const std::string units = summary->stringMember("costUnits").value_or("");
    EXPECT_NE(units.find("cost units"), std::string::npos) << units;
    EXPECT_NE(units.find("not comparable"), std::string::npos) << units;
    // The caveat must DENY that these are milliseconds. An earlier version of this test
    // asserted the word was absent, which failed against the correct string ("Not
    // milliseconds, not I/O operations") — the assertion was wrong, not the engine.
    EXPECT_NE(units.find("Not milliseconds"), std::string::npos)
        << "the caveat must say explicitly that these are not milliseconds: " << units;
}

TEST(WasmApi, WarningsSayWhenTheGroundIsUncertain) {
    JsonValuePtr doc = parse(analyze(kWorkedExample));
    ASSERT_NE(doc, nullptr);
    const JsonValue* warnings = doc->member("warnings");
    ASSERT_NE(warnings, nullptr);
    ASSERT_TRUE(warnings->isArray());

    bool mentionsFixture = false;
    for (const auto& w : warnings->arrayItems) {
        if (w->isString() && w->stringValue.find("sample statistics") != std::string::npos) {
            mentionsFixture = true;
        }
    }
    EXPECT_TRUE(mentionsFixture)
        << "the response must warn that the fixture statistics were used";
}

TEST(WasmApi, StatementKindAndExecutionFlagAreReported) {
    JsonValuePtr plain = parse(analyze("SELECT name FROM users"));
    ASSERT_NE(plain, nullptr);
    EXPECT_EQ(plain->stringMember("statementKind"), "SELECT");
    EXPECT_EQ(plain->boolMember("executesQuery"), false);

    // An editor needs to know BEFORE running that this one would execute.
    JsonValuePtr analyzed = parse(analyze("EXPLAIN ANALYZE SELECT name FROM users"));
    ASSERT_NE(analyzed, nullptr);
    EXPECT_EQ(analyzed->stringMember("statementKind"), "EXPLAIN");
    EXPECT_EQ(analyzed->boolMember("executesQuery"), true);
}

TEST(WasmApi, AnalysisNeverExecutesAnythingAndNeedsNoDatabase) {
    // The whole point of separating analysis from execution (§17): this call reaches no
    // network and no database, so it works with nothing running.
    JsonValuePtr doc = parse(analyze(kWorkedExample));
    ASSERT_NE(doc, nullptr);
    EXPECT_EQ(doc->boolMember("success"), true);
    // No actual measurements can exist, because nothing ran.
    const JsonValue* physical = doc->member("physicalPlan");
    ASSERT_NE(physical, nullptr);
    const std::string json = analyze(kWorkedExample);
    EXPECT_EQ(json.find("actualRows\":1"), std::string::npos)
        << "analysis must not report measured rows";
}

// ------------------------------------------------------------ policy check ----

TEST(WasmApi, PolicyCheckReportsTheVerdictAndSaysItIsAdvisory) {
    JsonValuePtr doc = parse(checkPolicy("DELETE FROM users"));
    ASSERT_NE(doc, nullptr);
    EXPECT_EQ(doc->boolMember("allowed"), false);
    EXPECT_EQ(doc->stringMember("kind"), "data modification");
    EXPECT_FALSE(doc->stringMember("message")->empty());
    EXPECT_FALSE(doc->stringMember("rule")->empty());

    // Crucially: it must not present itself as the security control.
    const std::string advisory = doc->stringMember("advisoryOnly").value_or("");
    EXPECT_NE(advisory.find("server-side"), std::string::npos) << advisory;
}

TEST(WasmApi, PolicyCheckFlagsExplainAnalyzeAsExecuting) {
    JsonValuePtr doc = parse(checkPolicy("EXPLAIN ANALYZE SELECT 1"));
    ASSERT_NE(doc, nullptr);
    EXPECT_EQ(doc->boolMember("allowed"), true);
    EXPECT_EQ(doc->boolMember("executesQuery"), true);
}

TEST(WasmApi, PolicyCheckAllowsAPlainSelect) {
    JsonValuePtr doc = parse(checkPolicy("SELECT name FROM users WHERE age > 20"));
    ASSERT_NE(doc, nullptr);
    EXPECT_EQ(doc->boolMember("allowed"), true);
    EXPECT_EQ(doc->boolMember("executesQuery"), false);
}

// --------------------------------------------------------------- statelessness --

TEST(WasmApi, RepeatedCallsAreIndependentAndIdentical) {
    // The module holds NO state between calls, which is what makes it safe to share, to
    // call from several workers, and to never need disposing. Identical input must give
    // byte-identical output however many calls came before.
    const std::string first = analyze(kWorkedExample);
    for (int i = 0; i < 50; ++i) {
        // Interleave different queries, so a leaked cache would show up.
        analyze("SELECT name FROM users WHERE age > " + std::to_string(i));
        analyze("DROP TABLE users");
        EXPECT_EQ(analyze(kWorkedExample), first) << "diverged on iteration " << i;
    }
}

TEST(WasmApi, ADeeplyNestedPredicateDoesNotOverflowTheStack) {
    // The parser and plan walkers are recursive, and this string comes from a user.
    std::string sql = "SELECT u.name FROM users u WHERE u.age > 0";
    for (int i = 1; i < 200; ++i) sql += " AND u.age > " + std::to_string(i);

    const std::string json = analyze(sql);
    EXPECT_FALSE(json.empty());

    // The response must also be READABLE. A 200-conjunct predicate serializes as a
    // 200-level left/right chain, and the JSON parser's depth cap used to be 64 — so the
    // engine emitted a document its own parser refused to read. Round-tripping here is
    // what catches that asymmetry, which no test of the engine alone would have found.
    JsonValuePtr doc = parse(json);
    ASSERT_NE(doc, nullptr) << "the engine produced JSON it cannot itself re-read";
    EXPECT_EQ(doc->boolMember("success"), true);
}

TEST(WasmApi, TheJsonParserAcceptsNestingAsDeepAsTheEngineCanProduce) {
    // Stated as its own property, because the two limits have to stay in step: the
    // parser's cap must exceed the nesting a legitimate query can generate, or the
    // engine's output becomes unreadable by anything that uses this parser.
    for (int conjuncts : {10, 50, 150, 240}) {
        std::string sql = "SELECT u.name FROM users u WHERE u.age > 0";
        for (int i = 1; i < conjuncts; ++i) sql += " AND u.age > " + std::to_string(i);

        const std::string json = analyze(sql);
        JsonValuePtr      doc  = parse(json);
        ASSERT_NE(doc, nullptr) << conjuncts << " conjuncts produced unreadable JSON";
        EXPECT_EQ(doc->boolMember("success"), true) << conjuncts << " conjuncts";
    }
}

TEST(WasmApi, NonAsciiTextSurvivesTheRoundTrip) {
    const std::string sql = "SELECT u.name FROM users u WHERE u.city = 'Z\xc3\xbcrich'";
    const std::string json = analyze(sql);
    JsonValuePtr      doc  = parse(json);
    ASSERT_NE(doc, nullptr);
    EXPECT_EQ(doc->boolMember("success"), true);
    EXPECT_EQ(doc->stringMember("sql"), sql) << "UTF-8 must survive serialization";
}

TEST(WasmApi, AVeryLongQueryIsHandled) {
    std::string sql = "SELECT u.name FROM users u WHERE u.city IN (";
    // Our subset has no IN, so this will fail to parse — the point is that it fails
    // cleanly rather than exhausting memory or truncating.
    for (int i = 0; i < 2000; ++i) sql += (i ? ", " : "") + std::string("'city_x'");
    sql += ")";
    JsonValuePtr doc = parse(analyze(sql));
    ASSERT_NE(doc, nullptr);
    EXPECT_TRUE(doc->boolMember("success").has_value());
}
