// Relational algebra construction and logical plan structure.
//
// Assertions are STRUCTURAL — operator types, child counts, schema contents —
// not string comparisons on printed output, so they survive label changes and
// say something meaningful when they fail.
#include <algorithm>
#include <gtest/gtest.h>

#include "opt/predicate_utils.hpp"
#include "plan/plan_validator.hpp"
#include "plan_helpers.hpp"

using namespace qpe;
using namespace qpe::test;

using L = LogicalOperatorType;

// ------------------------------------------ the five required query shapes ---

TEST(Plan, SimpleSelect) {
    // SELECT name FROM users  =>  Project(Scan)
    auto r = runPipeline("SELECT name FROM users");
    ASSERT_TRUE(r.ok()) << r.firstError();
    EXPECT_EQ(spine(r.root()), (std::vector<L>{L::LogicalProject, L::LogicalScan}));

    const auto& scan = *childAt(r.root(), 1);
    EXPECT_EQ(scan.tableName, "users");
    EXPECT_TRUE(scan.children.empty());
}

TEST(Plan, SelectWithWhere) {
    // The shape from the milestone spec: Projection / Selection / TableScan.
    auto r = runPipeline("SELECT name FROM users WHERE age > 20");
    ASSERT_TRUE(r.ok()) << r.firstError();
    EXPECT_EQ(spine(r.root()),
              (std::vector<L>{L::LogicalProject, L::LogicalFilter, L::LogicalScan}));

    const auto& filter = *childAt(r.root(), 1);
    ASSERT_NE(filter.predicate, nullptr);
    // The predicate is an expression tree, not a string.
    EXPECT_EQ(filter.predicate->kind, BoundExprKind::BinaryOp);
    EXPECT_EQ(filter.predicate->binaryOp, BinaryOperator::Greater);
    EXPECT_EQ(filter.predicate->left->kind, BoundExprKind::ColumnRef);
    EXPECT_EQ(filter.predicate->right->kind, BoundExprKind::Literal);
    EXPECT_EQ(filter.predicate->right->intValue, 20);
}

TEST(Plan, JoinWithAliases) {
    auto r = runPipeline(
        "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id");
    ASSERT_TRUE(r.ok()) << r.firstError();
    EXPECT_EQ(spine(r.root()),
              (std::vector<L>{L::LogicalProject, L::LogicalJoin, L::LogicalScan}));

    const auto& join = *childAt(r.root(), 1);
    ASSERT_EQ(join.children.size(), 2u);
    EXPECT_EQ(join.joinType, JoinType::Inner);

    // Left and right relations are preserved in written order.
    EXPECT_EQ(join.children[0]->tableName, "users");
    EXPECT_EQ(join.children[0]->alias, "u");
    EXPECT_EQ(join.children[1]->tableName, "orders");
    EXPECT_EQ(join.children[1]->alias, "o");

    // The join condition survives as an expression.
    ASSERT_NE(join.predicate, nullptr);
    EXPECT_EQ(join.predicate->binaryOp, BinaryOperator::Equal);
}

TEST(Plan, GroupByProducesAggregate) {
    auto r = runPipeline("SELECT user_id, COUNT(*) FROM orders GROUP BY user_id");
    ASSERT_TRUE(r.ok()) << r.firstError();
    EXPECT_EQ(spine(r.root()),
              (std::vector<L>{L::LogicalProject, L::LogicalAggregate, L::LogicalScan}));

    const auto& agg = *childAt(r.root(), 1);
    // Grouping keys and aggregates are stored SEPARATELY, as the milestone requires.
    EXPECT_EQ(agg.groupingKeys.size(), 1u);
    EXPECT_EQ(agg.aggregates.size(), 1u);
    EXPECT_EQ(agg.groupingKeys[0]->kind, BoundExprKind::ColumnRef);
    EXPECT_EQ(agg.aggregates[0]->kind, BoundExprKind::Aggregate);
    EXPECT_EQ(agg.aggregates[0]->aggregate, AggregateFunction::Count);
}

TEST(Plan, OrderByAndLimit) {
    auto r = runPipeline("SELECT name FROM users ORDER BY name LIMIT 10");
    ASSERT_TRUE(r.ok()) << r.firstError();
    // Sort sits BELOW Project so it can use columns the projection drops.
    EXPECT_EQ(spine(r.root()), (std::vector<L>{L::LogicalLimit, L::LogicalProject,
                                               L::LogicalSort, L::LogicalScan}));

    const auto& limit = r.root();
    EXPECT_EQ(limit.limitCount, 10);

    const auto& sort = *childAt(r.root(), 2);
    ASSERT_EQ(sort.sortKeys.size(), 1u);
    ASSERT_EQ(sort.sortDirections.size(), 1u);
    EXPECT_EQ(sort.sortDirections[0], SortDirection::Ascending);
}

// ------------------------------------------------- canonical clause order ----

TEST(Plan, FullClauseOrderIsCanonical) {
    // FROM -> JOIN -> WHERE -> GROUP BY -> SELECT -> ORDER BY -> LIMIT
    auto r = runPipeline(
        "SELECT o.user_id, COUNT(*) FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE o.amount > 100 GROUP BY o.user_id ORDER BY o.user_id DESC LIMIT 5");
    ASSERT_TRUE(r.ok()) << r.firstError();
    EXPECT_EQ(spine(r.root()),
              (std::vector<L>{L::LogicalLimit, L::LogicalProject, L::LogicalSort,
                              L::LogicalAggregate, L::LogicalFilter, L::LogicalJoin,
                              L::LogicalScan}));
}

TEST(Plan, SortDirectionPreserved) {
    auto r = runPipeline("SELECT name FROM users ORDER BY name DESC, age ASC");
    ASSERT_TRUE(r.ok()) << r.firstError();
    const auto& sort = *childAt(r.root(), 1);
    ASSERT_EQ(sort.op, L::LogicalSort);
    ASSERT_EQ(sort.sortDirections.size(), 2u);
    EXPECT_EQ(sort.sortDirections[0], SortDirection::Descending);
    EXPECT_EQ(sort.sortDirections[1], SortDirection::Ascending);
}

TEST(Plan, MultipleJoinsBuildLeftDeepTree) {
    auto r = runPipeline(
        "SELECT u.name FROM users u "
        "JOIN orders o ON u.id = o.user_id "
        "JOIN accounts a ON u.id = a.id");
    ASSERT_TRUE(r.ok()) << r.firstError();

    // Project -> Join -> Join -> Scan(users): left-deep, in written order.
    const auto& outerJoin = *childAt(r.root(), 1);
    ASSERT_EQ(outerJoin.op, L::LogicalJoin);
    EXPECT_EQ(outerJoin.children[1]->tableName, "accounts");

    const auto& innerJoin = *outerJoin.children[0];
    ASSERT_EQ(innerJoin.op, L::LogicalJoin);
    EXPECT_EQ(innerJoin.children[0]->tableName, "users");
    EXPECT_EQ(innerJoin.children[1]->tableName, "orders");
}

// ------------------------------------------------------ NO optimization -----

TEST(Plan, FilterIsNotPushedDown) {
    // Milestone 3 must emit the naive, semantically-literal plan. If this test
    // starts failing, someone has snuck an optimization in.
    auto r = runPipeline(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE o.amount > 100");
    ASSERT_TRUE(r.ok()) << r.firstError();

    // The filter sits ABOVE the join, not below it, even though its predicate
    // references only `orders`.
    EXPECT_EQ(spine(r.root()),
              (std::vector<L>{L::LogicalProject, L::LogicalFilter, L::LogicalJoin,
                              L::LogicalScan}));

    // ...and the predicate really is single-relation, so M4 will have work to do.
    const auto& filter = *childAt(r.root(), 1);
    EXPECT_EQ(filter.predicate->relations, relationSetOf(1));
}

TEST(Plan, ScanEmitsEveryColumnNoPruning) {
    // Projection pruning is Milestone 4. A scan here must still emit all
    // columns even though only one is selected.
    auto r = runPipeline("SELECT name FROM users");
    ASSERT_TRUE(r.ok());
    const auto& scan = *childAt(r.root(), 1);
    EXPECT_EQ(scan.outputSchema.size(), 7u);   // all of `users`
    EXPECT_EQ(r.root().outputSchema.size(), 1u);  // but the projection is narrow
}

TEST(Plan, JoinOrderMatchesWrittenOrder) {
    // No join reordering (Milestone 5) — the tree mirrors the SQL.
    auto r = runPipeline(
        "SELECT o.amount FROM orders o JOIN users u ON u.id = o.user_id");
    ASSERT_TRUE(r.ok());
    const auto& join = *childAt(r.root(), 1);
    EXPECT_EQ(join.children[0]->tableName, "orders");  // written first
    EXPECT_EQ(join.children[1]->tableName, "users");
}

// ------------------------------------------------------- node IDs -----------

TEST(Plan, NodeIdsAreUniqueAndNonZero) {
    auto r = runPipeline(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE o.amount > 100 ORDER BY u.name LIMIT 3");
    ASSERT_TRUE(r.ok()) << r.firstError();

    std::vector<NodeId> ids;
    std::vector<const PlanNode*> stack{&r.root()};
    while (!stack.empty()) {
        const PlanNode* n = stack.back();
        stack.pop_back();
        ids.push_back(n->id);
        for (const auto& c : n->children) stack.push_back(c.get());
    }
    std::sort(ids.begin(), ids.end());
    EXPECT_EQ(std::adjacent_find(ids.begin(), ids.end()), ids.end()) << "duplicate id";
    EXPECT_GT(ids.front(), 0u) << "ids should start at 1, not 0";
}

TEST(Plan, NextNodeIdExceedsAllAssignedIds) {
    // Milestone 4 mints new IDs from nextNodeId(); it must not collide.
    auto r = runPipeline("SELECT name FROM users WHERE age > 1");
    ASSERT_TRUE(r.ok());
    NodeId maxId = 0;
    std::vector<const PlanNode*> stack{&r.root()};
    while (!stack.empty()) {
        const PlanNode* n = stack.back();
        stack.pop_back();
        maxId = std::max(maxId, n->id);
        for (const auto& c : n->children) stack.push_back(c.get());
    }
    EXPECT_GT(r.plan->nextNodeId(), maxId);
}

TEST(Plan, NodeCountMatchesStructure) {
    auto r = runPipeline("SELECT name FROM users WHERE age > 1");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(r.plan->nodeCount(), 3u);  // Project, Filter, Scan
}

TEST(Plan, PlanningIsDeterministic) {
    // Same input, same IDs and same printed plan, every time.
    const std::string sql =
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id WHERE o.amount > 1";
    auto a = runPipeline(sql);
    auto b = runPipeline(sql);
    ASSERT_TRUE(a.ok());
    ASSERT_TRUE(b.ok());
    PlanPrintOptions opt;
    opt.showNodeIds = true;
    EXPECT_EQ(printLogicalPlan(*a.plan, opt), printLogicalPlan(*b.plan, opt));
}

// ------------------------------------------------------ schema propagation ---

TEST(Schema, ScanSchemaComesFromCatalog) {
    auto r = runPipeline("SELECT name FROM users");
    ASSERT_TRUE(r.ok());
    const auto& scan = *childAt(r.root(), 1);
    ASSERT_EQ(scan.outputSchema.size(), 7u);
    EXPECT_EQ(scan.outputSchema[0].name, "id");
    EXPECT_EQ(scan.outputSchema[0].type, DataType::Integer);
    EXPECT_EQ(scan.outputSchema[1].name, "name");
    EXPECT_EQ(scan.outputSchema[1].type, DataType::String);
}

TEST(Schema, FilterPassesSchemaThroughUnchanged) {
    // Filter removes ROWS, never COLUMNS.
    auto r = runPipeline("SELECT name FROM users WHERE age > 20");
    ASSERT_TRUE(r.ok());
    const auto& filter = *childAt(r.root(), 1);
    const auto& scan   = *childAt(r.root(), 2);
    EXPECT_EQ(filter.outputSchema.size(), scan.outputSchema.size());
    EXPECT_EQ(filter.outputSchema.toString(), scan.outputSchema.toString());
}

TEST(Schema, JoinConcatenatesChildSchemas) {
    auto r = runPipeline(
        "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id");
    ASSERT_TRUE(r.ok());
    const auto& join = *childAt(r.root(), 1);
    EXPECT_EQ(join.outputSchema.size(), 7u + 6u);   // users + orders
    // Left side first, then right.
    EXPECT_EQ(join.outputSchema[0].qualifier, "u");
    EXPECT_EQ(join.outputSchema[7].qualifier, "o");
}

TEST(Schema, ProjectionDefinesItsOwnSchema) {
    auto r = runPipeline("SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id");
    ASSERT_TRUE(r.ok());
    ASSERT_EQ(r.root().outputSchema.size(), 2u);
    EXPECT_EQ(r.root().outputSchema[0].displayName(), "u.name");
    EXPECT_EQ(r.root().outputSchema[1].displayName(), "o.amount");
}

TEST(Schema, ProjectionAliasBecomesOutputName) {
    auto r = runPipeline("SELECT age + 1 AS next_age FROM users");
    ASSERT_TRUE(r.ok()) << r.firstError();
    ASSERT_EQ(r.root().outputSchema.size(), 1u);
    EXPECT_EQ(r.root().outputSchema[0].displayName(), "next_age");
    EXPECT_TRUE(r.root().outputSchema[0].derived);
}

TEST(Schema, ProjectedColumnKeepsRelationIdentity) {
    // A projected column reference keeps (relation, columnIndex) so Milestone 4
    // can track exactly which base column is still required.
    auto r = runPipeline("SELECT u.name FROM users u");
    ASSERT_TRUE(r.ok());
    const auto& col = r.root().outputSchema[0];
    EXPECT_FALSE(col.derived);
    EXPECT_EQ(col.relation, 0u);
    EXPECT_EQ(col.columnIndex, 1u);   // `name` is index 1 in `users`
}

TEST(Schema, AggregateEmitsKeysThenAggregates) {
    auto r = runPipeline("SELECT user_id, COUNT(*) FROM orders GROUP BY user_id");
    ASSERT_TRUE(r.ok());
    const auto& agg = *childAt(r.root(), 1);
    ASSERT_EQ(agg.outputSchema.size(), 2u);
    EXPECT_FALSE(agg.outputSchema[0].derived);  // the grouping key
    EXPECT_TRUE(agg.outputSchema[1].derived);   // COUNT(*)
    EXPECT_EQ(agg.outputSchema[1].type, DataType::Integer);
}

TEST(Schema, SortAndLimitPassSchemaThrough) {
    auto r = runPipeline("SELECT name FROM users ORDER BY name LIMIT 5");
    ASSERT_TRUE(r.ok());
    const auto& limit   = r.root();
    const auto& project = *childAt(r.root(), 1);
    const auto& sort    = *childAt(r.root(), 2);
    const auto& scan    = *childAt(r.root(), 3);
    EXPECT_EQ(limit.outputSchema.size(), project.outputSchema.size());
    EXPECT_EQ(sort.outputSchema.size(),  scan.outputSchema.size());
}

TEST(Schema, StarProjectionEmitsEveryColumn) {
    auto r = runPipeline("SELECT * FROM users");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(r.root().outputSchema.size(), 7u);
}

// ----------------------------------------------------- relations on nodes ---

TEST(PlanRelations, ScanCarriesItsOwnRelation) {
    auto r = runPipeline("SELECT name FROM users");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(childAt(r.root(), 1)->relations, relationSetOf(0));
}

TEST(PlanRelations, JoinUnionsChildRelations) {
    auto r = runPipeline(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id");
    ASSERT_TRUE(r.ok());
    const auto& join = *childAt(r.root(), 1);
    EXPECT_EQ(join.relations, relationSetOf(0) | relationSetOf(1));
}

TEST(PlanRelations, PropagateToRoot) {
    auto r = runPipeline(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id LIMIT 1");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(r.root().relations, relationSetOf(0) | relationSetOf(1));
}

// ------------------------------------------------- relational algebra -------

TEST(Algebra, SimpleSelectRenders) {
    auto r = runPipeline("SELECT name FROM users");
    ASSERT_TRUE(r.ok());
    // Every column is qualified with its relation, even when unambiguous here.
    // That is deliberate: in a self-join two columns share a name and only the
    // qualifier tells them apart, so the renderer qualifies uniformly.
    EXPECT_EQ(renderRelationalAlgebra(*r.algebra), "π_{users.name}(users)");
}

TEST(Algebra, SelectionRenders) {
    auto r = runPipeline("SELECT name FROM users WHERE age > 20");
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(renderRelationalAlgebra(*r.algebra),
              "π_{users.name}(σ_{(users.age > 20)}(users))");
}

TEST(Algebra, JoinRenders) {
    auto r = runPipeline(
        "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE o.amount > 100");
    ASSERT_TRUE(r.ok());
    // Matches the architecture document's Stage 4 notation.
    EXPECT_EQ(renderRelationalAlgebra(*r.algebra),
              "π_{u.name, o.amount}(σ_{(o.amount > 100)}"
              "((users AS u ⋈_{(u.id = o.user_id)} orders AS o)))");
}

TEST(Algebra, AggregateRendersKeysAndAggregatesSeparately) {
    auto r = runPipeline("SELECT user_id, COUNT(*) FROM orders GROUP BY user_id");
    ASSERT_TRUE(r.ok());
    const std::string out = renderRelationalAlgebra(*r.algebra);
    // γ_{keys; aggregates}
    EXPECT_NE(out.find("γ_{orders.user_id; COUNT(*)}"), std::string::npos) << out;
}

TEST(Algebra, SortAndLimitRender) {
    auto r = runPipeline("SELECT name FROM users ORDER BY name DESC LIMIT 10");
    ASSERT_TRUE(r.ok());
    const std::string out = renderRelationalAlgebra(*r.algebra);
    EXPECT_NE(out.find("limit_{10}"), std::string::npos) << out;
    EXPECT_NE(out.find("τ_{users.name DESC}"), std::string::npos) << out;
}

TEST(Algebra, StructureMirrorsLogicalPlan) {
    // The two representations must describe the same shape — different types,
    // same tree.
    auto r = runPipeline(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE o.amount > 1 ORDER BY u.name LIMIT 2");
    ASSERT_TRUE(r.ok());

    std::vector<RelationalOperator> raSpine;
    const RelationalExpr* e = r.algebra.get();
    while (e != nullptr) {
        raSpine.push_back(e->op);
        e = e->operands.empty() ? nullptr : e->operands[0].get();
    }

    std::vector<RelationalOperator> planSpine;
    for (auto op : spine(r.root())) planSpine.push_back(toRelationalOperator(op));

    EXPECT_EQ(raSpine, planSpine);
}

TEST(Algebra, RenderingIsDeterministic) {
    const std::string sql = "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id";
    auto a = runPipeline(sql);
    auto b = runPipeline(sql);
    ASSERT_TRUE(a.ok());
    ASSERT_TRUE(b.ok());
    EXPECT_EQ(renderRelationalAlgebra(*a.algebra), renderRelationalAlgebra(*b.algebra));
}

// ----------------------------------------------------------- printer --------

TEST(Printer, MatchesExpectedShape) {
    auto r = runPipeline(
        "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id "
        "WHERE o.amount > 100");
    ASSERT_TRUE(r.ok());
    const std::string out = printLogicalPlan(*r.plan);
    const std::string expected =
        "LogicalProject [u.name, o.amount]\n"
        "└── LogicalFilter [(o.amount > 100)]\n"
        "    └── LogicalJoin [INNER, (u.id = o.user_id)]\n"
        "        ├── LogicalScan [users AS u]\n"
        "        └── LogicalScan [orders AS o]\n";
    EXPECT_EQ(out, expected);
}

TEST(Printer, NodeIdsOptional) {
    auto r = runPipeline("SELECT name FROM users");
    ASSERT_TRUE(r.ok());
    PlanPrintOptions opt;
    opt.showNodeIds = true;
    const std::string out = printLogicalPlan(*r.plan, opt);
    EXPECT_NE(out.find("#"), std::string::npos);
}

TEST(Printer, SchemaOptional) {
    auto r = runPipeline("SELECT name FROM users");
    ASSERT_TRUE(r.ok());
    PlanPrintOptions opt;
    opt.showSchema = true;
    EXPECT_NE(printLogicalPlan(*r.plan, opt).find("schema="), std::string::npos);
}

TEST(Printer, JoinChildrenPrintInOperandOrder) {
    auto r = runPipeline(
        "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id");
    ASSERT_TRUE(r.ok());
    const std::string out = printLogicalPlan(*r.plan);
    EXPECT_LT(out.find("users AS u"), out.find("orders AS o"));
}

// ------------------------------------------------------ estimates unset -----

TEST(Estimates, AreUnsetInMilestone3) {
    // Cost estimation is Milestone 6. The slots exist but must be empty —
    // "not estimated" is different from "estimated as zero".
    auto r = runPipeline("SELECT name FROM users WHERE age > 20");
    ASSERT_TRUE(r.ok());
    std::vector<const PlanNode*> stack{&r.root()};
    while (!stack.empty()) {
        const PlanNode* n = stack.back();
        stack.pop_back();
        EXPECT_FALSE(n->estimates.estimatedRows.has_value());
        EXPECT_FALSE(n->estimates.totalCost.has_value());
        EXPECT_FALSE(n->estimates.any());
        for (const auto& c : n->children) stack.push_back(c.get());
    }
}

// ------------------------------------ Milestone 4 regression tests -----------

TEST(Plan, OrderByNonSelectedColumnProducesValidPlan) {
    // Regression: Sort used to sit above Project, so sorting by a column the
    // query does not select referenced a column that no longer existed.
    auto r = runPipeline("SELECT name FROM users ORDER BY age");
    ASSERT_TRUE(r.ok()) << r.firstError();
    EXPECT_TRUE(validatePlan(*r.plan).empty());
    const auto& sort = *childAt(r.root(), 1);
    ASSERT_EQ(sort.op, L::LogicalSort);
    EXPECT_TRUE(isComputableFrom(*sort.sortKeys[0], childAt(r.root(), 2)->outputSchema));
}

TEST(Plan, OrderByAggregateResultIsValid) {
    auto r = runPipeline(
        "SELECT user_id, COUNT(*) FROM orders GROUP BY user_id ORDER BY COUNT(*) DESC");
    ASSERT_TRUE(r.ok()) << r.firstError();
    EXPECT_TRUE(validatePlan(*r.plan).empty());
}

TEST(Plan, EveryPlannedQueryValidates) {
    const char* queries[] = {
        "SELECT name FROM users",
        "SELECT name FROM users WHERE age > 20 ORDER BY city DESC LIMIT 3",
        "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id",
        "SELECT user_id, COUNT(*), SUM(amount) FROM orders GROUP BY user_id",
        "SELECT * FROM users u JOIN orders o ON u.id = o.user_id "
        "JOIN accounts a ON a.id = u.id WHERE a.balance > 1 ORDER BY o.amount",
    };
    for (const char* q : queries) {
        auto r = runPipeline(q);
        ASSERT_TRUE(r.ok()) << q << ": " << r.firstError();
        const auto problems = validatePlan(*r.plan);
        EXPECT_TRUE(problems.empty()) << q << ": " << problems[0];
    }
}
