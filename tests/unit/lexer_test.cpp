#include "sql/lexer.hpp"

#include <gtest/gtest.h>

#include "test_helpers.hpp"

using namespace qpe;
using namespace qpe::test;

// ----------------------------------------------------------------- keywords --

TEST(Lexer, RecognizesAllKeywords) {
    const std::vector<std::pair<std::string, Keyword>> cases = {
        {"SELECT", Keyword::Select}, {"FROM", Keyword::From},
        {"WHERE", Keyword::Where},   {"JOIN", Keyword::Join},
        {"INNER", Keyword::Inner},   {"ON", Keyword::On},
        {"AS", Keyword::As},         {"GROUP", Keyword::Group},
        {"BY", Keyword::By},         {"ORDER", Keyword::Order},
        {"LIMIT", Keyword::Limit},   {"ASC", Keyword::Asc},
        {"DESC", Keyword::Desc},     {"AND", Keyword::And},
        {"OR", Keyword::Or},         {"NOT", Keyword::Not},
        {"TRUE", Keyword::True},     {"FALSE", Keyword::False},
        {"NULL", Keyword::Null},
    };
    for (const auto& [text, kw] : cases) {
        auto ts = lexNoEnd(text);
        ASSERT_EQ(ts.size(), 1u) << text;
        EXPECT_EQ(ts[0].kind, TokenKind::Keyword) << text;
        EXPECT_EQ(ts[0].keyword, kw) << text;
    }
}

TEST(Lexer, KeywordsAreCaseInsensitive) {
    for (const std::string s : {"select", "SeLeCt", "SELECT"}) {
        auto ts = lexNoEnd(s);
        ASSERT_EQ(ts.size(), 1u);
        EXPECT_EQ(ts[0].keyword, Keyword::Select) << s;
    }
}

TEST(Lexer, PreservesOriginalKeywordSpelling) {
    // The binder may want the text as written; we keep it.
    auto ts = lexNoEnd("sElEcT");
    ASSERT_EQ(ts.size(), 1u);
    EXPECT_EQ(ts[0].text, "sElEcT");
}

// -------------------------------------------------------------- identifiers --

TEST(Lexer, Identifiers) {
    auto ts = lexNoEnd("users user_id _private a1 u");
    ASSERT_EQ(ts.size(), 5u);
    for (const auto& t : ts) EXPECT_EQ(t.kind, TokenKind::Identifier);
    EXPECT_EQ(ts[0].text, "users");
    EXPECT_EQ(ts[1].text, "user_id");
    EXPECT_EQ(ts[2].text, "_private");
    EXPECT_EQ(ts[3].text, "a1");
    EXPECT_EQ(ts[4].text, "u");
}

TEST(Lexer, QuotedIdentifierIsNeverAKeyword) {
    // "select" in double quotes is a column named select, not the keyword.
    auto ts = lexNoEnd("\"select\"");
    ASSERT_EQ(ts.size(), 1u);
    EXPECT_EQ(ts[0].kind, TokenKind::Identifier);
    EXPECT_EQ(ts[0].keyword, Keyword::None);
    EXPECT_EQ(ts[0].text, "select");
}

TEST(Lexer, QuotedIdentifierEscapedQuote) {
    auto ts = lexNoEnd("\"we\"\"ird\"");
    ASSERT_EQ(ts.size(), 1u);
    EXPECT_EQ(ts[0].text, "we\"ird");
}

// ------------------------------------------------------------------ numbers --

TEST(Lexer, Integers) {
    auto ts = lexNoEnd("0 42 1000000");
    ASSERT_EQ(ts.size(), 3u);
    for (const auto& t : ts) EXPECT_EQ(t.kind, TokenKind::Integer);
    EXPECT_EQ(ts[1].text, "42");
}

TEST(Lexer, Floats) {
    auto ts = lexNoEnd("42.5 0.1 1. .5 1e5 1.5E-3 2e+4");
    ASSERT_EQ(ts.size(), 7u);
    for (const auto& t : ts) EXPECT_EQ(t.kind, TokenKind::Float) << t.text;
    EXPECT_EQ(ts[0].text, "42.5");
    EXPECT_EQ(ts[3].text, ".5");
    EXPECT_EQ(ts[4].text, "1e5");
    EXPECT_EQ(ts[5].text, "1.5E-3");
}

TEST(Lexer, DotAfterIdentifierIsSeparatorNotFloat) {
    // This is the subtle one: `u.id` must be three tokens, not a float.
    auto ts = lexNoEnd("u.id");
    ASSERT_EQ(ts.size(), 3u);
    EXPECT_EQ(ts[0].kind, TokenKind::Identifier);
    EXPECT_TRUE(ts[1].isSymbol(Symbol::Dot));
    EXPECT_EQ(ts[2].kind, TokenKind::Identifier);
}

TEST(Lexer, NumberFollowedByLettersIsAnError) {
    Lexer l("123abc");
    auto ts = l.tokenize();
    EXPECT_TRUE(l.hasErrors());
    EXPECT_EQ(ts[0].kind, TokenKind::Invalid);
}

TEST(Lexer, ExponentRollbackWhenNotAnExponent) {
    // `1east` — the 'e' is not an exponent, so the number ends at 1 and the
    // scanner must roll back rather than consuming the 'e'. Our lexer then
    // flags `1east` as a malformed number, which is the right call.
    Lexer l("1east");
    auto ts = l.tokenize();
    EXPECT_TRUE(l.hasErrors());
}

// ------------------------------------------------------------------ strings --

TEST(Lexer, StringLiteral) {
    auto ts = lexNoEnd("'hello'");
    ASSERT_EQ(ts.size(), 1u);
    EXPECT_EQ(ts[0].kind, TokenKind::String);
    EXPECT_EQ(ts[0].text, "hello");  // decoded, quotes stripped
}

TEST(Lexer, StringWithEscapedQuote) {
    auto ts = lexNoEnd("'it''s'");
    ASSERT_EQ(ts.size(), 1u);
    EXPECT_EQ(ts[0].text, "it's");
}

TEST(Lexer, EmptyString) {
    auto ts = lexNoEnd("''");
    ASSERT_EQ(ts.size(), 1u);
    EXPECT_EQ(ts[0].kind, TokenKind::String);
    EXPECT_EQ(ts[0].text, "");
}

TEST(Lexer, UnterminatedStringReportsError) {
    Lexer l("'oops");
    auto ts = l.tokenize();
    EXPECT_TRUE(l.hasErrors());
    EXPECT_EQ(ts[0].kind, TokenKind::Invalid);
    EXPECT_NE(l.errors()[0].message.find("Unterminated"), std::string::npos);
}

// ---------------------------------------------------------------- operators --

TEST(Lexer, AllOperators) {
    const std::vector<std::pair<std::string, Symbol>> cases = {
        {"=",  Symbol::Equal},    {"!=", Symbol::NotEqual},
        {"<>", Symbol::NotEqual}, {"<",  Symbol::Less},
        {">",  Symbol::Greater},  {"<=", Symbol::LessEqual},
        {">=", Symbol::GreaterEqual}, {"+", Symbol::Plus},
        {"-",  Symbol::Minus},    {"*",  Symbol::Star},
        {"/",  Symbol::Slash},    {"%",  Symbol::Percent},
    };
    for (const auto& [text, sym] : cases) {
        auto ts = lexNoEnd(text);
        ASSERT_EQ(ts.size(), 1u) << text;
        EXPECT_EQ(ts[0].kind, TokenKind::Operator) << text;
        EXPECT_EQ(ts[0].symbol, sym) << text;
    }
}

TEST(Lexer, MaximalMunchForTwoCharOperators) {
    // `<=` must lex as one token, not `<` then `=`.
    auto ts = lexNoEnd("a<=b");
    ASSERT_EQ(ts.size(), 3u);
    EXPECT_EQ(ts[1].symbol, Symbol::LessEqual);
}

TEST(Lexer, Punctuation) {
    auto ts = lexNoEnd("(),.;");
    ASSERT_EQ(ts.size(), 5u);
    EXPECT_EQ(ts[0].symbol, Symbol::LeftParen);
    EXPECT_EQ(ts[1].symbol, Symbol::RightParen);
    EXPECT_EQ(ts[2].symbol, Symbol::Comma);
    EXPECT_EQ(ts[3].symbol, Symbol::Dot);
    EXPECT_EQ(ts[4].symbol, Symbol::Semicolon);
}

TEST(Lexer, BangWithoutEqualsIsAnError) {
    Lexer l("a ! b");
    l.tokenize();
    EXPECT_TRUE(l.hasErrors());
    EXPECT_NE(l.errors()[0].hint.find("!="), std::string::npos);
}

// ------------------------------------------------------ comments/whitespace --

TEST(Lexer, LineCommentIsSkipped) {
    auto ts = lexNoEnd("SELECT -- this is ignored\n1");
    ASSERT_EQ(ts.size(), 2u);
    EXPECT_EQ(ts[0].keyword, Keyword::Select);
    EXPECT_EQ(ts[1].kind, TokenKind::Integer);
}

TEST(Lexer, BlockCommentIsSkipped) {
    auto ts = lexNoEnd("SELECT /* ignored\n spanning lines */ 1");
    ASSERT_EQ(ts.size(), 2u);
    EXPECT_EQ(ts[1].kind, TokenKind::Integer);
}

TEST(Lexer, UnterminatedBlockCommentReportsError) {
    Lexer l("SELECT /* never closed");
    l.tokenize();
    EXPECT_TRUE(l.hasErrors());
}

TEST(Lexer, MinusMinusIsACommentNotTwoOperators) {
    auto ts = lexNoEnd("1 --2");
    ASSERT_EQ(ts.size(), 1u);
}

TEST(Lexer, WhitespaceVariants) {
    auto ts = lexNoEnd("SELECT\t1\r\n,\t2");
    ASSERT_EQ(ts.size(), 4u);
}

// ------------------------------------------------------------ source spans --

TEST(Lexer, TracksLineAndColumn) {
    auto ts = lexNoEnd("SELECT\n  name\nFROM users");
    ASSERT_GE(ts.size(), 4u);
    EXPECT_EQ(ts[0].location.line, 1u);
    EXPECT_EQ(ts[0].location.column, 1u);
    EXPECT_EQ(ts[1].location.line, 2u);   // name
    EXPECT_EQ(ts[1].location.column, 3u);
    EXPECT_EQ(ts[2].location.line, 3u);   // FROM
    EXPECT_EQ(ts[2].location.column, 1u);
}

TEST(Lexer, TokenLengthSpansTheToken) {
    auto ts = lexNoEnd("SELECT");
    EXPECT_EQ(ts[0].location.length, 6u);
    EXPECT_EQ(ts[0].location.offset, 0u);
}

TEST(Lexer, ColumnsMatchArchitectureTrace) {
    // The architecture document's Stage 1 trace asserts these exact positions.
    auto ts = lexNoEnd("SELECT u.name, o.amount");
    EXPECT_EQ(ts[1].location.column, 8u);   // u
    EXPECT_EQ(ts[2].location.column, 9u);   // .
    EXPECT_EQ(ts[3].location.column, 10u);  // name
}

TEST(Lexer, EmptyInputYieldsOnlyEndOfInput) {
    Lexer l("");
    auto ts = l.tokenize();
    ASSERT_EQ(ts.size(), 1u);
    EXPECT_TRUE(ts[0].isEnd());
    EXPECT_FALSE(l.hasErrors());
}

TEST(Lexer, OnlyWhitespaceYieldsOnlyEndOfInput) {
    Lexer l("   \n\t  ");
    auto ts = l.tokenize();
    ASSERT_EQ(ts.size(), 1u);
    EXPECT_TRUE(ts[0].isEnd());
}

TEST(Lexer, InvalidCharacterReportsErrorAndContinues) {
    // Lexing must not stop at the first bad character; we want all errors.
    Lexer l("SELECT # FROM @ users");
    l.tokenize();
    EXPECT_GE(l.errors().size(), 2u);
}
