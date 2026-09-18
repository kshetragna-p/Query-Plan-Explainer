// AST -> JSON serialization.
//
// These tests assert on the *contract*, not on internals: the shape the
// frontend will eventually consume. A change that breaks the contract should
// break a test here.

#include "json/serialize_ast.hpp"

#include <gtest/gtest.h>

#include "test_helpers.hpp"

using namespace qpe;
using namespace qpe::test;

namespace {
bool has(const std::string& doc, const std::string& fragment) {
    return doc.find(fragment) != std::string::npos;
}
}  // namespace

TEST(Serialize, MatchesDocumentedContractShape) {
    // The architecture document's Section 9 example for this exact query.
    auto r = parse("SELECT u.name FROM users u");
    ASSERT_TRUE(r.ok());
    const std::string doc = astToJson(*r.stmt, /*pretty=*/false);

    EXPECT_TRUE(has(doc, R"("type":"SelectStatement")"));
    EXPECT_TRUE(has(doc, R"("type":"ColumnRef")"));
    EXPECT_TRUE(has(doc, R"("table":"u")"));
    EXPECT_TRUE(has(doc, R"("column":"name")"));
    EXPECT_TRUE(has(doc, R"("type":"Table")"));
    EXPECT_TRUE(has(doc, R"("name":"users")"));
    EXPECT_TRUE(has(doc, R"("alias":"u")"));
}

TEST(Serialize, UnqualifiedColumnHasNullTable) {
    auto r = parse("SELECT name FROM users");
    ASSERT_TRUE(r.ok());
    const std::string doc = astToJson(*r.stmt, false);
    EXPECT_TRUE(has(doc, R"("table":null)"));
}

TEST(Serialize, BinaryExpressionNesting) {
    auto r = parse("SELECT a FROM t WHERE x > 100");
    ASSERT_TRUE(r.ok());
    const std::string doc = astToJson(*r.stmt, false);
    EXPECT_TRUE(has(doc, R"("type":"BinaryExpression")"));
    EXPECT_TRUE(has(doc, R"("operator":"Greater")"));
    EXPECT_TRUE(has(doc, R"("symbol":">")"));
    EXPECT_TRUE(has(doc, R"("left":)"));
    EXPECT_TRUE(has(doc, R"("right":)"));
    EXPECT_TRUE(has(doc, R"("value":100)"));
}

TEST(Serialize, LiteralTypesAreTagged) {
    auto r = parse("SELECT 1, 2.5, 'x', TRUE, NULL FROM t");
    ASSERT_TRUE(r.ok());
    const std::string doc = astToJson(*r.stmt, false);
    EXPECT_TRUE(has(doc, R"("literalType":"Integer")"));
    EXPECT_TRUE(has(doc, R"("literalType":"Float")"));
    EXPECT_TRUE(has(doc, R"("literalType":"String")"));
    EXPECT_TRUE(has(doc, R"("literalType":"Boolean")"));
    EXPECT_TRUE(has(doc, R"("literalType":"Null")"));
}

TEST(Serialize, JoinStructure) {
    auto r = parse("SELECT a FROM t JOIN s ON t.id = s.tid");
    ASSERT_TRUE(r.ok());
    const std::string doc = astToJson(*r.stmt, false);
    EXPECT_TRUE(has(doc, R"("joinType":"INNER")"));
    EXPECT_TRUE(has(doc, R"("on":)"));
}

TEST(Serialize, FunctionCallWithStar) {
    auto r = parse("SELECT COUNT(*) FROM t");
    ASSERT_TRUE(r.ok());
    const std::string doc = astToJson(*r.stmt, false);
    EXPECT_TRUE(has(doc, R"("type":"FunctionCall")"));
    EXPECT_TRUE(has(doc, R"("name":"COUNT")"));
    EXPECT_TRUE(has(doc, R"("starArgument":true)"));
}

TEST(Serialize, EveryNodeCarriesALocation) {
    // The frontend needs these to highlight source spans.
    auto r = parse("SELECT a FROM t WHERE b = 1");
    ASSERT_TRUE(r.ok());
    const std::string doc = astToJson(*r.stmt, false);
    EXPECT_TRUE(has(doc, R"("location":{"line":)"));
}

TEST(Serialize, OptionalClausesAreNullNotMissing) {
    // A stable shape matters: the frontend should not have to test for
    // key presence as well as null.
    auto r = parse("SELECT a FROM t");
    ASSERT_TRUE(r.ok());
    const std::string doc = astToJson(*r.stmt, false);
    EXPECT_TRUE(has(doc, R"("where":null)"));
    EXPECT_TRUE(has(doc, R"("limit":null)"));
    EXPECT_TRUE(has(doc, R"("joins":[])"));
    EXPECT_TRUE(has(doc, R"("groupBy":[])"));
    EXPECT_TRUE(has(doc, R"("orderBy":[])"));
}

TEST(Serialize, StringValuesAreEscaped) {
    auto r = parse("SELECT a FROM t WHERE s = 'he said \"hi\"'");
    ASSERT_TRUE(r.ok());
    const std::string doc = astToJson(*r.stmt, false);
    EXPECT_TRUE(has(doc, R"(\"hi\")"));
}

TEST(Serialize, TokenStreamSerializes) {
    auto tokens = lex("SELECT 1");
    const std::string doc = tokensToJson(tokens, false);
    EXPECT_TRUE(has(doc, R"("kind":"Keyword")"));
    EXPECT_TRUE(has(doc, R"("keyword":"SELECT")"));
    EXPECT_TRUE(has(doc, R"("kind":"EndOfInput")"));
}

TEST(Serialize, OrderByDirectionIsRecorded) {
    auto r = parse("SELECT a FROM t ORDER BY a DESC");
    ASSERT_TRUE(r.ok());
    EXPECT_TRUE(has(astToJson(*r.stmt, false), R"("direction":"DESC")"));
}

TEST(Serialize, SelectAllFlag) {
    auto r = parse("SELECT * FROM t");
    ASSERT_TRUE(r.ok());
    const std::string doc = astToJson(*r.stmt, false);
    EXPECT_TRUE(has(doc, R"("selectAll":true)"));
    EXPECT_TRUE(has(doc, R"("select":[])"));
}
