// Parser error quality.
//
// The milestone requires errors that say what was expected, what was found, and
// where. These tests assert on all three — a test that only checks "parsing
// failed" would pass even if the message were "Invalid SQL", which is exactly
// what the spec forbids.

#include <gtest/gtest.h>

#include <set>
#include <utility>

#include "test_helpers.hpp"

using namespace qpe;
using namespace qpe::test;

namespace {
bool contains(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}
}  // namespace

TEST(ParseError, SelectWithoutExpression) {
    // The canonical example from the milestone spec.
    const std::string sql = "SELECT FROM users;";
    auto r = parse(sql);
    ASSERT_FALSE(r.ok());
    ASSERT_FALSE(r.errors.empty());

    const auto& e = r.errors[0];
    EXPECT_TRUE(contains(e.message, "Expected an expression"));
    EXPECT_TRUE(contains(e.message, "FROM"));
    EXPECT_EQ(e.location.line, 1u);
    EXPECT_EQ(e.location.column, 8u);   // the FROM token
    EXPECT_EQ(e.expected, "an expression");
    EXPECT_TRUE(contains(e.found, "FROM"));
    EXPECT_FALSE(e.hint.empty());       // we offer the "use '*'" hint

    // And the rendered form carries a caret at the right column.
    const std::string rendered = e.format(sql);
    EXPECT_TRUE(contains(rendered, "line 1, column 8"));
    EXPECT_TRUE(contains(rendered, "^"));
}

TEST(ParseError, MissingFromKeyword) {
    // `SELECT name users;` — `users` is consumed as an alias, then FROM is missing.
    const std::string sql = "SELECT name users;";
    auto r = parse(sql);
    ASSERT_FALSE(r.ok());
    EXPECT_TRUE(contains(r.errors[0].message, "Expected FROM"));
    EXPECT_TRUE(contains(r.errors[0].message, "';'"));
}

TEST(ParseError, TrailingDotWithoutColumn) {
    // From the architecture's Milestone 2 acceptance criteria.
    const std::string sql = "SELECT u. FROM users u";
    auto r = parse(sql);
    ASSERT_FALSE(r.ok());
    EXPECT_TRUE(contains(r.errors[0].message, "column name after '.'"));
    EXPECT_EQ(r.errors[0].location.line, 1u);
    EXPECT_EQ(r.errors[0].location.column, 11u);  // the FROM token
}

TEST(ParseError, UnclosedParenthesis) {
    auto r = parse("SELECT a FROM t WHERE (a = 1");
    ASSERT_FALSE(r.ok());
    EXPECT_TRUE(contains(r.errors[0].message, "')'"));
}

TEST(ParseError, MissingJoinCondition) {
    auto r = parse("SELECT a FROM t JOIN s");
    ASSERT_FALSE(r.ok());
    EXPECT_TRUE(contains(r.errors[0].message, "Expected ON"));
}

TEST(ParseError, GroupWithoutBy) {
    auto r = parse("SELECT a FROM t GROUP a");
    ASSERT_FALSE(r.ok());
    EXPECT_TRUE(contains(r.errors[0].message, "Expected BY"));
}

TEST(ParseError, OrderWithoutBy) {
    auto r = parse("SELECT a FROM t ORDER a");
    ASSERT_FALSE(r.ok());
    EXPECT_TRUE(contains(r.errors[0].message, "Expected BY"));
}

TEST(ParseError, LimitWithoutInteger) {
    auto r = parse("SELECT a FROM t LIMIT abc");
    ASSERT_FALSE(r.ok());
    EXPECT_TRUE(contains(r.errors[0].message, "integer"));
}

TEST(ParseError, ReservedKeywordAsTableNameGivesHint) {
    auto r = parse("SELECT a FROM order");
    ASSERT_FALSE(r.ok());
    // We tell the user the word is reserved and how to escape it.
    EXPECT_TRUE(contains(r.errors[0].hint, "reserved keyword"));
    EXPECT_TRUE(contains(r.errors[0].hint, "\"order\""));
}

TEST(ParseError, EmptyQuery) {
    auto r = parse("");
    ASSERT_FALSE(r.ok());
    EXPECT_TRUE(contains(r.errors[0].message, "Empty query"));
}

TEST(ParseError, MissingSelectKeyword) {
    auto r = parse("name FROM users");
    ASSERT_FALSE(r.ok());
    EXPECT_TRUE(contains(r.errors[0].message, "Expected SELECT"));
}

TEST(ParseError, TrailingTokensAfterStatement) {
    auto r = parse("SELECT a FROM t; garbage");
    ASSERT_FALSE(r.ok());
    EXPECT_TRUE(contains(r.errors[0].message, "after end of statement"));
}

TEST(ParseError, StarMixedWithColumns) {
    auto r = parse("SELECT *, name FROM t");
    ASSERT_FALSE(r.ok());
    EXPECT_TRUE(contains(r.errors[0].message, "Cannot mix"));
}

TEST(ParseError, UnterminatedStringSurfacesLexerError) {
    // A lexer error must reach the caller, not be silently swallowed.
    auto r = parse("SELECT a FROM t WHERE name = 'unterminated");
    ASSERT_FALSE(r.ok());
    bool sawLexError = false;
    for (const auto& e : r.errors) {
        if (e.stage == DiagnosticStage::Lexer) sawLexError = true;
    }
    EXPECT_TRUE(sawLexError);
}

TEST(ParseError, ErrorLocationOnSecondLine) {
    const std::string sql = "SELECT name\nFROM";
    auto r = parse(sql);
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.errors[0].location.line, 2u);
}

TEST(ParseError, PanicModeSuppressesCascade) {
    // Panic mode's job is to stop ONE mistake from producing a pile of
    // duplicate errors at the same place. It is not to cap the total count:
    // `SELECT FROM WHERE GROUP` really does contain four separate mistakes,
    // one per clause, and reporting all four is the desired behavior.
    //
    // So assert the property that actually matters: no two errors at the same
    // source location, and a bounded total.
    auto r = parse("SELECT FROM WHERE GROUP");
    ASSERT_FALSE(r.ok());

    std::set<std::pair<uint32_t, uint32_t>> seen;
    for (const auto& e : r.errors) {
        const auto pos = std::make_pair(e.location.line, e.location.column);
        EXPECT_TRUE(seen.insert(pos).second)
            << "duplicate error at " << pos.first << ":" << pos.second;
    }
    // One error per malformed clause; anything much larger means cascading.
    EXPECT_LE(r.errors.size(), 6u);
}

TEST(ParseError, OneMistakeYieldsOneError) {
    // The direct panic-mode check: a single bad token must not produce
    // several errors pointing at the same spot.
    auto r = parse("SELECT FROM users");
    ASSERT_FALSE(r.ok());
    EXPECT_EQ(r.errors.size(), 1u);
}

TEST(ParseError, RenderedMessageIsNotJustInvalidSql) {
    // Guard against regressing to a useless message.
    const std::string sql = "SELECT FROM users;";
    auto r = parse(sql);
    ASSERT_FALSE(r.ok());
    const std::string rendered = r.errors[0].format(sql);
    EXPECT_FALSE(contains(rendered, "Invalid SQL"));
    EXPECT_GT(rendered.size(), 40u);
    EXPECT_TRUE(contains(rendered, "Parse error at line"));
}

TEST(ParseError, CaretAlignsUnderOffendingToken) {
    const std::string sql = "SELECT FROM users;";
    auto r = parse(sql);
    ASSERT_FALSE(r.ok());
    const std::string rendered = r.errors[0].format(sql);

    // Find the caret line and check the first '^' sits under column 8.
    const size_t caretLine = rendered.find("  ^");
    ASSERT_NE(caretLine, std::string::npos);
    const size_t lineStart = rendered.rfind('\n', caretLine - 1);
    const size_t caretPos  = rendered.find('^', caretLine);
    // 2-space gutter + (column-1) spaces => caret at index 2 + 7 = 9 within the line
    EXPECT_EQ(caretPos - lineStart - 1, 9u);
}

// ------------------------------------- pathological input (Milestone 9 findings) ---
//
// Two defects found by probing malformed and oversized input rather than by review.
// Both matter more in the browser than at a terminal: the parser runs there as
// WebAssembly, where a stack overflow is a trap that kills the module and costs the
// user their query, and a hundred-kilobyte error message is a hundred kilobytes of
// JSON for the interface to render.

TEST(ParseError, DeeplyNestedParenthesesAreAnErrorRatherThanACrash) {
    // 50,000 nested parentheses SEGFAULTED the parser before Milestone 9: the
    // expression grammar recursed once per level with nothing bounding it, so the
    // depth was limited only by the C stack. The risk was noted in Milestone 5 and
    // left unaddressed; this is the regression test for the fix.
    const size_t depth = 50000;
    std::string  sql   = "SELECT name FROM users WHERE ";
    sql.append(depth, '(');
    sql += "age > 1";
    sql.append(depth, ')');

    auto r = parse(sql);
    ASSERT_FALSE(r.ok()) << "this must fail, but as an error rather than a signal";
    ASSERT_FALSE(r.errors.empty());
    EXPECT_TRUE(contains(r.errors[0].message, "too deep"));
    // And it says what to do about it, like every other diagnostic here.
    EXPECT_FALSE(r.errors[0].hint.empty());
}

TEST(ParseError, NestingJustBelowTheLimitStillParses) {
    // The guard must not be so eager that it rejects legitimate input. 200 levels is
    // far beyond any hand-written query and comfortably under the 256 limit.
    std::string sql = "SELECT name FROM users WHERE ";
    sql.append(200, '(');
    sql += "age > 1";
    sql.append(200, ')');

    auto r = parse(sql);
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
}

TEST(ParseError, ALongConjunctionIsNotTreatedAsDeepNesting) {
    // `a AND b AND c AND ...` is 200 conjuncts, and the Pratt loop absorbs them
    // iteratively rather than recursively — so this must parse. A depth guard placed
    // in the wrong function would reject it, which would be a real regression: a
    // generated WHERE clause looks exactly like this.
    std::string sql = "SELECT name FROM users WHERE age > 0";
    for (int i = 1; i < 200; ++i) sql += " AND age > " + std::to_string(i);

    auto r = parse(sql);
    EXPECT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
}

TEST(ParseError, AVeryLongSourceLineIsCroppedAroundTheCaret) {
    // The caret line is only useful if a human can see the caret. Before this, an
    // error on a 100,000-character line printed all 100,000 characters — burying the
    // message and, in the browser, shipping every byte through the JSON boundary.
    std::string sql = "SELECT name FROM users WHERE city = '";
    sql.append(5000, 'x');
    sql += "' AND";  // trailing AND: an error at the very end of a very long line

    auto r = parse(sql);
    ASSERT_FALSE(r.ok());
    ASSERT_FALSE(r.errors.empty());

    const std::string rendered = r.errors[0].format(sql);
    EXPECT_LT(rendered.size(), 1000u)
        << "a diagnostic for a 5,000-character line should not be kilobytes long";
    EXPECT_TRUE(contains(rendered, "...")) << "the crop should be marked, not silent";
    EXPECT_TRUE(contains(rendered, "^"));
}

TEST(ParseError, AShortLineIsNotCropped) {
    // The crop must not fire on ordinary input: the whole line is the context, and
    // the existing caret-alignment test above depends on it staying that way.
    const std::string sql = "SELECT FROM users";
    auto              r   = parse(sql);
    ASSERT_FALSE(r.ok());
    const std::string rendered = r.errors[0].format(sql);
    EXPECT_TRUE(contains(rendered, "SELECT FROM users"));
    EXPECT_FALSE(contains(rendered, "..."));
}
