// Differential testing of predicate pushdown.
//
// For hundreds of randomly generated queries over randomly generated data:
//   1. run SQL through the full pipeline (lexer -> parser -> binder -> planner),
//   2. optimize with BOTH rules (pushdown then pruning),
//   3. EXECUTE both plans with the test-only reference evaluator,
//   4. demand identical rows (as a multiset).
//
// Why a multiset and not a sequence: joining in a different order legitimately
// changes the order a nested loop emits rows. SQL only promises an order when
// ORDER BY says so, so comparing sequences would make the ORACLE wrong rather
// than catch an optimizer bug. Multiset equality still catches every wrong filter
// placement, every dropped column and every lost predicate — the earlier
// milestones' mutants are all still killed by it.
//
// For the same reason the generator no longer emits LIMIT: without a total
// ordering, *which* rows an unordered LIMIT keeps is undefined in SQL, so the
// two plans could legally differ. LIMIT as a pushdown barrier stays covered by
// the hand-built plan tests in pushdown_test.cpp.
//
// Structural tests show a predicate landed where we intended. This shows the
// move preserved the query's meaning — including for combinations nobody
// thought to write a test for. Every run is seeded, so any failure reproduces.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <random>
#include <sstream>

#include "opt_helpers.hpp"
#include "physical/physical_planner.hpp"

using namespace qpe;
using namespace qpe::test;

namespace {

struct ColumnInfo { const char* name; DataType type; bool key = false; };
struct TableInfo  { const char* name; std::vector<ColumnInfo> columns; };

const std::vector<TableInfo>& tables() {
    static const std::vector<TableInfo> t = {
        {"users",    {{"id", DataType::Integer, true}, {"age", DataType::Integer},
                      {"city", DataType::String}, {"active", DataType::Boolean},
                      {"name", DataType::String}}},
        {"orders",   {{"id", DataType::Integer, true}, {"user_id", DataType::Integer, true},
                      {"amount", DataType::Float}, {"status", DataType::String}}},
        {"accounts", {{"id", DataType::Integer, true}, {"balance", DataType::Float},
                      {"name", DataType::String}}},
    };
    return t;
}

class Generator {
public:
    explicit Generator(uint32_t seed) : rng_(seed) {}

    int pick(int n) { return std::uniform_int_distribution<int>(0, n - 1)(rng_); }
    bool coin(int percent) { return pick(100) < percent; }

    // ---------------------------------------------------------------- data ---
    Database database() {
        Database db;
        auto S = [](std::string s) { return Value(std::move(s)); };
        const char* cities[]   = {"A", "B", "C"};
        const char* statuses[] = {"paid", "pending", "refund"};
        const char* names[]    = {"ann", "bob", "cat", "dan"};
        for (int i = 0, n = 5 + pick(6); i < n; ++i) {
            db["users"].push_back({int64_t{1 + pick(6)}, S(names[pick(4)]), S("e"),
                                   int64_t{18 + pick(50)}, S(cities[pick(3)]), coin(50), S("d")});
        }
        for (int i = 0, n = 6 + pick(9); i < n; ++i) {
            db["orders"].push_back({int64_t{1 + pick(6)}, int64_t{1 + pick(6)},
                                    static_cast<double>(pick(300)) + 0.5,
                                    S(statuses[pick(3)]), S("d")});
        }
        for (int i = 0, n = 4 + pick(5); i < n; ++i) {
            db["accounts"].push_back({int64_t{1 + pick(6)}, S(names[pick(4)]),
                                      static_cast<double>(pick(100))});
        }
        return db;
    }

    // --------------------------------------------------------------- query ---
    std::string query(bool& grouped) {
        // 1..4 relations. Going to 4 exercises 4-table subset DP (81 splits) and
        // makes reordered, non-empty queries common enough to be a real oracle.
        const int n = 1 + pick(4);
        aliases_.clear();
        tableIdx_.clear();
        for (int i = 0; i < n; ++i) {
            tableIdx_.push_back(pick(static_cast<int>(tables().size())));   // self-joins allowed
            aliases_.push_back("t" + std::to_string(i));
        }

        std::ostringstream from;
        from << " FROM " << tables()[tableIdx_[0]].name << " " << aliases_[0];
        for (int i = 1; i < n; ++i) {
            from << " JOIN " << tables()[tableIdx_[i]].name << " " << aliases_[i] << " ON "
                 << keyColumn(i) << " = " << keyColumn(pick(i));
            if (coin(40)) from << " AND " << atom(pick(i + 1), i + 1);
        }

        std::string where;
        if (coin(90)) where = " WHERE " + boolExpr(1 + pick(2), n);

        grouped = coin(20);
        if (grouped) {
            const std::string key = anyColumn(pick(n));
            std::string sql = "SELECT " + key + ", COUNT(*)" + from.str() + where +
                              " GROUP BY " + key;
            if (coin(50)) sql += " ORDER BY " + key;
            return sql;
        }

        std::ostringstream select;
        select << "SELECT ";
        for (int i = 0, k = 1 + pick(3); i < k; ++i) {
            if (i) select << ", ";
            select << (coin(20) ? intColumn(pick(n)) + " + 1" : anyColumn(pick(n)));
        }
        std::string sql = select.str() + from.str() + where;
        if (coin(40)) sql += " ORDER BY " + anyColumn(pick(n)) + (coin(50) ? " DESC" : "");
        return sql;
    }

private:
    std::string col(int rel, const ColumnInfo& c) { return aliases_[rel] + "." + c.name; }

    std::string anyColumn(int rel) {
        const auto& cols = tables()[tableIdx_[rel]].columns;
        return col(rel, cols[pick(static_cast<int>(cols.size()))]);
    }

    std::string columnOfType(int rel, DataType t) {
        std::vector<const ColumnInfo*> match;
        for (const auto& c : tables()[tableIdx_[rel]].columns) if (c.type == t) match.push_back(&c);
        if (match.empty()) return {};
        return col(rel, *match[pick(static_cast<int>(match.size()))]);
    }

    std::string intColumn(int rel) { return columnOfType(rel, DataType::Integer); }

    /// A join-key column. All keys share the domain 1..6, so equi-joins on them
    /// actually match rows; joining unrelated integers almost never would.
    std::string keyColumn(int rel) {
        std::vector<const ColumnInfo*> keys;
        for (const auto& c : tables()[tableIdx_[rel]].columns) if (c.key) keys.push_back(&c);
        return col(rel, *keys[pick(static_cast<int>(keys.size()))]);
    }

    static const char* cmp(int i) {
        static const char* ops[] = {"=", "!=", "<", ">", "<=", ">="};
        return ops[i];
    }

    /// A single comparison over the first `visible` relations.
    std::string atom(int rel, int visible) {
        switch (pick(5)) {
            case 0: {   // cross-relation comparison: the case that must not reach a scan
                const int other = pick(visible);
                return intColumn(rel) + " " + cmp(pick(6)) + " " + intColumn(other);
            }
            case 1: {
                const std::string f = columnOfType(rel, DataType::Float);
                if (!f.empty()) return f + " " + cmp(2 + pick(4)) + " " + std::to_string(pick(300));
                break;
            }
            case 2: {
                const std::string s = columnOfType(rel, DataType::String);
                if (!s.empty()) {
                    static const char* vals[] = {"'A'", "'B'", "'paid'", "'ann'", "'refund'"};
                    return s + (coin(50) ? " = " : " != ") + vals[pick(5)];
                }
                break;
            }
            case 3: {
                const std::string b = columnOfType(rel, DataType::Boolean);
                if (!b.empty()) return b + (coin(50) ? " = TRUE" : " = FALSE");
                break;
            }
            default: break;
        }
        return intColumn(rel) + " " + cmp(pick(6)) + " " + std::to_string(pick(60));
    }

    std::string boolExpr(int depth, int visible) {
        if (depth == 0 || coin(30)) return atom(pick(visible), visible);
        switch (pick(5)) {
            case 0:
            case 1:  return "(" + boolExpr(depth - 1, visible) + " OR " + boolExpr(depth - 1, visible) + ")";
            case 2:  return "NOT (" + boolExpr(depth - 1, visible) + ")";
            default: return boolExpr(depth - 1, visible) + " AND " + boolExpr(depth - 1, visible);
        }
    }

    std::mt19937             rng_;
    std::vector<std::string> aliases_;
    std::vector<int>         tableIdx_;
};

struct Stats { int queries = 0, moved = 0, merged = 0, blocked = 0, grouped = 0, rows = 0, nonEmpty = 0, movedNonEmpty = 0, pruned = 0, prunedNonEmpty = 0,
                     reordered = 0, reorderedNonEmpty = 0; };

}  // namespace

TEST(PushdownProperty, OptimizedPlansReturnIdenticalResults) {
    constexpr uint32_t kQueries = 1500;
    Stats stats;

    for (uint32_t seed = 1; seed <= kQueries; ++seed) {
        Generator gen(seed);
        const Database db = gen.database();
        bool grouped = false;
        const std::string sql = gen.query(grouped);
        SCOPED_TRACE("seed " + std::to_string(seed) + ": " + sql);

        auto o = optimizeSql(sql);
        ASSERT_TRUE(o.pipeline.ok()) << "generator produced invalid SQL: " << o.pipeline.firstError();

        // Well-formed, converged, nothing lost.
        ASSERT_FALSE(o.result.fellBack) << o.result.validationErrors.at(0);
        ASSERT_TRUE(o.result.reachedFixpoint);
        ASSERT_LE(o.result.passes, 2);
        ASSERT_EQ(allConjuncts(o.before()), allConjuncts(o.after()));
        ASSERT_EQ(o.before().outputSchema.toString(), o.after().outputSchema.toString());

        // THE property: the same rows come out, as a multiset.
        auto before = queryResult(o.before(), db);
        auto after  = queryResult(o.after(), db);
        ASSERT_EQ(before.size(), after.size())
            << "row count changed\n--- original ---\n" << rowsToString(before)
            << "--- optimized ---\n" << rowsToString(after)
            << printLogicalPlan(o.before()) << printLogicalPlan(o.after());
        std::sort(before.begin(), before.end());
        std::sort(after.begin(), after.end());
        ASSERT_EQ(before, after) << "\n--- original (sorted) ---\n" << rowsToString(before)
                                 << "--- optimized (sorted) ---\n" << rowsToString(after)
                                 << printLogicalPlan(o.before()) << printLogicalPlan(o.after());

        // Idempotent.
        const auto again = optimizePlan(*o.result.optimizedPlan);
        ASSERT_EQ(printLogicalPlan(o.after()), printLogicalPlan(again.optimizedPlan->root()));

        stats.queries++;
        stats.rows    += static_cast<int>(before.size());
        stats.grouped += grouped ? 1 : 0;
        if (!before.empty()) stats.nonEmpty++;
        if (!before.empty() && (o.result.count(EventOutcome::Pushed) +
                                o.result.count(EventOutcome::MergedIntoJoin)) > 0) {
            stats.movedNonEmpty++;
        }
        if (o.result.count(EventOutcome::Pushed) > 0)         stats.moved++;
        if (o.result.count(EventOutcome::MergedIntoJoin) > 0) stats.merged++;
        if (o.result.count(EventOutcome::Blocked) > 0)        stats.blocked++;
        if (o.result.count(EventOutcome::JoinReordered) > 0) {
            stats.reordered++;
            if (!before.empty()) stats.reorderedNonEmpty++;
        }
        if (o.result.count(EventOutcome::ColumnsPruned) > 0) {
            stats.pruned++;
            if (!before.empty()) stats.prunedNonEmpty++;
        }
    }

    // Guard against a vacuous pass: the generator must actually exercise the rule.
    EXPECT_GT(stats.moved,  kQueries / 3) << "too few queries had anything pushed";
    EXPECT_GT(stats.merged, kQueries / 10) << "too few cross-relation predicates";
    EXPECT_GT(stats.rows, static_cast<int>(kQueries)) << "results mostly empty — weak test";
    // Only a query that was rewritten AND returns rows can expose a wrong
    // rewrite. Demand that a substantial share of the corpus is like that.
    EXPECT_GT(stats.movedNonEmpty, static_cast<int>(kQueries) * 3 / 10)
        << "too few queries both rewritten and non-empty — the test would be weak";
    // The evaluator drops non-projected columns, so a pruning bug shows up as a
    // failed column lookup — but only on queries that were actually pruned.
    EXPECT_GT(stats.prunedNonEmpty, static_cast<int>(kQueries) / 10)
        << "too few pruned queries with rows — pruning would be under-tested";
    // Join reordering is the rewrite most able to change results silently, so the
    // corpus must actually contain reordered, non-empty queries.
    EXPECT_GT(stats.reorderedNonEmpty, static_cast<int>(kQueries) / 20)
        << "too few reordered queries with rows — reordering would be under-tested";

    std::cout << "[ property ] " << stats.queries << " queries, " << stats.moved
              << " with pushes, " << stats.merged << " with join-condition merges, "
              << stats.grouped << " grouped, " << stats.rows << " result rows compared, "
              << stats.nonEmpty << " non-empty results, " << stats.movedNonEmpty
              << " non-empty AND rewritten, " << stats.pruned << " with columns pruned ("
              << stats.prunedNonEmpty << " of them non-empty), " << stats.reordered
              << " with joins reordered (" << stats.reorderedNonEmpty << " non-empty)\n";
}

// The same differential property, but with join order chosen by the REAL cost
// model over supplied statistics.
//
// Why this needs its own run rather than replacing the one above: the two tests
// check different things. The first pins the enumeration algorithm to a fixed,
// statistics-independent ranking so that a change in the *cost model* cannot
// silently alter what the *enumerator* tests assert. This one checks the thing the
// first cannot — that the orders a real cost model prefers are also correct.
//
// Statistics are generated per seed from the actual fixture data, so the estimates
// are about the rows the reference evaluator will really see. That matters: it is
// what makes the chosen orders vary across seeds instead of converging on one shape.
TEST(CostModelProperty, PlansChosenByTheRealCostModelReturnIdenticalResults) {
    constexpr uint32_t kQueries = 600;
    int queries = 0, reordered = 0, reorderedNonEmpty = 0, rows = 0, nonEmpty = 0;
    int hashChosen = 0, nestedLoopChosen = 0, physicalDecisions = 0;

    for (uint32_t seed = 1; seed <= kQueries; ++seed) {
        Generator gen(seed);
        const Database db = gen.database();
        bool grouped = false;
        const std::string sql = gen.query(grouped);
        SCOPED_TRACE("seed " + std::to_string(seed) + ": " + sql);

        // Statistics derived from the generated data, so the estimates describe the
        // rows the evaluator will actually produce.
        DatabaseStatistics ds;
        for (const auto& [table, tableRows] : db) {
            TableStatistics t;
            t.rowCount = static_cast<double>(tableRows.size());
            ds.tables[table] = std::move(t);
        }
        auto stats = std::make_shared<InMemoryStatisticsCatalog>(std::move(ds), "generated");

        auto o = optimizeSqlWithStatistics(sql, stats);
        ASSERT_TRUE(o.pipeline.ok()) << o.pipeline.firstError();
        ASSERT_FALSE(o.result.fellBack) << o.result.validationErrors.at(0);
        ASSERT_TRUE(o.result.reachedFixpoint);
        ASSERT_TRUE(o.result.costEstimatesAreReal);
        ASSERT_EQ(allConjuncts(o.before()), allConjuncts(o.after()));
        ASSERT_EQ(o.before().outputSchema.toString(), o.after().outputSchema.toString());

        auto before = queryResult(o.before(), db);
        auto after  = queryResult(o.after(), db);
        ASSERT_EQ(before.size(), after.size())
            << "row count changed\n--- original ---\n" << rowsToString(before)
            << "--- optimized ---\n" << rowsToString(after)
            << printLogicalPlan(o.before()) << printLogicalPlan(o.after());
        std::sort(before.begin(), before.end());
        std::sort(after.begin(), after.end());
        ASSERT_EQ(before, after) << "\n--- original (sorted) ---\n" << rowsToString(before)
                                 << "--- optimized (sorted) ---\n" << rowsToString(after)
                                 << printLogicalPlan(o.before()) << printLogicalPlan(o.after());

        // Physical planning must also succeed on every one of these plans, and its
        // choices must be costed rather than arbitrary.
        auto estimator = std::make_shared<StatisticsCostEstimator>(stats);
        estimator->setRelationNames(
            CardinalityEstimator::collectRelationNames(o.result.optimizedPlan->root()));
        PhysicalPlanner planner(*estimator);
        PhysicalPlanner::Result physical = planner.plan(*o.result.optimizedPlan);
        ASSERT_NE(physical.plan, nullptr);

        std::function<void(const PhysicalNode&)> checkNode = [&](const PhysicalNode& n) {
            EXPECT_TRUE(std::isfinite(n.cost.total)) << n.label();
            EXPECT_GE(n.cost.total, 0.0) << n.label();
            EXPECT_LE(n.cost.startup, n.cost.total + 1e-6) << n.label();
            EXPECT_GE(n.cardinality.rows, 1.0) << n.label();
            for (const auto& c : n.children) {
                EXPECT_GE(n.cost.total, c->cost.total) << n.label();
            }
            if (n.op == PhysicalOperatorType::PhysicalHashJoin) hashChosen++;
            if (n.op == PhysicalOperatorType::PhysicalNestedLoopJoin) nestedLoopChosen++;
            for (const auto& c : n.children) checkNode(*c);
        };
        checkNode(physical.plan->root());
        physicalDecisions += static_cast<int>(physical.events.size());

        queries++;
        rows += static_cast<int>(before.size());
        if (!before.empty()) nonEmpty++;
        if (o.result.count(EventOutcome::JoinReordered) > 0) {
            reordered++;
            if (!before.empty()) reorderedNonEmpty++;
        }
    }

    // Non-vacuity: the real cost model must actually be reordering things, and the
    // physical planner must be making real decisions in both directions. If only
    // one join algorithm ever won, this test would prove much less than it looks
    // like it does.
    EXPECT_GT(reorderedNonEmpty, static_cast<int>(kQueries) / 50)
        << "too few reordered, non-empty queries under the real cost model";
    EXPECT_GT(physicalDecisions, static_cast<int>(kQueries) / 2)
        << "too few physical operator decisions";
    EXPECT_GT(hashChosen, 0) << "hash join never selected";
    EXPECT_GT(nestedLoopChosen, 0) << "nested loop join never selected";

    std::cout << "[ property ] " << queries << " queries under the real cost model, "
              << rows << " result rows compared, " << nonEmpty << " non-empty, "
              << reordered << " reordered (" << reorderedNonEmpty << " non-empty), "
              << physicalDecisions << " physical operator decisions ("
              << hashChosen << " hash joins, " << nestedLoopChosen
              << " nested loop joins selected)\n";
}
