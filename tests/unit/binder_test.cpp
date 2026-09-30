// Column resolution, scopes, aliases, type inference and semantic errors.
//
// The architecture calls Milestone 3 "the highest-risk milestone for
// correctness" because everything downstream assumes binding is right. These
// tests are the check on that.

#include <gtest/gtest.h>

#include "plan_helpers.hpp"

using namespace qpe;
using namespace qpe::test;

// ------------------------------------------------------ basic resolution ----

TEST(Binder, ResolvesUnqualifiedColumn) {
    auto r = runPipeline("SELECT name FROM users");
    ASSERT_TRUE(r.ok()) << r.firstError();
    const auto& e = *r.bound->selectList[0].expression;
    EXPECT_EQ(e.kind, BoundExprKind::ColumnRef);
    EXPECT_EQ(e.columnName, "name");
    EXPECT_EQ(e.type, DataType::String);
    EXPECT_EQ(e.relation, 0u);
}

TEST(Binder, ResolvesQualifiedColumnByAlias) {
    auto r = runPipeline("SELECT u.name FROM users u");
    ASSERT_TRUE(r.ok()) << r.firstError();
    const auto& e = *r.bound->selectList[0].expression;
    EXPECT_EQ(e.qualifier, "u");
    EXPECT_EQ(e.columnName, "name");
}

TEST(Binder, ResolvesQualifiedColumnByTableNameWhenNoAlias) {
    auto r = runPipeline("SELECT users.name FROM users");
    ASSERT_TRUE(r.ok()) << r.firstError();
    EXPECT_EQ(r.bound->selectList[0].expression->columnName, "name");
}

TEST(Binder, AliasAndTableNameResolveToSameColumn) {
    // `u.name` and (without an alias) `users.name` must land on the same
    // (relation, columnIndex) pair — that identity is what M4 relies on.
    auto withAlias = runPipeline("SELECT u.name FROM users u");
    auto withTable = runPipeline("SELECT users.name FROM users");
    ASSERT_TRUE(withAlias.ok());
    ASSERT_TRUE(withTable.ok());
    const auto& a = *withAlias.bound->selectList[0].expression;
    const auto& b = *withTable.bound->selectList[0].expression;
    EXPECT_EQ(a.relation, b.relation);
    EXPECT_EQ(a.columnIndex, b.columnIndex);
    EXPECT_EQ(a.type, b.type);
}

TEST(Binder, ExplicitAliasHidesTableName) {
    // PostgreSQL semantics: once you alias `users AS u`, `users.name` is no
    // longer a valid reference. Allowing both would make a self-join ambiguous.
    auto r = runPipeline("SELECT users.name FROM users u");
    EXPECT_FALSE(r.ok());
    EXPECT_TRUE(hasError(r, "Unknown table or alias 'users'"));
}

// --------------------------------------------------------------- errors ----

TEST(Binder, UnknownColumnIsAnError) {
    auto r = runPipeline("SELECT unknown_column FROM users");
    EXPECT_FALSE(r.ok());
    EXPECT_TRUE(hasError(r, "Unknown column 'unknown_column'"));
}

TEST(Binder, UnknownColumnReportsLocation) {
    auto r = runPipeline("SELECT nope FROM users");
    ASSERT_FALSE(r.ok());
    ASSERT_FALSE(r.errors.empty());
    EXPECT_EQ(r.errors[0].location.line, 1u);
    EXPECT_EQ(r.errors[0].location.column, 8u);
    EXPECT_EQ(r.errors[0].stage, DiagnosticStage::Binder);
}

TEST(Binder, UnknownTableIsAnError) {
    auto r = runPipeline("SELECT x FROM nonexistent");
    EXPECT_FALSE(r.ok());
    EXPECT_TRUE(hasError(r, "Unknown table 'nonexistent'"));
}

TEST(Binder, UnknownQualifierIsAnError) {
    auto r = runPipeline("SELECT z.name FROM users u");
    EXPECT_FALSE(r.ok());
    EXPECT_TRUE(hasError(r, "Unknown table or alias 'z'"));
    // The hint should list what IS available.
    EXPECT_TRUE(hasHint(r, "u"));
}

TEST(Binder, ColumnMissingFromQualifiedTable) {
    auto r = runPipeline("SELECT u.nope FROM users u");
    EXPECT_FALSE(r.ok());
    EXPECT_TRUE(hasError(r, "does not exist in 'u'"));
}

TEST(Binder, AmbiguousColumnIsAnError) {
    // Both users and orders have `id`.
    auto r = runPipeline("SELECT id FROM users JOIN orders ON users.id = orders.user_id");
    EXPECT_FALSE(r.ok());
    EXPECT_TRUE(hasError(r, "Ambiguous column reference 'id'"));
}

TEST(Binder, AmbiguousColumnHintNamesTheCandidates) {
    auto r = runPipeline("SELECT id FROM users JOIN orders ON users.id = orders.user_id");
    ASSERT_FALSE(r.ok());
    EXPECT_TRUE(hasHint(r, "users.id"));
    EXPECT_TRUE(hasHint(r, "orders.id"));
}

TEST(Binder, QualifyingResolvesAmbiguity) {
    auto r = runPipeline(
        "SELECT users.id FROM users JOIN orders ON users.id = orders.user_id");
    EXPECT_TRUE(r.ok()) << r.firstError();
}

TEST(Binder, DuplicateAliasIsAnError) {
    auto r = runPipeline("SELECT x.id FROM users x JOIN orders x ON x.id = x.user_id");
    EXPECT_FALSE(r.ok());
    EXPECT_TRUE(hasError(r, "Duplicate table alias"));
}

// ------------------------------------------------------------ self-joins ----

TEST(Binder, SelfJoinAssignsDistinctRelationIds) {
    // The case that breaks string-matching binders. Both sides are `orders`,
    // so only distinct RelationIds can tell them apart.
    auto r = runPipeline(
        "SELECT o1.amount FROM orders o1 JOIN orders o2 ON o1.user_id = o2.user_id");
    ASSERT_TRUE(r.ok()) << r.firstError();

    const auto& rels = r.bound->scope.relations();
    ASSERT_EQ(rels.size(), 2u);
    EXPECT_NE(rels[0].id, rels[1].id);
    EXPECT_EQ(rels[0].tableName, rels[1].tableName);  // same table...
    EXPECT_NE(rels[0].alias, rels[1].alias);          // ...different alias
}

TEST(Binder, SelfJoinColumnsBindToTheCorrectSide) {
    auto r = runPipeline(
        "SELECT o1.amount, o2.amount FROM orders o1 JOIN orders o2 "
        "ON o1.user_id = o2.user_id");
    ASSERT_TRUE(r.ok()) << r.firstError();

    const auto& first  = *r.bound->selectList[0].expression;
    const auto& second = *r.bound->selectList[1].expression;
    EXPECT_EQ(first.columnIndex, second.columnIndex);   // same column of the table
    EXPECT_NE(first.relation, second.relation);         // but different relations
    EXPECT_EQ(first.qualifier, "o1");
    EXPECT_EQ(second.qualifier, "o2");
}

TEST(Binder, SelfJoinConditionSpansBothRelations) {
    auto r = runPipeline(
        "SELECT o1.amount FROM orders o1 JOIN orders o2 ON o1.user_id = o2.user_id");
    ASSERT_TRUE(r.ok());
    const auto& cond = *r.bound->joins[0].condition;
    // The join condition must reference BOTH relations.
    EXPECT_TRUE(relationSetContains(cond.relations, 0));
    EXPECT_TRUE(relationSetContains(cond.relations, 1));
}

// ------------------------------------------------------------ RelationSet ---

TEST(RelationSet, ColumnRefCarriesOnlyItsOwnRelation) {
    auto r = runPipeline(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id");
    ASSERT_TRUE(r.ok());
    const auto& e = *r.bound->selectList[0].expression;
    EXPECT_EQ(e.relations, relationSetOf(0));
}

TEST(RelationSet, SingleRelationPredicate) {
    // This is the predicate M4 must be able to push: it touches only R1.
    auto r = runPipeline(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE o.amount > 100");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(r.bound->whereClause->relations, relationSetOf(1));
}

TEST(RelationSet, PredicateSpanningBothRelations) {
    // The OR case that must NOT be pushed in M4. RelationSet is what proves it.
    auto r = runPipeline(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE u.age > 1 OR o.amount > 2");
    ASSERT_TRUE(r.ok());
    const RelationSet both = relationSetOf(0) | relationSetOf(1);
    EXPECT_EQ(r.bound->whereClause->relations, both);
    // And the subset test M4 will use says it cannot go to either side alone.
    EXPECT_FALSE(relationSetSubsetOf(both, relationSetOf(0)));
    EXPECT_FALSE(relationSetSubsetOf(both, relationSetOf(1)));
}

TEST(RelationSet, ConjunctsCarryTheirOwnSets) {
    // `a AND b` where each conjunct touches one side: the top has both, but
    // each child has one. This is exactly what conjunct-splitting in M4 uses.
    auto r = runPipeline(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE u.age > 1 AND o.amount > 2");
    ASSERT_TRUE(r.ok());
    const auto& where = *r.bound->whereClause;
    EXPECT_EQ(where.relations, relationSetOf(0) | relationSetOf(1));
    EXPECT_EQ(where.left->relations,  relationSetOf(0));
    EXPECT_EQ(where.right->relations, relationSetOf(1));
    EXPECT_TRUE(relationSetSubsetOf(where.left->relations,  relationSetOf(0)));
    EXPECT_TRUE(relationSetSubsetOf(where.right->relations, relationSetOf(1)));
}

TEST(RelationSet, LiteralHasEmptySet) {
    auto r = runPipeline("SELECT name FROM users WHERE 1 = 1");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(r.bound->whereClause->left->relations, RelationSet{0});
}

TEST(RelationSet, CountStarReferencesNoRelation) {
    // COUNT(*) counts rows, it reads no column — so it constrains nothing.
    auto r = runPipeline("SELECT COUNT(*) FROM orders");
    ASSERT_TRUE(r.ok()) << r.firstError();
    EXPECT_EQ(r.bound->aggregates[0]->relations, RelationSet{0});
}

TEST(RelationSet, SubsetHelpersBehave) {
    const RelationSet r0 = relationSetOf(0);
    const RelationSet r1 = relationSetOf(1);
    EXPECT_TRUE(relationSetSubsetOf(r0, r0 | r1));
    EXPECT_TRUE(relationSetSubsetOf(0, r0));          // empty set ⊆ anything
    EXPECT_FALSE(relationSetSubsetOf(r0 | r1, r0));
}

// ------------------------------------------------------- type inference ----

TEST(Binder, InfersColumnTypes) {
    auto r = runPipeline("SELECT id, status, amount FROM orders");
    ASSERT_TRUE(r.ok()) << r.firstError();
    EXPECT_EQ(r.bound->selectList[0].expression->type, DataType::Integer);
    EXPECT_EQ(r.bound->selectList[1].expression->type, DataType::String);
    EXPECT_EQ(r.bound->selectList[2].expression->type, DataType::Float);
}

TEST(Binder, ComparisonYieldsBoolean) {
    auto r = runPipeline("SELECT name FROM users WHERE age > 20");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(r.bound->whereClause->type, DataType::Boolean);
}

TEST(Binder, IntegerArithmeticStaysInteger) {
    auto r = runPipeline("SELECT age + 1 FROM users");
    ASSERT_TRUE(r.ok()) << r.firstError();
    EXPECT_EQ(r.bound->selectList[0].expression->type, DataType::Integer);
}

TEST(Binder, MixedArithmeticWidensToFloat) {
    auto r = runPipeline("SELECT amount + 1 FROM orders");
    ASSERT_TRUE(r.ok()) << r.firstError();
    EXPECT_EQ(r.bound->selectList[0].expression->type, DataType::Float);
}

TEST(Binder, RejectsStringArithmetic) {
    auto r = runPipeline("SELECT name + 1 FROM users");
    EXPECT_FALSE(r.ok());
    EXPECT_TRUE(hasError(r, "Cannot apply"));
}

TEST(Binder, RejectsIncomparableTypes) {
    auto r = runPipeline("SELECT name FROM users WHERE name > 5");
    EXPECT_FALSE(r.ok());
    EXPECT_TRUE(hasError(r, "Cannot compare"));
}

TEST(Binder, AllowsNumericCrossTypeComparison) {
    auto r = runPipeline("SELECT amount FROM orders WHERE amount > 5");
    EXPECT_TRUE(r.ok()) << r.firstError();
}

TEST(Binder, NullComparesWithAnything) {
    // NULL has Unknown type; we are deliberately permissive rather than
    // rejecting a query PostgreSQL would accept.
    auto r = runPipeline("SELECT name FROM users WHERE age > NULL");
    EXPECT_TRUE(r.ok()) << r.firstError();
}

TEST(Binder, WhereMustBeBoolean) {
    auto r = runPipeline("SELECT name FROM users WHERE age");
    EXPECT_FALSE(r.ok());
    EXPECT_TRUE(hasError(r, "WHERE clause must be a boolean"));
}

TEST(Binder, LogicalOperandsMustBeBoolean) {
    auto r = runPipeline("SELECT name FROM users WHERE age AND active");
    EXPECT_FALSE(r.ok());
    EXPECT_TRUE(hasError(r, "must be BOOLEAN"));
}

TEST(Binder, BooleanColumnIsAValidPredicate) {
    auto r = runPipeline("SELECT name FROM users WHERE active");
    EXPECT_TRUE(r.ok()) << r.firstError();
}

// -------------------------------------------------------- star expansion ---

TEST(Binder, StarExpandsToAllColumns) {
    auto r = runPipeline("SELECT * FROM users");
    ASSERT_TRUE(r.ok()) << r.firstError();
    EXPECT_EQ(r.bound->selectList.size(), 7u);   // sample `users` has 7 columns
    for (const auto& item : r.bound->selectList) {
        EXPECT_EQ(item.expression->kind, BoundExprKind::ColumnRef);
    }
}

TEST(Binder, StarAcrossAJoinExpandsBothSides) {
    auto r = runPipeline("SELECT * FROM users u JOIN orders o ON u.id = o.user_id");
    ASSERT_TRUE(r.ok()) << r.firstError();
    EXPECT_EQ(r.bound->selectList.size(), 7u + 6u);   // users + orders
}

// ------------------------------------------------------------ aggregates ---

TEST(Binder, CountStarIsAnAggregate) {
    auto r = runPipeline("SELECT COUNT(*) FROM orders");
    ASSERT_TRUE(r.ok()) << r.firstError();
    const auto& e = *r.bound->selectList[0].expression;
    EXPECT_EQ(e.kind, BoundExprKind::Aggregate);
    EXPECT_EQ(e.aggregate, AggregateFunction::Count);
    EXPECT_TRUE(e.countStar);
    EXPECT_EQ(e.type, DataType::Integer);
}

TEST(Binder, SumOfFloatIsFloat) {
    auto r = runPipeline("SELECT SUM(amount) FROM orders");
    ASSERT_TRUE(r.ok()) << r.firstError();
    EXPECT_EQ(r.bound->selectList[0].expression->type, DataType::Float);
}

TEST(Binder, AvgOfIntegerIsFloat) {
    auto r = runPipeline("SELECT AVG(age) FROM users");
    ASSERT_TRUE(r.ok()) << r.firstError();
    EXPECT_EQ(r.bound->selectList[0].expression->type, DataType::Float);
}

TEST(Binder, MinPreservesArgumentType) {
    auto r = runPipeline("SELECT MIN(name) FROM users");
    ASSERT_TRUE(r.ok()) << r.firstError();
    EXPECT_EQ(r.bound->selectList[0].expression->type, DataType::String);
}

TEST(Binder, SumOfStringIsAnError) {
    auto r = runPipeline("SELECT SUM(name) FROM users");
    EXPECT_FALSE(r.ok());
    EXPECT_TRUE(hasError(r, "requires a numeric argument"));
}

TEST(Binder, NestedAggregatesAreRejected) {
    auto r = runPipeline("SELECT SUM(COUNT(id)) FROM orders");
    EXPECT_FALSE(r.ok());
    EXPECT_TRUE(hasError(r, "cannot be nested"));
}

TEST(Binder, SumStarIsRejected) {
    auto r = runPipeline("SELECT SUM(*) FROM orders");
    EXPECT_FALSE(r.ok());
    EXPECT_TRUE(hasError(r, "not valid"));
}

TEST(Binder, AggregateInWhereIsRejected) {
    // The textbook rule: aggregation happens after WHERE, so WHERE cannot see
    // an aggregate. That is what HAVING exists for.
    auto r = runPipeline("SELECT user_id FROM orders WHERE COUNT(*) > 1");
    EXPECT_FALSE(r.ok());
    EXPECT_TRUE(hasError(r, "not allowed in WHERE"));
}

TEST(Binder, AggregateInGroupByIsRejected) {
    auto r = runPipeline("SELECT user_id FROM orders GROUP BY COUNT(*)");
    EXPECT_FALSE(r.ok());
    EXPECT_TRUE(hasError(r, "not allowed in GROUP BY"));
}

TEST(Binder, NonGroupedColumnIsRejected) {
    // The classic "must appear in the GROUP BY clause" error.
    auto r = runPipeline("SELECT status, COUNT(*) FROM orders GROUP BY user_id");
    EXPECT_FALSE(r.ok());
    EXPECT_TRUE(hasError(r, "must appear in the GROUP BY clause"));
}

TEST(Binder, GroupedColumnIsAccepted) {
    auto r = runPipeline("SELECT user_id, COUNT(*) FROM orders GROUP BY user_id");
    EXPECT_TRUE(r.ok()) << r.firstError();
}

TEST(Binder, AggregateWithoutGroupByIsAllowed) {
    // `SELECT COUNT(*) FROM orders` is the empty-grouping-set case: one row out,
    // even on empty input. Milestone 4 must never push a filter below it.
    auto r = runPipeline("SELECT COUNT(*) FROM orders");
    ASSERT_TRUE(r.ok()) << r.firstError();
    EXPECT_TRUE(r.bound->hasAggregation);
    EXPECT_TRUE(r.bound->groupBy.empty());
}

TEST(Binder, DeduplicatesRepeatedAggregates) {
    auto r = runPipeline("SELECT COUNT(*), COUNT(*) FROM orders");
    ASSERT_TRUE(r.ok()) << r.firstError();
    EXPECT_EQ(r.bound->aggregates.size(), 1u);
}

TEST(Binder, UnknownScalarFunctionIsAccepted) {
    // We have no function catalog yet: any identifier(args) binds with Unknown
    // type. Documented limitation, not an oversight.
    auto r = runPipeline("SELECT LOWER(name) FROM users");
    EXPECT_TRUE(r.ok()) << r.firstError();
    EXPECT_EQ(r.bound->selectList[0].expression->kind, BoundExprKind::FunctionCall);
}

// ----------------------------------------------------------------- joins ---

TEST(Binder, JoinConditionMustBeBoolean) {
    auto r = runPipeline("SELECT u.name FROM users u JOIN orders o ON u.id + o.user_id");
    EXPECT_FALSE(r.ok());
    EXPECT_TRUE(hasError(r, "JOIN condition must be a boolean"));
}

TEST(Binder, MultipleJoinsGetSequentialRelationIds) {
    auto r = runPipeline(
        "SELECT u.name FROM users u "
        "JOIN orders o ON u.id = o.user_id "
        "JOIN accounts a ON u.id = a.id");
    ASSERT_TRUE(r.ok()) << r.firstError();
    const auto& rels = r.bound->scope.relations();
    ASSERT_EQ(rels.size(), 3u);
    EXPECT_EQ(rels[0].id, 0u);
    EXPECT_EQ(rels[1].id, 1u);
    EXPECT_EQ(rels[2].id, 2u);
}

TEST(Binder, JoinConditionCanOnlyReferenceJoinedRelations) {
    // `accounts` is not in scope at the first ON clause... but our binder adds
    // relations as it goes, so referencing a later table is an unknown alias.
    auto r = runPipeline(
        "SELECT u.name FROM users u JOIN orders o ON u.id = a.id "
        "JOIN accounts a ON u.id = a.id");
    EXPECT_FALSE(r.ok());
    EXPECT_TRUE(hasError(r, "Unknown table or alias 'a'"));
}

TEST(Binder, OrderByNonGroupedColumnIsRejected) {
    // Regression (Milestone 4): ORDER BY runs after aggregation, so it obeys the
    // same rule as the select list. Previously only the select list was checked.
    auto r = runPipeline(
        "SELECT user_id, COUNT(*) FROM orders GROUP BY user_id ORDER BY amount");
    EXPECT_FALSE(r.ok());
    EXPECT_TRUE(hasError(r, "must appear in the GROUP BY clause"));
}

TEST(Binder, OrderByGroupingKeyOrAggregateIsAccepted) {
    EXPECT_TRUE(runPipeline(
        "SELECT user_id, COUNT(*) FROM orders GROUP BY user_id ORDER BY user_id").ok());
    EXPECT_TRUE(runPipeline(
        "SELECT user_id, COUNT(*) FROM orders GROUP BY user_id ORDER BY COUNT(*)").ok());
}
