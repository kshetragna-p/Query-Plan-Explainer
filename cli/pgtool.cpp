// qpe-pg — the server-side CLI for everything that touches PostgreSQL.
//
// ### Why this is a SEPARATE binary from `qpe`
//
// It is the trust boundary, made visible in the build.
//
//   `qpe`      analyses SQL. Pure computation, no network, no credentials. This is
//              the part that compiles to WebAssembly and runs in a browser.
//   `qpe-pg`   talks to the database. Reads credentials from the environment, opens
//              a connection, runs EXPLAIN. This part NEVER runs in a browser.
//
// Two binaries rather than one with a flag, because the separation then cannot be
// accidentally lost: `qpe` does not link libpq and has no code path that could open a
// connection, so there is nothing to review on that side. If they were one binary, a
// future change could make the analysis path read a credential and nothing structural
// would object.
//
// See SECURITY.md for the full boundary argument.

#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "../core/src/api/analyze.hpp"
#include "../core/src/binder/binder.hpp"
#include "../core/src/compare/plan_comparison.hpp"
#include "../core/src/cost/statistics_cost_estimator.hpp"
#include "../core/src/db/postgres_adapter.hpp"
#include "../core/src/db/postgres_catalog.hpp"
#include "../core/src/db/postgres_statistics.hpp"
#include "../core/src/db/sql_policy.hpp"
#include "../core/src/opt/optimizer.hpp"
#include "../core/src/physical/physical_planner.hpp"
#include "../core/src/plan/planner.hpp"
#include "../core/src/sql/lexer.hpp"
#include "../core/src/sql/parser.hpp"

namespace {

/// Fallback table list, used only when the real schema could not be read.
const std::vector<std::string> kFallbackTables = {"users", "orders", "products",
                                                 "order_items"};

void printUsage() {
    std::cout <<
        "qpe-pg — PostgreSQL side of the Query Plan Explainer (Milestone 7)\n"
        "\n"
        "Usage:\n"
        "  qpe-pg <command> [--sql \"SELECT ...\"]\n"
        "\n"
        "Commands:\n"
        "  ping             Connect and report the server version\n"
        "  run              Execute a read-only query and print the rows\n"
        "  explain          PostgreSQL's plan (does NOT execute the query)\n"
        "  explain-analyze  PostgreSQL's plan WITH measurements (EXECUTES the query)\n"
        "  stats            Import statistics from pg_class / pg_stats and show them\n"
        "  compare          Our physical plan beside PostgreSQL's plan\n"
        "  compare-analyze  As above, plus actual rows and time (EXECUTES the query)\n"
        "\n"
        "Options:\n"
        "  --sql \"...\"      The query\n"
        "  --file path      Read the query from a file\n"
        "  --json           Emit JSON where the command supports it\n"
        "  --no-pg-stats    Use the built-in sample statistics instead of importing\n"
        "  -h, --help       This message\n"
        "\n"
        "Connection settings come from the environment (PGHOST, PGPORT, PGDATABASE,\n"
        "PGUSER, PGPASSWORD, PGSOCKETDIR). Credentials are never read from source,\n"
        "never logged, and never printed.\n"
        "\n"
        "  eval \"$(./scripts/local-postgres.sh env)\"   # no Docker\n"
        "  set -a; . ./.env; set +a                    # with Docker\n";
}

void printError(const qpe::DatabaseError& e) {
    std::cout << "=== DATABASE ERROR ===\n";
    std::cout << "Status:  " << qpe::toString(e.status) << "\n";
    std::cout << "Message: " << e.message << "\n";
    if (!e.databaseMessage.empty()) {
        // Shown here because this is a developer tool on the trusted side. A frontend
        // would show `message` only — which is exactly why the two are separate fields.
        std::cout << "Server:  " << e.databaseMessage << "\n";
    }
    if (!e.sqlState.empty()) std::cout << "SQLSTATE: " << e.sqlState << "\n";
    if (!e.hint.empty()) std::cout << "Hint:    " << e.hint << "\n";
}

/// Build our own optimized physical plan for a query, using the supplied statistics.
struct OurPlan {
    bool                                     ok = false;
    std::string                              error;
    qpe::PhysicalPlanPtr                     plan;
    std::shared_ptr<qpe::StatisticsCostEstimator> estimator;
    qpe::OptimizationResult                  optimization;
};

/// Build our plan, binding against a caller-supplied catalog.
///
/// The catalog matters: binding against a hardcoded fixture while PostgreSQL holds a
/// different schema means our engine happily plans queries the database then rejects, and
/// the comparison is only valid for whichever queries happen to suit both. `qpe-pg` reads
/// the real schema and passes it here.
OurPlan buildOurPlan(const std::string& sql, const qpe::Catalog& catalog,
                     std::shared_ptr<const qpe::StatisticsCatalog> statistics) {
    OurPlan out;

    qpe::Lexer lexer(sql);
    const auto tokens = lexer.tokenize();
    if (lexer.hasErrors()) {
        out.error = lexer.errors()[0].format(sql);
        return out;
    }
    qpe::Parser parser(tokens, sql);
    auto        parsed = parser.parseStatement();
    if (!parsed.ok()) {
        out.error = parsed.errors().empty() ? "parse failed" : parsed.errors()[0].format(sql);
        return out;
    }
    qpe::Binder binder(catalog, sql);
    auto               bound = binder.bind(**parsed);
    if (!bound.ok()) {
        out.error = bound.errors().empty() ? "binding failed" : bound.errors()[0].format(sql);
        return out;
    }
    qpe::Planner planner;
    auto         logical = planner.buildLogicalPlan(**bound);
    if (!logical) {
        out.error = "the planner produced no logical plan";
        return out;
    }

    out.estimator = std::make_shared<qpe::StatisticsCostEstimator>(std::move(statistics));
    out.estimator->setRelationNames(
        qpe::CardinalityEstimator::collectRelationNames(logical->root()));

    out.optimization = qpe::Optimizer::withDefaultRules(out.estimator).optimize(*logical);

    qpe::PhysicalPlanner physicalPlanner(*out.estimator);
    auto                 physical = physicalPlanner.plan(*out.optimization.optimizedPlan);
    out.plan = std::move(physical.plan);
    out.ok   = (out.plan != nullptr);
    if (!out.ok) out.error = "physical planning produced no plan";
    return out;
}

}  // namespace

int main(int argc, char** argv) {
    std::string command;
    std::string sql;
    bool        json       = false;
    bool        usePgStats = true;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            printUsage();
            return 0;
        } else if (arg == "--sql" && i + 1 < argc) {
            sql = argv[++i];
        } else if (arg == "--file" && i + 1 < argc) {
            std::ifstream f(argv[++i]);
            if (!f) {
                std::cerr << "Cannot open file: " << argv[i] << "\n";
                return 2;
            }
            std::ostringstream ss;
            ss << f.rdbuf();
            sql = ss.str();
        } else if (arg == "--json") {
            json = true;
        } else if (arg == "--no-pg-stats") {
            usePgStats = false;
        } else if (arg.rfind("--", 0) == 0) {
            std::cerr << "Unknown option: " << arg << "\n";
            printUsage();
            return 2;
        } else if (command.empty()) {
            command = arg;
        } else {
            std::cerr << "Unexpected argument: " << arg << "\n";
            return 2;
        }
    }

    if (command.empty()) {
        printUsage();
        return 2;
    }

    if (!qpe::postgresSupportCompiledIn()) {
        std::cout << "This build has no PostgreSQL support: libpq was not found at "
                     "configure time.\n"
                     "Install the libpq development package and re-run cmake.\n";
        return 3;
    }

    const qpe::ConnectionConfig config = qpe::ConnectionConfig::fromEnvironment();
    if (!qpe::ConnectionConfig::configuredInEnvironment()) {
        std::cout << "No database is configured in the environment.\n"
                     "Set PGDATABASE and PGHOST (or PGSOCKETDIR). For a local cluster:\n"
                     "  eval \"$(./scripts/local-postgres.sh env)\"\n";
        return 3;
    }

    auto adapter = qpe::PostgresAdapter::create(config);
    if (!adapter) {
        std::cout << "Could not create the PostgreSQL adapter.\n";
        return 3;
    }

    // Note what is printed: host, port, database, user. NEVER the password.
    std::cout << "Connecting to " << config.describe() << " ...\n";
    if (const qpe::DatabaseError e = adapter->connect(); !e.ok()) {
        printError(e);
        return 4;
    }
    std::cout << "Connected: " << adapter->describe() << "\n";

    // Read the REAL schema, so our binder and PostgreSQL's parser agree. Without this,
    // our engine binds against a hardcoded fixture and will happily plan a query the
    // database then rejects — which makes a plan comparison meaningless for exactly the
    // queries where the two schemas differ.
    qpe::PostgresCatalogProvider   catalogProvider(adapter);
    qpe::PostgresCatalogProvider::Result schema = catalogProvider.read();
    std::vector<std::string>       tables = kFallbackTables;
    if (schema.ok) {
        tables = schema.tables;
        std::cout << "Schema: " << schema.tables.size() << " table"
                  << (schema.tables.size() == 1 ? "" : "s") << " read from information_schema (";
        for (size_t i = 0; i < schema.tables.size(); ++i) {
            std::cout << (i ? ", " : "") << schema.tables[i];
        }
        std::cout << ")\n";
        if (!schema.unmappedColumns.empty()) {
            std::cout << "Note: " << schema.unmappedColumns.size()
                      << " column(s) have a PostgreSQL type this engine does not model; "
                         "they are usable in a projection but not in arithmetic.\n";
        }
    } else {
        std::cout << "Schema: could not be read (" << schema.error
                  << "); falling back to the built-in sample catalog.\n"
                  << "        Queries valid against the real database may fail to bind.\n";
    }
    // Held by value: `schema.catalog` is empty when the read failed, so the fallback has
    // to be a real object rather than a reference to a temporary.
    const qpe::Catalog catalog =
        schema.ok ? schema.catalog : qpe::Catalog::sampleCatalog();
    std::cout << "\n";

    // ---------------------------------------------------------------- ping ---
    if (command == "ping") {
        auto r = adapter->execute("SELECT current_database() AS db, current_user AS usr, "
                                  "version() AS version");
        if (!r.ok()) {
            printError(r.error);
            return 4;
        }
        std::cout << r->toTable();
        std::cout << "\nRead-only session settings applied: statement_timeout="
                  << config.statementTimeoutMs << "ms, default_transaction_read_only=on\n";
        return 0;
    }

    // ------------------------------------------------------- statistics ------
    if (command == "stats") {
        qpe::PostgresStatisticsProvider provider(adapter);
        qpe::StatisticsImportReport     report;
        auto statsCatalog = provider.importCatalog(tables, &report);

        std::cout << report.render() << "\n";
        std::cout << qpe::renderStatistics(*statsCatalog, tables);
        return 0;
    }

    if (sql.empty()) {
        std::cout << "This command needs a query: --sql \"SELECT ...\"\n";
        return 2;
    }

    // The gate, reported before anything is sent, so its verdict is visible.
    const qpe::PolicyVerdict verdict = qpe::SqlPolicy::check(sql);
    std::cout << "Read-only policy: " << (verdict.allowed ? "ALLOWED" : "REFUSED") << "  ("
              << qpe::toString(verdict.kind) << ", rule=" << verdict.rule << ")\n";
    if (!verdict.allowed) {
        std::cout << verdict.message << "\n";
        return 5;
    }
    if (verdict.executesQuery) {
        std::cout << "WARNING: this statement EXECUTES the query against the database.\n";
    }
    std::cout << "\n";

    // ----------------------------------------------------------------- run ---
    if (command == "run") {
        auto r = adapter->execute(sql);
        if (!r.ok()) {
            printError(r.error);
            return 4;
        }
        std::cout << "=== RESULT ===\n" << r->toTable();
        if (r->roundTripMs) {
            std::cout << "Round trip measured by the client: " << *r->roundTripMs << " ms\n"
                      << "(That is the round trip, NOT the server's execution time. "
                         "EXPLAIN ANALYZE reports that.)\n";
        }
        return 0;
    }

    // ------------------------------------------------------------- explain ---
    if (command == "explain" || command == "explain-analyze") {
        const bool analyze = (command == "explain-analyze");
        if (analyze) {
            std::cout << "*** EXPLAIN ANALYZE EXECUTES THE QUERY. ***\n"
                         "The statement passed the read-only gate, so it cannot modify "
                         "data,\nbut it does consume server resources.\n\n";
        }
        auto plan = analyze ? adapter->explainAnalyze(sql, /*acknowledgeExecution=*/true)
                            : adapter->explain(sql);
        if (!plan.ok()) {
            printError(plan.error);
            return 4;
        }
        std::cout << "=== POSTGRESQL PLAN ===\n" << plan->render() << "\n";
        std::cout << "Nodes: " << plan->nodeCount() << "\n";
        std::cout << "Executed: " << (plan->analyzed ? "YES (EXPLAIN ANALYZE)" : "no (plain EXPLAIN)")
                  << "\n";
        std::cout << "\nThese cost figures are in POSTGRESQL's cost units and are not "
                     "comparable\nwith ours.\n";
        if (json) std::cout << "\n=== RAW EXPLAIN JSON ===\n" << plan->rawJson << "\n";
        return 0;
    }

    // ------------------------------------------------------------- compare ---
    if (command == "compare" || command == "compare-analyze") {
        const bool analyze = (command == "compare-analyze");

        std::shared_ptr<const qpe::StatisticsCatalog> statistics;
        std::string                                   statisticsSource;
        if (usePgStats) {
            qpe::PostgresStatisticsProvider provider(adapter);
            qpe::StatisticsImportReport     report;
            auto imported = provider.importCatalog(tables, &report);
            std::cout << report.render() << "\n";
            statisticsSource = imported->name();
            statistics       = imported;
        } else {
            auto sample = std::make_shared<qpe::InMemoryStatisticsCatalog>(
                qpe::InMemoryStatisticsCatalog::sampleStatistics());
            statisticsSource = sample->name();
            statistics       = sample;
            std::cout << "Using the built-in sample statistics (--no-pg-stats).\n"
                         "These describe the FIXTURE database, not the one connected.\n\n";
        }

        OurPlan ours = buildOurPlan(sql, catalog, statistics);
        if (!ours.ok) {
            std::cout << "Our engine could not plan this query:\n" << ours.error << "\n";
            return 6;
        }

        if (analyze) {
            std::cout << "*** EXPLAIN ANALYZE EXECUTES THE QUERY. ***\n\n";
        }
        auto pgPlan = analyze ? adapter->explainAnalyze(sql, true) : adapter->explain(sql);

        qpe::PlanComparison comparison =
            pgPlan.ok()
                ? qpe::PlanComparer::compare(sql, ours.plan->root(), &*pgPlan)
                : qpe::PlanComparer::ourPlanOnly(sql, ours.plan->root(),
                                                 pgPlan.error.message);
        comparison.ourStatisticsSource = statisticsSource;

        std::cout << comparison.render();
        if (!pgPlan.ok()) printError(pgPlan.error);
        return 0;
    }

    std::cout << "Unknown command: " << command << "\n";
    printUsage();
    return 2;
}
