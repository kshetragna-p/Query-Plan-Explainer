#pragma once
#include <algorithm>
#include <functional>
#include <string>
#include <vector>

#include "../support/plan_builder.hpp"
#include "../support/reference_evaluator.hpp"
#include "opt/optimizer.hpp"
#include "opt/rules/predicate_pushdown.hpp"
#include "opt/rules/projection_pruning.hpp"
#include "opt/predicate_utils.hpp"
#include "plan/plan_validator.hpp"
#include "cost/statistics_cost_estimator.hpp"
#include "stats/statistics.hpp"
#include "plan_helpers.hpp"

namespace qpe::test {

struct Optimized {
    PipelineResult     pipeline;
    OptimizationResult result;

    const PlanNode& before() const { return result.originalPlan->root(); }
    const PlanNode& after()  const { return result.optimizedPlan->root(); }
};

/// The full default pipeline: pushdown then pruning.
inline Optimized optimizeSql(const std::string& sql) {
    Optimized o;
    o.pipeline = runPipeline(sql);
    if (o.pipeline.ok()) o.result = Optimizer::withDefaultRules().optimize(*o.pipeline.plan);
    return o;
}

inline OptimizationResult optimizePlan(const LogicalPlan& plan) {
    return Optimizer::withDefaultRules().optimize(plan);
}

/// The same pipeline, but ranked by the REAL Milestone 6 cost model over supplied
/// statistics, so a test can check that statistics-driven join ordering is still
/// semantically correct.
///
/// `optimizeSql` above deliberately keeps the placeholder estimator: Milestone 5's
/// enumeration tests assert particular orders, and they are testing the enumeration
/// algorithm, not the cost model. Pinning them to a fixed, statistics-independent
/// ranking is what keeps them meaningful. This helper is the counterpart for tests
/// that are about the cost model.
inline Optimized optimizeSqlWithStatistics(const std::string& sql,
                                           std::shared_ptr<StatisticsCatalog> stats) {
    Optimized o;
    o.pipeline = runPipeline(sql);
    if (!o.pipeline.ok()) return o;
    auto estimator = std::make_shared<StatisticsCostEstimator>(std::move(stats));
    estimator->setRelationNames(
        CardinalityEstimator::collectRelationNames(o.pipeline.plan->root()));
    o.result = Optimizer::withDefaultRules(estimator).optimize(*o.pipeline.plan);
    return o;
}

/// One rule only, so a test can pin down that rule's behaviour without the other
/// rule's node insertions changing the shape it asserts on.
template <typename Rule>
inline Optimizer optimizerWith() {
    Optimizer o;
    o.addRule(std::make_unique<Rule>());
    return o;
}

inline Optimized pushdownOnly(const std::string& sql) {
    Optimized o;
    o.pipeline = runPipeline(sql);
    if (o.pipeline.ok()) {
        o.result = optimizerWith<PredicatePushdown>().optimize(*o.pipeline.plan);
    }
    return o;
}

inline OptimizationResult pushdownOnlyPlan(const LogicalPlan& plan) {
    return optimizerWith<PredicatePushdown>().optimize(plan);
}

inline Optimized pruningOnly(const std::string& sql) {
    Optimized o;
    o.pipeline = runPipeline(sql);
    if (o.pipeline.ok()) {
        o.result = optimizerWith<ProjectionPruning>().optimize(*o.pipeline.plan);
    }
    return o;
}

inline void forEachNode(const PlanNode& n, const std::function<void(const PlanNode&)>& f) {
    f(n);
    for (const auto& c : n.children) forEachNode(*c, f);
}

inline const PlanNode* findNode(const PlanNode& root, NodeId id) {
    const PlanNode* found = nullptr;
    forEachNode(root, [&](const PlanNode& n) { if (n.id == id) found = &n; });
    return found;
}

inline std::vector<const PlanNode*> findAll(const PlanNode& root, LogicalOperatorType op) {
    std::vector<const PlanNode*> out;
    forEachNode(root, [&](const PlanNode& n) { if (n.op == op) out.push_back(&n); });
    return out;
}

inline const PlanNode* scanFor(const PlanNode& root, const std::string& alias) {
    const PlanNode* found = nullptr;
    forEachNode(root, [&](const PlanNode& n) {
        if (n.op == LogicalOperatorType::LogicalScan && n.alias == alias) found = &n;
    });
    return found;
}

/// The node directly above `child`, or nullptr for the root.
inline const PlanNode* parentOf(const PlanNode& root, const PlanNode* child) {
    const PlanNode* found = nullptr;
    forEachNode(root, [&](const PlanNode& n) {
        for (const auto& c : n.children) if (c.get() == child) found = &n;
    });
    return found;
}

/// The Filter sitting directly above the scan of `alias`, or nullptr.
inline const PlanNode* filterAboveScan(const PlanNode& root, const std::string& alias) {
    const PlanNode* p = parentOf(root, scanFor(root, alias));
    return (p && p->op == LogicalOperatorType::LogicalFilter) ? p : nullptr;
}

/// Predicate of the filter directly above `alias`'s scan, or "<no filter>".
/// Tests use these instead of dereferencing filterAboveScan() directly, so a
/// wrong optimizer produces a readable failure rather than a null dereference
/// that kills the whole test binary.
inline std::string filterPredicateAbove(const PlanNode& root, const std::string& alias) {
    const PlanNode* f = filterAboveScan(root, alias);
    return f ? boundExpressionToString(*f->predicate) : "<no filter>";
}

inline size_t conjunctsAbove(const PlanNode& root, const std::string& alias) {
    const PlanNode* f = filterAboveScan(root, alias);
    return f ? splitConjuncts(*f->predicate).size() : 0;
}

inline NodeId filterIdAbove(const PlanNode& root, const std::string& alias) {
    const PlanNode* f = filterAboveScan(root, alias);
    return f ? f->id : 0;
}

/// Number of conjuncts in the topmost join's condition (0 if none).
inline size_t topJoinConjuncts(const PlanNode& root) {
    const auto joins = findAll(root, LogicalOperatorType::LogicalJoin);
    if (joins.empty() || !joins[0]->predicate) return 0;
    return splitConjuncts(*joins[0]->predicate).size();
}

inline std::string reasonFor(const OptimizationResult& r, const std::string& pred) {
    for (const auto& e : r.events) if (e.predicate == pred) return e.reason;
    return "<no event for " + pred + ">";
}

/// Every conjunct evaluated anywhere in the plan (filters + join conditions),
/// rendered and sorted. Pushdown must preserve this multiset exactly: no
/// predicate may be lost, duplicated, or altered — only relocated.
inline std::vector<std::string> allConjuncts(const PlanNode& root) {
    std::vector<std::string> out;
    forEachNode(root, [&](const PlanNode& n) {
        if ((n.op == LogicalOperatorType::LogicalFilter ||
             n.op == LogicalOperatorType::LogicalJoin) && n.predicate) {
            for (const auto& c : splitConjuncts(*n.predicate)) {
                out.push_back(boundExpressionToString(*c));
            }
        }
    });
    std::sort(out.begin(), out.end());
    return out;
}

/// Columns of the Project sitting directly above `alias`'s scan (the node
/// projection pruning inserts), or {} if there is none.
inline std::vector<std::string> prunedColumnsFor(const PlanNode& root, const std::string& alias) {
    const PlanNode* scan = scanFor(root, alias);
    for (const PlanNode* p = parentOf(root, scan); p != nullptr;
         p = parentOf(root, p)) {
        if (p->op == LogicalOperatorType::LogicalProject) return p->projectionNames;
        if (p->op != LogicalOperatorType::LogicalFilter) break;   // left the subtree
    }
    return {};
}

inline std::vector<std::string> events(const OptimizationResult& r, EventOutcome o) {
    std::vector<std::string> out;
    for (const auto& e : r.events) if (e.outcome == o) out.push_back(e.predicate);
    return out;
}

inline const OptimizationEvent* eventFor(const OptimizationResult& r, const std::string& pred) {
    for (const auto& e : r.events) if (e.predicate == pred) return &e;
    return nullptr;
}

/// Deterministic sample data for the three sample tables. Values are chosen so
/// joins match some rows but not all, and every filter keeps some rows.
inline Database sampleDatabase() {
    Database db;
    auto S = [](const char* s) { return Value(std::string(s)); };
    // users: id, name, email, age, city, active, created_at
    db["users"] = {
        {int64_t{1}, S("ann"),  S("a@x"), int64_t{25}, S("A"), true,  S("d1")},
        {int64_t{2}, S("bob"),  S("b@x"), int64_t{35}, S("B"), false, S("d2")},
        {int64_t{3}, S("cat"),  S("c@x"), int64_t{45}, S("A"), true,  S("d3")},
        {int64_t{4}, S("dan"),  S("d@x"), int64_t{55}, S("C"), true,  S("d4")},
        {int64_t{5}, S("eve"),  S("e@x"), int64_t{19}, S("B"), false, S("d5")},
    };
    // orders: id, user_id, amount, status, created_at, product_id
    db["orders"] = {
        {int64_t{10}, int64_t{1}, 50.0,  S("paid"),    S("d1"), int64_t{1}},
        {int64_t{11}, int64_t{1}, 150.0, S("paid"),    S("d2"), int64_t{2}},
        {int64_t{12}, int64_t{2}, 250.0, S("pending"), S("d3"), int64_t{2}},
        {int64_t{13}, int64_t{3}, 120.0, S("paid"),    S("d4"), int64_t{3}},
        {int64_t{14}, int64_t{3}, 80.0,  S("refund"),  S("d5"), int64_t{1}},
        {int64_t{15}, int64_t{4}, 300.0, S("paid"),    S("d6"), int64_t{4}},
        {int64_t{16}, int64_t{9}, 99.0,  S("paid"),    S("d7"), int64_t{2}},
    };
    // accounts: id, name, balance
    // products: id, name, price
    db["products"] = {
        {int64_t{1}, S("widget"), 9.5},
        {int64_t{2}, S("gadget"), 25.0},
        {int64_t{3}, S("gizmo"),  99.0},
        {int64_t{4}, S("doodad"), 1.5},
    };
    db["accounts"] = {
        {int64_t{1}, S("ann"), 10.0},
        {int64_t{2}, S("bob"), 0.0},
        {int64_t{3}, S("cat"), 99.5},
        {int64_t{4}, S("dan"), 5.0},
    };
    return db;
}

/// Execute both plans and demand identical rows in identical order.
inline ::testing::AssertionResult sameResults(const PlanNode& a, const PlanNode& b,
                                              const Database& db) {
    const auto ra = queryResult(a, db);
    const auto rb = queryResult(b, db);
    if (ra == rb) return ::testing::AssertionSuccess();
    return ::testing::AssertionFailure() << "results differ\n--- original ---\n"
                                         << rowsToString(ra) << "--- optimized ---\n"
                                         << rowsToString(rb);
}

}  // namespace qpe::test
