#include "sql/parser.hpp"

#include <gtest/gtest.h>

#include "test_helpers.hpp"

using namespace qpe;
using namespace qpe::test;

// ------------------------------------------------- the six required queries --

TEST(Parser, Query1_SimpleSelect) {
    auto r = parse("SELECT name FROM users;");
    ASSERT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].message);
    EXPECT_FALSE(r.stmt->selectAll);
    ASSERT_EQ(r.stmt->selectList.size(), 1u);
    EXPECT_EQ(r.stmt->selectList[0].expression->kind, ExprKind::ColumnRef);
    EXPECT_EQ(r.stmt->selectList[0].expression->columnName, "name");
    ASSERT_TRUE(r.stmt->fromTable.has_value());
    EXPECT_EQ(r.stmt->fromTable->tableName, "users");
    EXPECT_FALSE(r.stmt->fromTable->alias.has_value());
}

TEST(Parser, Query2_MultipleColumnsWithWhere) {
    auto r = parse("SELECT name, age FROM users WHERE age > 20;");
    ASSERT_TRUE(r.ok());
    ASSERT_EQ(r.stmt->selectList.size(), 2u);
    EXPECT_EQ(r.stmt->selectList[1].expression->columnName, "age");
    ASSERT_NE(r.stmt->whereClause, nullptr);
    EXPECT_EQ(sqlOf(*r.stmt->whereClause), "(age > 20)");
}

TEST(Parser, Query3_JoinWithAliases) {
    auto r = parse(
        "SELECT u.name, o.amount "
        "FROM users AS u "
        "JOIN orders AS o ON u.id = o.user_id "
        "WHERE o.amount > 100;");
    ASSERT_TRUE(r.ok());

    ASSERT_EQ(r.stmt->selectList.size(), 2u);
    EXPECT_EQ(*r.stmt->selectList[0].expression->qualifier, "u");
    EXPECT_EQ(r.stmt->selectList[0].expression->columnName, "name");

    ASSERT_TRUE(r.stmt->fromTable.has_value());
    EXPECT_EQ(r.stmt->fromTable->tableName, "users");
    EXPECT_EQ(*r.stmt->fromTable->alias, "u");

    ASSERT_EQ(r.stmt->joins.size(), 1u);
    EXPECT_EQ(r.stmt->joins[0].type, JoinType::Inner);
    EXPECT_EQ(r.stmt->joins[0].table.tableName, "orders");
    EXPECT_EQ(*r.stmt->joins[0].table.alias, "o");
    EXPECT_EQ(sqlOf(*r.stmt->joins[0].onCondition), "(u.id = o.user_id)");
    EXPECT_EQ(sqlOf(*r.stmt->whereClause), "(o.amount > 100)");
}

TEST(Parser, Query4_AndCondition) {
    auto r = parse("SELECT name FROM users WHERE age > 20 AND city = 'Hyderabad';");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(sqlOf(*r.stmt->whereClause), "((age > 20) AND (city = 'Hyderabad'))");
}

TEST(Parser, Query5_StarWithParenthesesAndBoolean) {
    auto r = parse("SELECT * FROM users WHERE (age > 20 OR age < 5) AND active = TRUE;");
    ASSERT_TRUE(r.ok());
    EXPECT_TRUE(r.stmt->selectAll);
    EXPECT_TRUE(r.stmt->selectList.empty());
    // Parentheses must override precedence: OR is grouped first here.
    EXPECT_EQ(sqlOf(*r.stmt->whereClause),
              "(((age > 20) OR (age < 5)) AND (active = TRUE))");
}

TEST(Parser, Query6_GroupByOrderByLimitWithCountStar) {
    auto r = parse(
        "SELECT user_id, COUNT(*) FROM orders "
        "GROUP BY user_id ORDER BY user_id LIMIT 10;");
    ASSERT_TRUE(r.ok());

    ASSERT_EQ(r.stmt->selectList.size(), 2u);
    const auto& fn = *r.stmt->selectList[1].expression;
    EXPECT_EQ(fn.kind, ExprKind::FunctionCall);
    EXPECT_EQ(fn.functionName, "COUNT");
    EXPECT_TRUE(fn.starArgument);
    EXPECT_TRUE(fn.arguments.empty());

    ASSERT_EQ(r.stmt->groupBy.size(), 1u);
    EXPECT_EQ(r.stmt->groupBy[0]->columnName, "user_id");

    ASSERT_EQ(r.stmt->orderBy.size(), 1u);
    EXPECT_EQ(r.stmt->orderBy[0].direction, SortDirection::Ascending);

    ASSERT_TRUE(r.stmt->limit.has_value());
    EXPECT_EQ(*r.stmt->limit, 10);
}

// ------------------------------------------------------------------ aliases --

TEST(Parser, TableAliasWithoutAs) {
    auto r = parse("SELECT u.name FROM users u");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(*r.stmt->fromTable->alias, "u");
}

TEST(Parser, ColumnAliasWithAs) {
    auto r = parse("SELECT age + 1 AS next_age FROM users");
    ASSERT_TRUE(r.ok());
    ASSERT_TRUE(r.stmt->selectList[0].alias.has_value());
    EXPECT_EQ(*r.stmt->selectList[0].alias, "next_age");
}

TEST(Parser, ColumnAliasWithoutAs) {
    auto r = parse("SELECT age next_age FROM users");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(*r.stmt->selectList[0].alias, "next_age");
}

TEST(Parser, EffectiveNamePrefersAlias) {
    auto r = parse("SELECT name FROM users u");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(r.stmt->fromTable->effectiveName(), "u");
    auto r2 = parse("SELECT name FROM users");
    ASSERT_TRUE(r2.ok());
    EXPECT_EQ(r2.stmt->fromTable->effectiveName(), "users");
}

// -------------------------------------------------------------- expressions --

TEST(Parser, ArithmeticInSelectList) {
    auto r = parse("SELECT age + 1 FROM users");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(sqlOf(*r.stmt->selectList[0].expression), "(age + 1)");
}

TEST(Parser, AllComparisonOperators) {
    const std::vector<std::pair<std::string, std::string>> cases = {
        {"a = 1",  "(a = 1)"},   {"a != 1", "(a != 1)"},
        {"a <> 1", "(a != 1)"},  {"a < 1",  "(a < 1)"},
        {"a > 1",  "(a > 1)"},   {"a <= 1", "(a <= 1)"},
        {"a >= 1", "(a >= 1)"},
    };
    for (const auto& [expr, expected] : cases) {
        auto r = parse("SELECT x FROM t WHERE " + expr);
        ASSERT_TRUE(r.ok()) << expr;
        EXPECT_EQ(sqlOf(*r.stmt->whereClause), expected) << expr;
    }
}

TEST(Parser, UnaryNegation) {
    auto r = parse("SELECT x FROM t WHERE a = -5");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(sqlOf(*r.stmt->whereClause), "(a = (-5))");
}

TEST(Parser, NotOperator) {
    auto r = parse("SELECT x FROM t WHERE NOT active = TRUE");
    ASSERT_TRUE(r.ok());
    // NOT binds looser than comparison.
    EXPECT_EQ(sqlOf(*r.stmt->whereClause), "(NOT (active = TRUE))");
}

TEST(Parser, NullLiteral) {
    auto r = parse("SELECT x FROM t WHERE a = NULL");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(r.stmt->whereClause->right->literalKind, LiteralKind::Null);
}

TEST(Parser, FunctionCallWithArguments) {
    auto r = parse("SELECT SUM(amount), MAX(a, b) FROM orders");
    ASSERT_TRUE(r.ok());
    const auto& sum = *r.stmt->selectList[0].expression;
    EXPECT_EQ(sum.functionName, "SUM");
    ASSERT_EQ(sum.arguments.size(), 1u);
    EXPECT_FALSE(sum.starArgument);
    const auto& mx = *r.stmt->selectList[1].expression;
    EXPECT_EQ(mx.arguments.size(), 2u);
}

TEST(Parser, FunctionCallNoArguments) {
    auto r = parse("SELECT NOW() FROM t");
    ASSERT_TRUE(r.ok());
    EXPECT_TRUE(r.stmt->selectList[0].expression->arguments.empty());
}

// ------------------------------------------------------------------- joins --

TEST(Parser, InnerJoinKeywordAccepted) {
    auto r = parse("SELECT a FROM t INNER JOIN s ON t.id = s.id");
    ASSERT_TRUE(r.ok());
    ASSERT_EQ(r.stmt->joins.size(), 1u);
    EXPECT_EQ(r.stmt->joins[0].type, JoinType::Inner);
}

TEST(Parser, MultipleJoins) {
    auto r = parse(
        "SELECT a FROM t "
        "JOIN s ON t.id = s.tid "
        "JOIN u ON s.id = u.sid");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(r.stmt->joins.size(), 2u);
    EXPECT_EQ(r.stmt->joins[1].table.tableName, "u");
}

TEST(Parser, JoinConditionWithAnd) {
    auto r = parse("SELECT a FROM t JOIN s ON t.id = s.tid AND t.k = s.k");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(sqlOf(*r.stmt->joins[0].onCondition),
              "((t.id = s.tid) AND (t.k = s.k))");
}

// ------------------------------------------------------------------ clauses --

TEST(Parser, OrderByDescending) {
    auto r = parse("SELECT a FROM t ORDER BY a DESC, b ASC, c");
    ASSERT_TRUE(r.ok());
    ASSERT_EQ(r.stmt->orderBy.size(), 3u);
    EXPECT_EQ(r.stmt->orderBy[0].direction, SortDirection::Descending);
    EXPECT_EQ(r.stmt->orderBy[1].direction, SortDirection::Ascending);
    EXPECT_EQ(r.stmt->orderBy[2].direction, SortDirection::Ascending);  // default
}

TEST(Parser, GroupByMultipleColumns) {
    auto r = parse("SELECT a, b FROM t GROUP BY a, b");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(r.stmt->groupBy.size(), 2u);
}

TEST(Parser, SemicolonIsOptional) {
    EXPECT_TRUE(parse("SELECT a FROM t").ok());
    EXPECT_TRUE(parse("SELECT a FROM t;").ok());
}

TEST(Parser, MultilineQueryPreservesLocations) {
    auto r = parse("SELECT name\nFROM users\nWHERE age > 20");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(r.stmt->whereClause->left->location.line, 3u);
}

TEST(Parser, CaseInsensitiveKeywords) {
    auto r = parse("select name from users where age > 20");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(r.stmt->fromTable->tableName, "users");
}

TEST(Parser, CommentsAreIgnored) {
    auto r = parse("SELECT name -- the name\nFROM users /* a table */ WHERE age > 20");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(r.stmt->selectList.size(), 1u);
}
