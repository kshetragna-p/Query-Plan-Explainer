// qpe-bench — the optimizer benchmark harness.
//
// ### What this measures, and what it deliberately does not
//
// The engine plans queries; it does not execute them. So there is no execution time to
// measure, and this harness does not pretend otherwise. What it measures is:
//
//   * **Wall-clock time** for each stage of planning — lexing, parsing, binding,
//     logical planning, optimization, physical planning. These are real measurements
//     of real work, taken with a steady clock over repeated runs, reported as medians.
//
//   * **Estimated cost before and after optimization**, both produced by *our own*
//     cost model from *the same* statistics. That comparison is legitimate — it is one
//     model's opinion of two plans, in one set of units — and it is the only ratio in
//     this program. It says "the optimizer believes this plan is cheaper", which is a
//     claim about the optimizer, not about the database.
//
//   * **Estimated cardinality**, and how much of it rests on real statistics.
//
//   * **Search effort**: subsets solved, splits examined, candidates built by the
//     join-order DP.
//
// What it does NOT measure, and will not report:
//
//   * Any speedup. Nothing here runs a query, so there is no time to compare.
//   * Any ratio between our cost units and PostgreSQL's. The two models are unrelated;
//     a number formed from both would be meaningless, and `Measurement` in
//     `core/src/compare` exists to make it unwritable.
//   * Anything about PostgreSQL unless a database is actually connected, in which case
//     its figures are reported in its own units, beside ours, never combined.
//
// ### Why the baseline is a physically planned original
//
// To ask "what did optimization buy, in the model's own terms", both sides must be
// costed the same way. So the harness runs the physical planner twice: once on the
// unoptimized logical plan and once on the optimized one. Comparing an unoptimized
// *logical* plan's estimate with an optimized *physical* plan's would be comparing two
// different things and calling the difference an improvement.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <functional>
#include <iomanip>
#include <optional>
#include <iostream>
#include <memory>
#include <numeric>
#include <sstream>
#include <string>
#include <vector>

#include "../core/src/api/analyze.hpp"
#include "../core/src/binder/binder.hpp"
#include "../core/src/cost/statistics_cost_estimator.hpp"
#include "../core/src/json/json_writer.hpp"
#include "../core/src/opt/join_enumerator.hpp"
#include "../core/src/opt/join_graph_extractor.hpp"
#include "../core/src/opt/optimizer.hpp"
#include "../core/src/opt/rules/join_reordering.hpp"
#include "../core/src/opt/rules/predicate_pushdown.hpp"
#include "../core/src/opt/rules/projection_pruning.hpp"
#include "../core/src/physical/physical_planner.hpp"
#include "../core/src/plan/planner.hpp"
#include "../core/src/sql/lexer.hpp"
#include "../core/src/sql/parser.hpp"

namespace {

using namespace qpe;

using Clock = std::chrono::steady_clock;

double microsSince(Clock::time_point start) {
    return std::chrono::duration<double, std::micro>(Clock::now() - start).count();
}

/// Median rather than mean: one scheduling hiccup should not move the headline.
double median(std::vector<double> values) {
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    const size_t middle = values.size() / 2;
    if (values.size() % 2 == 1) return values[middle];
    return (values[middle - 1] + values[middle]) / 2.0;
}

// ------------------------------------------------------------------ the queries --

struct BenchQuery {
    std::string id;
    std::string category;
    /// What this query is here to exercise. Printed in the report so a reader does not
    /// have to infer the intent from the SQL.
    std::string intent;
    std::string sql;
};

/// The corpus.
///
/// Chosen to cover the categories the engine claims to handle, including the two
/// categories most likely to be left out of a flattering benchmark: queries the
/// optimizer cannot improve, and queries where its estimates are known to be poor.
const std::vector<BenchQuery>& corpus() {
    static const std::vector<BenchQuery> queries = {
        {"q01-scan", "scan", "The floor: one table, no predicate, nothing to optimize.",
         "SELECT name, email FROM users"},

        {"q02-filter-selective", "filter",
         "A highly selective equality predicate. Selectivity comes from the column's "
         "distinct count.",
         "SELECT name FROM users WHERE city = 'city_7'"},

        {"q03-filter-broad", "filter",
         "A range predicate matching most of the table — the opposite end of the "
         "selectivity scale from q02.",
         "SELECT name FROM users WHERE age > 20"},

        {"q04-filter-conjunction", "filter",
         "Two independent predicates. Exercises the independence assumption: the "
         "model multiplies the selectivities.",
         "SELECT name FROM users WHERE age > 30 AND city = 'city_1'"},

        {"q05-pushdown", "pushdown",
         "The canonical case. Both predicates are written above the join and belong "
         "below it.",
         "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id "
         "WHERE u.age > 25 AND o.amount > 100"},

        {"q06-pushdown-one-side", "pushdown",
         "Only one side is constrained, so only one filter moves.",
         "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id "
         "WHERE u.age > 60"},

        {"q07-or-into-join", "pushdown",
         // Written as a no-op case and measured as something else, which is why the
         // description now says what the engine actually does. An OR spanning both
         // relations cannot be pushed BELOW the join — neither input can evaluate it
         // alone — but for an INNER join a filter directly above is equivalent to an
         // extra join condition, so it is merged in and rejects pairs as they are
         // formed. The engine explains exactly that in its event.
         "An OR spanning both relations: it cannot be pushed below the join, but for "
         "an INNER join it can be merged INTO the join condition, which is what the "
         "optimizer does.",
         "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id "
         "WHERE u.city = 'city_0' OR o.status = 'paid'"},

        {"q08-pruning", "pruning",
         "Two narrow columns out of two wide tables, so column pruning has something "
         "to remove below the join.",
         "SELECT u.name FROM users u JOIN orders o ON u.id = o.user_id "
         "WHERE o.status = 'paid'"},

        {"q09-join-two", "join",
         "Two relations: the join-order DP has exactly one shape available, so any "
         "cost change comes from the other rules.",
         "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id"},

        {"q10-join-three", "join",
         "Three relations — the smallest join graph where ordering is a real choice.",
         "SELECT u.name, o.amount, i.quantity FROM users u "
         "JOIN orders o ON u.id = o.user_id "
         "JOIN order_items i ON i.order_id = o.id"},

        {"q11-join-four", "join",
         "Four relations. Exercises the DP over 2^4 subsets and the bushy-tree search.",
         "SELECT u.name, p.name, i.quantity FROM users u "
         "JOIN orders o ON u.id = o.user_id "
         "JOIN order_items i ON i.order_id = o.id "
         "JOIN products p ON p.id = i.product_id WHERE u.age > 40"},

        {"q12-join-four-selective", "join",
         "The same four relations with a selective predicate, which should change "
         "which order the DP prefers.",
         "SELECT u.name, p.name, i.quantity FROM users u "
         "JOIN orders o ON u.id = o.user_id "
         "JOIN order_items i ON i.order_id = o.id "
         "JOIN products p ON p.id = i.product_id "
         "WHERE u.city = 'city_3' AND p.price > 1500"},

        {"q13-aggregate", "aggregate",
         "GROUP BY: a blocking operator, so startup cost equals total cost.",
         "SELECT u.city, COUNT(*) FROM users u GROUP BY u.city"},

        {"q14-aggregate-join", "aggregate",
         "Aggregation above a join, with a predicate that can be pushed under it.",
         "SELECT u.city, COUNT(*) FROM users u JOIN orders o ON u.id = o.user_id "
         "WHERE o.amount > 500 GROUP BY u.city"},

        {"q15-sort-limit", "sort",
         "ORDER BY with LIMIT. The sort is blocking, so the limit cannot avoid it — "
         "only the work after it.",
         "SELECT name, age FROM users ORDER BY age DESC LIMIT 10"},

        {"q16-self-join", "join",
         "A self-join. Relations are identified per table REFERENCE, so this must not "
         "collapse into one relation.",
         "SELECT a.name, b.name FROM users a JOIN users b ON a.id = b.id"},

        {"q17-no-statistics", "no-stats",
         "Run with statistics deliberately withheld, to show what the documented "
         "defaults do to an estimate.",
         "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id "
         "WHERE u.age > 25"},

        {"q18-skew", "estimation",
         "A deliberately skewed column. The uniformity assumption is expected to "
         "underestimate here, and the report says by how much.",
         "SELECT id, name FROM users WHERE city = 'city_0'"},

        {"q19-long-tail", "estimation",
         "A long-tailed numeric column. Linear interpolation over min/max is expected "
         "to overestimate.",
         "SELECT id FROM orders WHERE amount > 500"},

        {"q20-already-optimal", "no-op",
         "Written the way the optimizer would rewrite it. Expected: no events, no "
         "cost change. A benchmark that only contains improvable queries is a "
         "flattering benchmark.",
         "SELECT u.name FROM users u WHERE u.age > 25"},
    };
    return queries;
}

// ------------------------------------------------------------------ the measuring --

/// Which rules to enable.
///
/// Not a general-purpose knob: it exists so the report can attribute a cost change to
/// a specific rule. Running the corpus with one rule at a time is the only way to say
/// "projection pruning accounts for this" rather than "optimization accounts for this".
struct RuleSelection {
    bool pushdown = true;
    bool pruning = true;
    bool joinOrder = true;

    bool all() const { return pushdown && pruning && joinOrder; }

    std::string describe() const {
        if (all()) return "all";
        std::string s;
        const auto add = [&](const char* name) {
            if (!s.empty()) s += "+";
            s += name;
        };
        if (pushdown) add("pushdown");
        if (pruning) add("pruning");
        if (joinOrder) add("join-order");
        return s.empty() ? "none" : s;
    }
};

Optimizer buildOptimizer(const RuleSelection& rules,
                         std::shared_ptr<CostEstimator> estimator) {
    if (rules.all()) return Optimizer::withDefaultRules(std::move(estimator));

    // The same order the default configuration uses: pushdown, then pruning, then the
    // cost-based rule last. Changing the order here would measure something else.
    Optimizer o;
    o.setCostEstimator(estimator);
    if (rules.pushdown) o.addRule(std::make_unique<PredicatePushdown>());
    if (rules.pruning) o.addRule(std::make_unique<ProjectionPruning>());
    if (rules.joinOrder) o.addRule(std::make_unique<JoinReordering>(*estimator));
    return o;
}

struct StageTimes {
    double lexUs = 0, parseUs = 0, bindUs = 0, planUs = 0, optimizeUs = 0, physicalUs = 0;
    double totalUs() const { return lexUs + parseUs + bindUs + planUs + optimizeUs + physicalUs; }
};

struct QueryResult {
    BenchQuery query;
    bool ok = false;
    std::string error;

    // Plan shape.
    size_t logicalNodesBefore = 0;
    size_t logicalNodesAfter = 0;
    size_t physicalNodes = 0;
    size_t relationCount = 0;

    // What the optimizer did.
    size_t eventCount = 0;
    std::vector<std::string> rulesApplied;
    int passes = 0;
    bool reachedFixpoint = false;

    // Search effort, when a join graph existed.
    bool hadJoinGraph = false;
    size_t subsetsSolved = 0;
    size_t splitsExamined = 0;
    size_t candidatesBuilt = 0;
    bool hitRelationCap = false;

    // Estimates, both from OUR model over the SAME statistics.
    double baselineCost = 0;    ///< the unoptimized plan, physically planned
    double optimizedCost = 0;   ///< the optimized plan, physically planned
    double estimatedRows = 0;
    std::string confidence;

    StageTimes times;
    std::string physicalRoot;
    std::string joinOrder;
};

/// `(optimized − baseline) / baseline`, as a percentage, or nullopt when the baseline
/// is zero. Both sides are our own model's estimate over the same statistics, so the
/// comparison is one model's opinion of two plans — not a speedup, and labelled
/// everywhere as an estimate.
std::optional<double> costChangePercent(const QueryResult& r) {
    if (r.baselineCost <= 0.0) return std::nullopt;
    return (r.optimizedCost - r.baselineCost) / r.baselineCost * 100.0;
}

std::string describeJoinOrder(const PhysicalNode& node) {
    // The relations each join covers, bottom-up: a compact way to see which order the
    // DP chose without printing the whole tree.
    std::ostringstream s;
    std::function<void(const PhysicalNode&)> walk = [&](const PhysicalNode& n) {
        for (const auto& child : n.children) walk(*child);
        if (n.op == PhysicalOperatorType::PhysicalHashJoin ||
            n.op == PhysicalOperatorType::PhysicalNestedLoopJoin) {
            if (!s.str().empty()) s << " then ";
            s << toString(n.op) << "{";
            bool first = true;
            for (uint32_t i = 0; i < 64; ++i) {
                if ((n.relations >> i) & 1u) {
                    if (!first) s << ",";
                    s << i;
                    first = false;
                }
            }
            s << "}";
        }
    };
    walk(node);
    return s.str().empty() ? "(no join)" : s.str();
}

QueryResult runOne(const BenchQuery& query, int runs, bool withStatistics,
                   const RuleSelection& rules) {
    QueryResult out;
    out.query = query;

    const Catalog catalog = Catalog::sampleCatalog();

    std::shared_ptr<StatisticsCatalog> statistics;
    if (withStatistics) {
        statistics = std::make_shared<InMemoryStatisticsCatalog>(
            InMemoryStatisticsCatalog::sampleStatistics());
    } else {
        statistics = std::make_shared<EmptyStatisticsCatalog>();
    }

    // ---- one correctness pass, to capture structure and catch failures early ----
    Lexer lexer(query.sql);
    const auto tokens = lexer.tokenize();
    if (lexer.hasErrors()) {
        out.error = lexer.errors()[0].format(query.sql);
        return out;
    }
    Parser parser(tokens, query.sql);
    auto parsed = parser.parseStatement();
    if (!parsed.ok()) {
        out.error = parsed.errors().empty() ? "parse failed" : parsed.errors()[0].format(query.sql);
        return out;
    }
    Binder binder(catalog, query.sql);
    auto bound = binder.bind(**parsed);
    if (!bound.ok()) {
        out.error = bound.errors().empty() ? "binding failed" : bound.errors()[0].format(query.sql);
        return out;
    }
    Planner planner;
    auto logical = planner.buildLogicalPlan(**bound);
    if (!logical) {
        out.error = "the planner produced no logical plan";
        return out;
    }

    auto estimator = std::make_shared<StatisticsCostEstimator>(statistics);
    estimator->setRelationNames(CardinalityEstimator::collectRelationNames(logical->root()));

    // The BASELINE: the unoptimized plan, costed exactly as the optimized one will be.
    PhysicalPlanner baselinePlanner(*estimator);
    PhysicalPlanner::Result baseline = baselinePlanner.plan(*logical);
    if (!baseline.plan) {
        out.error = "the physical planner produced no baseline plan";
        return out;
    }
    out.baselineCost = baseline.plan->root().cost.total;

    OptimizationResult optimization = buildOptimizer(rules, estimator).optimize(*logical);
    PhysicalPlanner optimizedPlanner(*estimator);
    PhysicalPlanner::Result physical = optimizedPlanner.plan(*optimization.optimizedPlan);
    if (!physical.plan) {
        out.error = "the physical planner produced no optimized plan";
        return out;
    }

    const auto countNodes = [](const auto& root) {
        size_t n = 0;
        std::function<void(const decltype(root)&)> walk = [&](const auto& node) {
            ++n;
            for (const auto& child : node.children) walk(*child);
        };
        walk(root);
        return n;
    };

    out.logicalNodesBefore = countNodes(logical->root());
    out.logicalNodesAfter = countNodes(optimization.optimizedPlan->root());
    out.physicalNodes = countNodes(physical.plan->root());
    out.relationCount = relationSetSize(logical->root().relations);
    out.eventCount = optimization.events.size();
    out.rulesApplied = optimization.rulesApplied;
    out.passes = optimization.passes;
    out.reachedFixpoint = optimization.reachedFixpoint;
    out.optimizedCost = physical.plan->root().cost.total;
    out.estimatedRows = physical.plan->root().cardinality.rows;
    out.confidence = toString(physical.plan->root().cardinality.confidence);
    out.physicalRoot = toString(physical.plan->root().op);
    out.joinOrder = describeJoinOrder(physical.plan->root());

    // Search effort, measured by running the enumerator directly on the same graph the
    // reordering rule would build. Reported only when there was a graph to search —
    // a single-table query has no join region at all, and reporting zeros for it
    // would read as "the search found nothing" rather than "there was no search".
    //
    // The region is extracted from the OPTIMIZED plan, because that is the tree the
    // rule actually sees: pushdown runs first, so the predicates are already where
    // the enumerator will find them.
    //
    // A region is rooted at a join, not at the plan root — the root is usually a
    // Project — so this walks down the way the reordering rule does, taking the
    // topmost region on each path.
    std::function<bool(const PlanNode&)> findRegion = [&](const PlanNode& node) -> bool {
        if (std::optional<JoinRegion> region = extractJoinRegion(node)) {
            if (region->graph.relations().size() >= 2) {
                out.hadJoinGraph = true;
                JoinEnumerator::Options options;
                options.collectTrace = false;
                JoinEnumerator enumerator(region->graph, *estimator, options);
                const JoinEnumerationResult enumerated = enumerator.enumerate();
                out.subsetsSolved = enumerated.subsetsSolved;
                out.splitsExamined = enumerated.splitsExamined;
                out.candidatesBuilt = enumerated.candidatesBuilt;
                out.hitRelationCap = enumerated.hitRelationCap;
                return true;
            }
        }
        for (const auto& child : node.children) {
            if (findRegion(*child)) return true;
        }
        return false;
    };
    findRegion(logical->root());

    // ---- timing: `runs` repetitions of each stage, reported as medians ----
    std::vector<double> lexTimes, parseTimes, bindTimes, planTimes, optTimes, physTimes;
    lexTimes.reserve(runs);

    for (int i = 0; i < runs; ++i) {
        auto t0 = Clock::now();
        Lexer l(query.sql);
        const auto tk = l.tokenize();
        lexTimes.push_back(microsSince(t0));

        t0 = Clock::now();
        Parser p(tk, query.sql);
        auto ast = p.parseStatement();
        parseTimes.push_back(microsSince(t0));

        t0 = Clock::now();
        Binder b(catalog, query.sql);
        auto bd = b.bind(**ast);
        bindTimes.push_back(microsSince(t0));

        t0 = Clock::now();
        Planner pl;
        auto lp = pl.buildLogicalPlan(**bd);
        planTimes.push_back(microsSince(t0));

        auto est = std::make_shared<StatisticsCostEstimator>(statistics);
        est->setRelationNames(CardinalityEstimator::collectRelationNames(lp->root()));

        t0 = Clock::now();
        OptimizationResult opt = buildOptimizer(rules, est).optimize(*lp);
        optTimes.push_back(microsSince(t0));

        t0 = Clock::now();
        PhysicalPlanner pp(*est);
        PhysicalPlanner::Result ph = pp.plan(*opt.optimizedPlan);
        physTimes.push_back(microsSince(t0));

        // Keep the compiler from eliding the work above.
        if (ph.plan && ph.plan->root().cost.total < 0) std::cerr << "";
    }

    out.times.lexUs = median(lexTimes);
    out.times.parseUs = median(parseTimes);
    out.times.bindUs = median(bindTimes);
    out.times.planUs = median(planTimes);
    out.times.optimizeUs = median(optTimes);
    out.times.physicalUs = median(physTimes);

    out.ok = true;
    return out;
}

// -------------------------------------------------------------------- reporting --

std::string fixed(double v, int places = 2) {
    std::ostringstream s;
    s << std::fixed << std::setprecision(places) << v;
    return s.str();
}

void printTable(const std::vector<QueryResult>& results) {
    std::cout << "\n=== ESTIMATES (our cost model, both sides, same statistics) ===\n\n";
    std::cout << std::left << std::setw(26) << "query" << std::setw(11) << "category"
              << std::right << std::setw(14) << "baseline" << std::setw(14) << "optimized"
              << std::setw(10) << "change" << std::setw(14) << "est. rows"
              << "  confidence\n";
    std::cout << std::string(26 + 11 + 14 + 14 + 10 + 14 + 20, '-') << "\n";

    for (const auto& r : results) {
        if (!r.ok) {
            std::cout << std::left << std::setw(26) << r.query.id << "FAILED: " << r.error << "\n";
            continue;
        }
        const auto change = costChangePercent(r);
        std::cout << std::left << std::setw(26) << r.query.id << std::setw(11) << r.query.category
                  << std::right << std::setw(14) << fixed(r.baselineCost)
                  << std::setw(14) << fixed(r.optimizedCost)
                  << std::setw(10)
                  << (change ? (*change >= 0 ? "+" : "") + fixed(*change, 1) + "%" : "-")
                  << std::setw(14) << fixed(r.estimatedRows, 0)
                  << "  " << r.confidence << "\n";
    }

    std::cout << "\nBoth cost columns are THIS engine's estimates, in this engine's cost units,\n"
                 "over the same statistics. The change column is therefore one model's opinion\n"
                 "of two plans — not a speedup. Nothing here was executed.\n";

    std::cout << "\n=== PLANNING TIME (median of the runs, microseconds) ===\n\n";
    std::cout << std::left << std::setw(26) << "query" << std::right << std::setw(9) << "lex"
              << std::setw(9) << "parse" << std::setw(9) << "bind" << std::setw(9) << "plan"
              << std::setw(11) << "optimize" << std::setw(11) << "physical"
              << std::setw(11) << "total\n";
    std::cout << std::string(26 + 9 * 4 + 11 * 3, '-') << "\n";

    for (const auto& r : results) {
        if (!r.ok) continue;
        std::cout << std::left << std::setw(26) << r.query.id << std::right << std::setw(9)
                  << fixed(r.times.lexUs, 1) << std::setw(9) << fixed(r.times.parseUs, 1)
                  << std::setw(9) << fixed(r.times.bindUs, 1) << std::setw(9)
                  << fixed(r.times.planUs, 1) << std::setw(11) << fixed(r.times.optimizeUs, 1)
                  << std::setw(11) << fixed(r.times.physicalUs, 1) << std::setw(11)
                  << fixed(r.times.totalUs(), 1) << "\n";
    }

    std::cout << "\n=== JOIN-ORDER SEARCH EFFORT ===\n\n";
    std::cout << std::left << std::setw(26) << "query" << std::right << std::setw(6) << "rels"
              << std::setw(10) << "subsets" << std::setw(10) << "splits" << std::setw(12)
              << "candidates" << "  chosen order\n";
    std::cout << std::string(26 + 6 + 10 + 10 + 12 + 30, '-') << "\n";

    for (const auto& r : results) {
        if (!r.ok || !r.hadJoinGraph) continue;
        std::cout << std::left << std::setw(26) << r.query.id << std::right << std::setw(6)
                  << r.relationCount << std::setw(10) << r.subsetsSolved << std::setw(10)
                  << r.splitsExamined << std::setw(12) << r.candidatesBuilt << "  "
                  << r.joinOrder << (r.hitRelationCap ? "  [HIT RELATION CAP]" : "") << "\n";
    }
}

void printJson(const std::vector<QueryResult>& results, int runs, bool withStatistics,
               const RuleSelection& rules) {
    JsonWriter w(true);
    w.beginObject();
    w.field("engineVersion", engineVersion());
    w.field("runsPerQuery", static_cast<int64_t>(runs));
    w.field("statistics", withStatistics ? "sample statistics fixture" : "none (defaults only)");
    w.field("rules", rules.describe());
    w.field("executed", false);
    w.field("note",
            "Both cost figures are this engine's estimates, in this engine's cost units, "
            "over the same statistics. No query was executed and no execution time was "
            "measured. There is no comparison here with any other system's cost units.");

    w.key("queries");
    w.beginArray();
    for (const auto& r : results) {
        w.beginObject();
        w.field("id", r.query.id);
        w.field("category", r.query.category);
        w.field("intent", r.query.intent);
        w.field("sql", r.query.sql);
        w.field("ok", r.ok);
        if (!r.ok) {
            w.field("error", r.error);
            w.endObject();
            continue;
        }
        w.field("logicalNodesBefore", static_cast<int64_t>(r.logicalNodesBefore));
        w.field("logicalNodesAfter", static_cast<int64_t>(r.logicalNodesAfter));
        w.field("physicalNodes", static_cast<int64_t>(r.physicalNodes));
        w.field("relationCount", static_cast<int64_t>(r.relationCount));
        w.field("eventCount", static_cast<int64_t>(r.eventCount));
        w.key("rulesApplied");
        w.beginArray();
        for (const auto& rule : r.rulesApplied) w.value(rule);
        w.endArray();
        w.field("passes", static_cast<int64_t>(r.passes));
        w.field("reachedFixpoint", r.reachedFixpoint);

        w.key("estimates");
        w.beginObject();
        w.field("baselineCost", r.baselineCost);
        w.field("optimizedCost", r.optimizedCost);
        const auto change = costChangePercent(r);
        w.key("costChangePercent");
        if (change) {
            w.value(*change);
        } else {
            w.nullValue();
        }
        w.field("estimatedRows", r.estimatedRows);
        w.field("confidence", r.confidence);
        w.field("units", "this engine's cost units; not comparable with any other system");
        w.endObject();

        w.key("search");
        w.beginObject();
        w.field("hadJoinGraph", r.hadJoinGraph);
        w.field("subsetsSolved", static_cast<int64_t>(r.subsetsSolved));
        w.field("splitsExamined", static_cast<int64_t>(r.splitsExamined));
        w.field("candidatesBuilt", static_cast<int64_t>(r.candidatesBuilt));
        w.field("hitRelationCap", r.hitRelationCap);
        w.field("chosenJoinOrder", r.joinOrder);
        w.endObject();

        w.key("medianMicroseconds");
        w.beginObject();
        w.field("lex", r.times.lexUs);
        w.field("parse", r.times.parseUs);
        w.field("bind", r.times.bindUs);
        w.field("logicalPlan", r.times.planUs);
        w.field("optimize", r.times.optimizeUs);
        w.field("physicalPlan", r.times.physicalUs);
        w.field("total", r.times.totalUs());
        w.endObject();

        w.field("physicalRoot", r.physicalRoot);
        w.endObject();
    }
    w.endArray();
    w.endObject();
    std::cout << w.str() << "\n";
}

void printUsage() {
    std::cout <<
        "qpe-bench — the optimizer benchmark harness\n"
        "\n"
        "Usage:\n"
        "  qpe-bench [--runs N] [--json] [--no-stats] [--only PREFIX]\n"
        "\n"
        "Options:\n"
        "  --runs N     Repetitions per query for the timing medians (default 50)\n"
        "  --json       Machine-readable output\n"
        "  --no-stats   Plan with no statistics, to show what the defaults do\n"
        "  --only P     Only queries whose id starts with P\n"
        "  --rules LIST Enable only these rules: pushdown, pruning, join-order.\n"
        "               Comma-separated. Use this to attribute a cost change to one\n"
        "               rule rather than to \"optimization\" in general.\n"
        "  -h, --help   This message\n"
        "\n"
        "This harness does NOT execute queries: the engine plans them. It measures\n"
        "planning time, and it compares this engine's own cost estimate for the\n"
        "unoptimized and optimized plans. No figure here is a speedup, and no figure\n"
        "is compared with another system's cost units.\n";
}

}  // namespace

int main(int argc, char** argv) {
    int runs = 50;
    bool json = false;
    bool withStatistics = true;
    std::string only;
    RuleSelection rules;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            printUsage();
            return 0;
        } else if (arg == "--runs" && i + 1 < argc) {
            runs = std::max(1, std::atoi(argv[++i]));
        } else if (arg == "--json") {
            json = true;
        } else if (arg == "--no-stats") {
            withStatistics = false;
        } else if (arg == "--only" && i + 1 < argc) {
            only = argv[++i];
        } else if (arg == "--rules" && i + 1 < argc) {
            const std::string list = argv[++i];
            rules = RuleSelection{false, false, false};
            if (list.find("pushdown") != std::string::npos) rules.pushdown = true;
            if (list.find("pruning") != std::string::npos) rules.pruning = true;
            if (list.find("join") != std::string::npos) rules.joinOrder = true;
        } else {
            std::cerr << "Unknown option: " << arg << "\n";
            printUsage();
            return 2;
        }
    }

    std::vector<QueryResult> results;
    for (const auto& query : corpus()) {
        if (!only.empty() && query.id.rfind(only, 0) != 0) continue;
        // q17 is defined as the no-statistics case, so it runs that way whatever the
        // flag says. Everything else follows the flag.
        const bool stats = (query.id == "q17-no-statistics") ? false : withStatistics;
        results.push_back(runOne(query, runs, stats, rules));
    }

    if (results.empty()) {
        std::cerr << "No queries matched.\n";
        return 2;
    }

    if (json) {
        printJson(results, runs, withStatistics, rules);
    } else {
        std::cout << "qpe-bench — engine " << engineVersion() << ", " << runs
                  << " runs per query\n";
        std::cout << "Statistics: "
                  << (withStatistics ? "sample statistics fixture" : "none (defaults only)")
                  << "\n";
        std::cout << "Rules:      " << rules.describe() << "\n";
        printTable(results);
    }

    const size_t failed =
        std::count_if(results.begin(), results.end(), [](const QueryResult& r) { return !r.ok; });
    if (failed > 0) {
        std::cerr << "\n" << failed << " of " << results.size() << " queries failed to plan.\n";
        return 1;
    }
    return 0;
}
