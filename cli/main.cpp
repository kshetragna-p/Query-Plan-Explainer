// qpe — Query Plan Explainer CLI.
//
// Analysis only: SQL -> tokens -> AST -> bound query -> relational algebra ->
// logical plan -> rule-based optimization -> join ordering -> statistics ->
// cardinality and cost estimation -> physical plan.
//
// This binary opens no socket and holds no credential. It is the part of the system
// that compiles to WebAssembly and runs in a browser; anything touching PostgreSQL
// lives in `qpe-pg`. See SECURITY.md.

#include "../core/src/api/analyze.hpp"

#include <fstream>
#include <iostream>
#include <functional>
#include <memory>
#include <sstream>
#include <string>

#include "../core/src/algebra/relational_expr.hpp"
#include "../core/src/ast/ast_printer.hpp"
#include "../core/src/binder/binder.hpp"
#include "../core/src/json/serialize_ast.hpp"
#include "../core/src/json/serialize_optimizer.hpp"
#include "../core/src/json/serialize_plan.hpp"
#include "../core/src/opt/optimizer.hpp"
#include "../core/src/plan/plan_printer.hpp"
#include "../core/src/plan/planner.hpp"
#include "../core/src/sql/lexer.hpp"
#include "../core/src/sql/parser.hpp"
#include "../core/src/cost/statistics_cost_estimator.hpp"
#include "../core/src/json/serialize_physical.hpp"
#include "../core/src/physical/physical_planner.hpp"
#include "../core/src/stats/statistics_json.hpp"

namespace {

struct Options {
    bool tokens = false, ast = false, algebra = false, plan = false, optimize = false;
    bool json = false, pretty = true, joins = false;
    bool nodeIds = false, schema = false, relations = false;
    bool showStats = false, physical = false, breakdown = false, alternatives = false;
    bool confidence = false, noStats = false;
    std::string statsFile;
};

void printUsage() {
    std::cout <<
        // Not a milestone number: those go stale, and this one did — it still read
        // "Milestone 6" two milestones later. `engineVersion()` is the one place the
        // version lives, shared with the WebAssembly export and every JSON document.
        "qpe — Query Plan Explainer, analysis engine (engine "
        << qpe::engineVersion() <<
        ")\n"
        "\n"
        "Usage:\n"
        "  qpe --sql \"SELECT ...\" [options]\n"
        "  qpe --file query.sql     [options]\n"
        "\n"
        "Stages:\n"
        "  --tokens        Token stream\n"
        "  --ast           Abstract syntax tree\n"
        "  --algebra       Relational algebra expression\n"
        "  --plan          Logical query plan (default)\n"
        "  --optimize      Original vs optimized plan, with explained events\n"
        "  --joins         Join graph, subset enumeration and candidate plans\n"
        "  --physical      Physical plan with estimated rows and costs\n"
        "  --stats         The statistics the estimates are derived from\n"
        "  --json          JSON for the selected stages\n"
        "  --all           Every stage\n"
        "\n"
        "Plan detail:\n"
        "  --ids           Show plan node IDs\n"
        "  --schema        Show each node's output schema\n"
        "  --rels          Show each node's RelationSet\n"
        "  --breakdown     Per-operator cost breakdown (implies --physical)\n"
        "  --alternatives  Rejected physical candidates and their costs\n"
        "  --confidence    Mark each estimate as from-statistics or defaulted\n"
        "  --compact       Non-pretty JSON\n"
        "\n"
        "Statistics:\n"
        "  --stats-file F  Load statistics from JSON file F instead of the fixture\n"
        "  --no-stats      Plan with NO statistics at all, to show the defaults\n"
        "  -h, --help      This message\n"
        "\n"
        "Costs are in COST UNITS internal to this model: not milliseconds, not I/O\n"
        "operations, and not comparable with any other system's cost numbers.\n";
}

void printDiagnostics(const char* heading, const qpe::Diagnostics& diags,
                      const std::string& sql) {
    std::cout << "=== " << heading << " ===\n";
    for (const auto& d : diags) std::cout << d.format(sql) << "\n";
}


/// Build the statistics catalog this run will plan against.
///
/// Three sources, in priority order: an explicit `--stats-file`, `--no-stats`
/// (which is a real mode, not an error — it shows what the model does when it
/// knows nothing), and otherwise the fixture that matches the sample catalog.
std::shared_ptr<const qpe::StatisticsCatalog> buildStatistics(const Options& opt,
                                                              bool& ok) {
    ok = true;
    if (opt.noStats) return std::make_shared<qpe::EmptyStatisticsCatalog>();

    if (!opt.statsFile.empty()) {
        std::ifstream f(opt.statsFile);
        if (!f) {
            std::cerr << "Cannot open statistics file: " << opt.statsFile << "\n";
            ok = false;
            return nullptr;
        }
        std::ostringstream ss;
        ss << f.rdbuf();
        const std::string text = ss.str();
        auto parsed = qpe::parseStatisticsJson(text);
        if (!parsed.ok()) {
            std::cout << "=== STATISTICS ERRORS ===\n";
            for (const auto& d : parsed.errors()) {
                // A validation error has no location in the file, so a caret would
                // point at nothing; a JSON syntax error does have one.
                std::cout << (d.location.length > 0 ? d.format(text) : d.message) << "\n";
                if (!d.hint.empty()) std::cout << "  hint: " << d.hint << "\n";
            }
            ok = false;
            return nullptr;
        }
        return std::make_shared<qpe::InMemoryStatisticsCatalog>(parsed.release(),
                                                               opt.statsFile);
    }

    return std::make_shared<qpe::InMemoryStatisticsCatalog>(
        qpe::InMemoryStatisticsCatalog::sampleStatistics());
}

int run(const std::string& sql, const Options& opt) {
    // --- statistics (needed before any costing, and printable on its own) ---
    bool statsOk = false;
    std::shared_ptr<const qpe::StatisticsCatalog> statistics = buildStatistics(opt, statsOk);
    if (!statsOk) return 2;

    if (opt.showStats) {
        std::cout << "=== STATISTICS ===\n"
                  << qpe::renderStatistics(*statistics,
                                           {"users", "orders", "products", "accounts"})
                  << "\n";
    }

    // --- lex ---
    qpe::Lexer lexer(sql);
    const std::vector<qpe::Token> tokens = lexer.tokenize();

    if (opt.tokens) {
        std::cout << "=== TOKENS ===\n";
        for (const auto& t : tokens) {
            if (t.isEnd()) { std::cout << "  <end of input>\n"; break; }
            std::cout << "  " << qpe::toString(t.kind);
            for (size_t i = std::string(qpe::toString(t.kind)).size(); i < 12; ++i)
                std::cout << ' ';
            std::cout << "'" << t.text << "'";
            for (size_t i = t.text.size(); i < 12; ++i) std::cout << ' ';
            std::cout << "  " << t.location.line << ":" << t.location.column << "\n";
        }
        std::cout << "\n";
    }
    if (lexer.hasErrors()) printDiagnostics("LEXER ERRORS", lexer.errors(), sql);

    // --- parse ---
    qpe::Parser parser(tokens, sql);
    auto parsed = parser.parseStatement();
    if (!parsed.ok()) {
        printDiagnostics("PARSE ERRORS", parsed.errors(), sql);
        return 1;
    }
    const auto& stmt = *parsed;

    if (opt.ast) {
        std::cout << "=== AST ===\n" << qpe::printAst(*stmt) << "\n";
        if (opt.json) {
            std::cout << "=== AST (JSON) ===\n"
                      << qpe::astToJson(*stmt, opt.pretty) << "\n\n";
        }
    }

    // --- bind ---
    const qpe::Catalog catalog = qpe::Catalog::sampleCatalog();
    qpe::Binder binder(catalog, sql);
    auto bound = binder.bind(*stmt);
    if (!bound.ok()) {
        printDiagnostics("SEMANTIC ERRORS", bound.errors(), sql);
        return 1;
    }

    // --- plan ---
    qpe::Planner planner;
    auto algebra = planner.buildRelationalAlgebra(**bound);
    auto plan    = planner.buildLogicalPlan(**bound);

    if (opt.algebra && algebra) {
        std::cout << "=== RELATIONAL ALGEBRA ===\n"
                  << qpe::renderRelationalAlgebra(*algebra) << "\n\n"
                  << qpe::renderRelationalAlgebraTree(*algebra) << "\n";
        if (opt.json) {
            std::cout << "=== RELATIONAL ALGEBRA (JSON) ===\n"
                      << qpe::relationalAlgebraToJson(*algebra, opt.pretty) << "\n\n";
        }
    }

    if (opt.optimize && plan) {
        qpe::PlanPrintOptions po;
        po.showNodeIds   = true;
        po.showSchema    = opt.schema;
        po.showRelations = opt.relations;

        // The real cost model drives join ordering. This is the Milestone 5 seam
        // being filled: `JoinReordering` is unchanged, it simply receives an
        // estimator whose numbers now mean something.
        auto estimator = std::make_shared<qpe::StatisticsCostEstimator>(statistics);
        estimator->setRelationNames(
            qpe::CardinalityEstimator::collectRelationNames(plan->root()));

        qpe::Optimizer optimizer = qpe::Optimizer::withDefaultRules(estimator);
        optimizer.setCollectTrace(opt.joins);
        const qpe::OptimizationResult result = optimizer.optimize(*plan);

        if (opt.joins) {
            std::cout << "=== JOIN OPTIMIZATION (enumeration trace) ===\n";
            if (result.trace.empty()) {
                std::cout << "  (no inner-join region with two or more relations)\n";
            }
            for (const auto& line : result.trace) std::cout << line << "\n";
            std::cout << "\nCost estimator: " << result.costEstimatorName << "\n"
                      << (result.costEstimatesAreReal
                              ? "Costs above are estimates in COST UNITS, derived from the "
                                "statistics shown by --stats via the documented formulas.\n"
                                "They are not milliseconds and not comparable with any other "
                                "system's cost numbers.\n"
                              : "NOTE: costs above are NOMINAL PLACEHOLDER UNITS, not "
                                "cardinalities or costs.\n")
                      << "\n";
        }

        std::cout << "=== ORIGINAL PLAN ===\n"
                  << qpe::printLogicalPlan(*result.originalPlan, po) << "\n"
                  << "=== OPTIMIZED PLAN ===\n"
                  << qpe::printLogicalPlan(*result.optimizedPlan, po) << "\n";

        std::cout << "=== OPTIMIZATION ===\n"
                  << result.events.size() << " event"
                  << (result.events.size() == 1 ? "" : "s") << " over " << result.passes
                  << " pass" << (result.passes == 1 ? "" : "es")
                  << (result.reachedFixpoint ? " (stable)" : " (pass cap reached)") << "\n";
        if (result.rulesApplied.empty()) {
            std::cout << "\nNo rule changed the plan: it is already optimal for the rules "
                         "we have.\n";
        }
        for (const auto& e : result.events) {
            std::cout << "\n" << e.sequence << ". Rule:     " << e.ruleName
                      << "  [" << qpe::toString(e.outcome) << "]\n";
            if (!e.predicate.empty()) {
                std::cout << "   Predicate: " << e.predicate << "\n";
            }
            std::cout << "   Before:    " << e.before << "\n"
                      << "   After:     " << e.after << "\n"
                      << "   Reason:    " << e.reason << "\n";
        }
        std::cout << "\n";
        if (result.fellBack) {
            std::cout << "\n!!! Optimizer produced an invalid plan; original kept:\n";
            for (const auto& p : result.validationErrors) std::cout << "   " << p << "\n";
        }
        std::cout << "\n";
        if (opt.json) {
            std::cout << "=== OPTIMIZATION (JSON) ===\n"
                      << qpe::optimizationResultToJson(result, opt.pretty) << "\n\n";
        }
    }


    if (opt.physical && plan) {
        // Physical planning consumes the OPTIMIZED logical plan: the rewrites and
        // the join order are already settled, and the only question left is which
        // algorithm implements each operator.
        auto estimator = std::make_shared<qpe::StatisticsCostEstimator>(statistics);
        estimator->setRelationNames(
            qpe::CardinalityEstimator::collectRelationNames(plan->root()));

        qpe::Optimizer optimizer = qpe::Optimizer::withDefaultRules(estimator);
        const qpe::OptimizationResult logical = optimizer.optimize(*plan);

        qpe::PhysicalPlanner planner2(*estimator);
        qpe::PhysicalPlanner::Result physical = planner2.plan(*logical.optimizedPlan);

        qpe::PhysicalPrintOptions ppo;
        ppo.showIds        = opt.nodeIds;
        ppo.showSchema     = opt.schema;
        ppo.showBreakdown  = opt.breakdown;
        ppo.showRejected   = opt.alternatives;
        ppo.showConfidence = opt.confidence;

        std::cout << "=== PHYSICAL PLAN ===\n"
                  << qpe::renderPhysicalPlan(physical.plan->root(), ppo) << "\n";
        std::cout << "Total estimated cost: "
                  << physical.plan->root().cost.total << " cost units"
                  << "  (estimated " << physical.plan->root().cardinality.rows << " rows)\n";
        std::cout << "Statistics source: " << statistics->name() << "\n";
        if (physical.anyDefaultedEstimate) {
            std::cout << "NOTE: at least one estimate in this plan rests on a documented "
                         "default rather than\n      supplied statistics. Run with "
                         "--confidence to see which.\n";
        }
        std::cout << "Cost units are internal to this model: not milliseconds, not I/O "
                     "operations, and\nnot comparable with any other system's cost numbers. "
                     "No query was executed.\n\n";

        if (!physical.events.empty()) {
            std::cout << "=== PHYSICAL OPERATOR SELECTION ===\n";
            for (const auto& e : physical.events) {
                std::cout << "\n" << e.sequence << ". Rule:     " << e.ruleName << "  ["
                          << qpe::toString(e.outcome) << "]\n";
                if (!e.predicate.empty()) {
                    std::cout << "   Condition: " << e.predicate << "\n";
                }
                std::cout << "   Before:    " << e.before << "\n"
                          << "   After:     " << e.after << "\n"
                          << "   Reason:    " << e.reason << "\n";
            }
            std::cout << "\n";
        }

        if (opt.breakdown) {
            std::cout << "=== COST BREAKDOWN, NODE BY NODE ===\n";
            std::function<void(const qpe::PhysicalNode&)> walk =
                [&](const qpe::PhysicalNode& n) {
                    for (const auto& c : n.children) walk(*c);
                    std::cout << "\n" << qpe::renderCostBreakdown(n);
                };
            walk(physical.plan->root());
            std::cout << "\n";
        }

        if (opt.json) {
            std::cout << "=== PHYSICAL PLAN (JSON) ===\n"
                      << qpe::physicalPlanResultToJson(physical, *statistics, opt.pretty)
                      << "\n\n";
        }
    }

    if (opt.plan && plan) {
        qpe::PlanPrintOptions po;
        po.showNodeIds   = opt.nodeIds;
        po.showSchema    = opt.schema;
        po.showRelations = opt.relations;
        std::cout << "=== LOGICAL PLAN ===\n" << qpe::printLogicalPlan(*plan, po) << "\n";
        if (opt.json) {
            std::cout << "=== LOGICAL PLAN (JSON) ===\n"
                      << qpe::logicalPlanToJson(*plan, opt.pretty) << "\n\n";
        }
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::string sql;
    Options opt;
    bool explicitStage = false;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--sql" && i + 1 < argc) {
            sql = argv[++i];
        } else if (arg == "--file" && i + 1 < argc) {
            std::ifstream f(argv[++i]);
            if (!f) { std::cerr << "Cannot open file: " << argv[i] << "\n"; return 2; }
            std::ostringstream ss; ss << f.rdbuf(); sql = ss.str();
        }
        else if (arg == "--tokens")  { opt.tokens = true;  explicitStage = true; }
        else if (arg == "--ast")     { opt.ast = true;     explicitStage = true; }
        else if (arg == "--algebra") { opt.algebra = true; explicitStage = true; }
        else if (arg == "--plan")    { opt.plan = true;    explicitStage = true; }
        else if (arg == "--optimize"){ opt.optimize = true; explicitStage = true; }
        else if (arg == "--joins")   { opt.joins = true; opt.optimize = true; explicitStage = true; }
        else if (arg == "--physical"){ opt.physical = true; explicitStage = true; }
        else if (arg == "--stats")   { opt.showStats = true; explicitStage = true; }
        else if (arg == "--breakdown") {
            opt.breakdown = true; opt.physical = true; explicitStage = true;
        }
        else if (arg == "--alternatives") {
            opt.alternatives = true; opt.physical = true; explicitStage = true;
        }
        else if (arg == "--confidence") { opt.confidence = true; }
        else if (arg == "--no-stats")   { opt.noStats = true; }
        else if (arg == "--stats-file" && i + 1 < argc) { opt.statsFile = argv[++i]; }
        else if (arg == "--all") {
            opt.tokens = opt.ast = opt.algebra = opt.optimize = opt.json = true;
            opt.showStats = opt.physical = true;
            explicitStage = true;
        }
        else if (arg == "--json")    { opt.json = true; }
        else if (arg == "--ids")     { opt.nodeIds = true; }
        else if (arg == "--schema")  { opt.schema = true; }
        else if (arg == "--rels")    { opt.relations = true; }
        else if (arg == "--compact") { opt.pretty = false; }
        else if (arg == "-h" || arg == "--help") { printUsage(); return 0; }
        else { std::cerr << "Unknown argument: " << arg << "\n"; printUsage(); return 2; }
    }

    if (sql.empty()) { printUsage(); return 2; }
    if (!explicitStage) opt.plan = true;   // default view

    return run(sql, opt);
}
