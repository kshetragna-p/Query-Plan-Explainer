// Operator precedence and associativity.
//
// These tests assert on the canonical fully-parenthesized rendering of the
// expression tree. That is a structural assertion, not a string convenience:
// `expressionToSql` parenthesizes every binary node, so two different trees can
// never produce the same string.

#include <gtest/gtest.h>

#include "test_helpers.hpp"

using namespace qpe;
using namespace qpe::test;

namespace {
/// Parse a WHERE expression and return its canonical parenthesized form.
std::string whereForm(const std::string& expr) {
    auto r = parse("SELECT x FROM t WHERE " + expr);
    if (!r.ok()) return std::string("PARSE_ERROR: ") +
                        (r.errors.empty() ? "?" : r.errors[0].message);
    return sqlOf(*r.stmt->whereClause);
}
}  // namespace

// ------------------------------------------- the headline case from the spec --

TEST(Precedence, AndBindsTighterThanOr) {
    // The case called out explicitly in the milestone spec.
    EXPECT_EQ(whereForm("a = 1 OR b = 2 AND c = 3"),
              "((a = 1) OR ((b = 2) AND (c = 3)))");
}

TEST(Precedence, ParenthesesOverrideAndOrPrecedence) {
    EXPECT_EQ(whereForm("(a = 1 OR b = 2) AND c = 3"),
              "(((a = 1) OR (b = 2)) AND (c = 3))");
}

TEST(Precedence, TheTwoFormsProduceDifferentTrees) {
    // Same tokens, different grouping — the ASTs must differ.
    const std::string natural = whereForm("a = 1 OR b = 2 AND c = 3");
    const std::string forced  = whereForm("(a = 1 OR b = 2) AND c = 3");
    EXPECT_NE(natural, forced);

    // And specifically: the natural form's root is OR, the forced form's is AND.
    auto r1 = parse("SELECT x FROM t WHERE a = 1 OR b = 2 AND c = 3");
    auto r2 = parse("SELECT x FROM t WHERE (a = 1 OR b = 2) AND c = 3");
    ASSERT_TRUE(r1.ok());
    ASSERT_TRUE(r2.ok());
    EXPECT_EQ(r1.stmt->whereClause->binaryOp, BinaryOperator::Or);
    EXPECT_EQ(r2.stmt->whereClause->binaryOp, BinaryOperator::And);
}

// ------------------------------------------------------ full precedence ladder --

TEST(Precedence, ComparisonBindsTighterThanAnd) {
    EXPECT_EQ(whereForm("a = 1 AND b = 2"), "((a = 1) AND (b = 2))");
}

TEST(Precedence, AdditiveBindsTighterThanComparison) {
    EXPECT_EQ(whereForm("a + 1 > b"), "((a + 1) > b)");
}

TEST(Precedence, MultiplicativeBindsTighterThanAdditive) {
    EXPECT_EQ(whereForm("a + b * c > 0"), "((a + (b * c)) > 0)");
    EXPECT_EQ(whereForm("a * b + c > 0"), "(((a * b) + c) > 0)");
}

TEST(Precedence, ModuloSameLevelAsMultiply) {
    EXPECT_EQ(whereForm("a % b * c = 0"), "(((a % b) * c) = 0)");
}

TEST(Precedence, UnaryMinusBindsTighterThanMultiply) {
    EXPECT_EQ(whereForm("-a * b = 0"), "(((-a) * b) = 0)");
}

TEST(Precedence, NotBindsLooserThanComparison) {
    // `NOT a = 1` means `NOT (a = 1)`, not `(NOT a) = 1`.
    EXPECT_EQ(whereForm("NOT a = 1"), "(NOT (a = 1))");
}

TEST(Precedence, NotBindsTighterThanAnd) {
    EXPECT_EQ(whereForm("NOT a = 1 AND b = 2"),
              "((NOT (a = 1)) AND (b = 2))");
}

TEST(Precedence, FullLadderInOneExpression) {
    // OR < AND < NOT < comparison < additive < multiplicative < unary
    EXPECT_EQ(whereForm("a OR b AND NOT c = d + e * -f"),
              "(a OR (b AND (NOT (c = (d + (e * (-f)))))))");
}

// ------------------------------------------------------------ associativity --

TEST(Associativity, SubtractionIsLeftAssociative) {
    // The classic: `a - b - c` must be `(a-b)-c`, NOT `a-(b-c)`.
    // This is what the (bp, bp+1) binding-power pair buys us.
    EXPECT_EQ(whereForm("a - b - c = 0"), "(((a - b) - c) = 0)");
}

TEST(Associativity, DivisionIsLeftAssociative) {
    EXPECT_EQ(whereForm("a / b / c = 0"), "(((a / b) / c) = 0)");
}

TEST(Associativity, AdditionIsLeftAssociative) {
    EXPECT_EQ(whereForm("a + b + c = 0"), "(((a + b) + c) = 0)");
}

TEST(Associativity, AndIsLeftAssociative) {
    EXPECT_EQ(whereForm("a AND b AND c"), "((a AND b) AND c)");
}

TEST(Associativity, OrIsLeftAssociative) {
    EXPECT_EQ(whereForm("a OR b OR c"), "((a OR b) OR c)");
}

// ------------------------------------------------------------- parentheses --

TEST(Precedence, NestedParentheses) {
    EXPECT_EQ(whereForm("((a + b) * (c - d)) = 0"),
              "(((a + b) * (c - d)) = 0)");
}

TEST(Precedence, RedundantParenthesesDoNotChangeTree) {
    EXPECT_EQ(whereForm("(((a))) = 1"), "(a = 1)");
}

TEST(Precedence, ParenthesesResetBindingPower) {
    // Inside parens, a low-precedence operator is allowed even though the
    // surrounding context demands tight binding.
    EXPECT_EQ(whereForm("a * (b + c) = 0"), "((a * (b + c)) = 0)");
}

TEST(Precedence, DoubleNegation) {
    EXPECT_EQ(whereForm("NOT NOT a"), "(NOT (NOT a))");
}

TEST(Precedence, PrecedenceHoldsInsideJoinCondition) {
    // The expression parser is shared, so this should hold everywhere —
    // but assert it, because a separate code path would be a real bug.
    auto r = parse("SELECT a FROM t JOIN s ON t.x = 1 OR t.y = 2 AND t.z = 3");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(sqlOf(*r.stmt->joins[0].onCondition),
              "((t.x = 1) OR ((t.y = 2) AND (t.z = 3)))");
}

TEST(Precedence, PrecedenceHoldsInSelectList) {
    auto r = parse("SELECT a + b * c FROM t");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(sqlOf(*r.stmt->selectList[0].expression), "(a + (b * c))");
}
