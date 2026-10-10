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
#include "../core/src/json/serialize_physical.hpp"   // serializeStatistics
#include "../core/src/json/serialize_postgres.hpp"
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
        "  --json           One JSON document on stdout, narration on stderr. Every\n"
        "                   command supports it; this is what the HTTP server reads.\n"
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

void printError(std::ostream& out, const qpe::DatabaseError& e) {
    out << "=== DATABASE ERROR ===\n";
    out << "Status:  " << qpe::toString(e.status) << "\n";
    out << "Message: " << e.message << "\n";
    if (!e.databaseMessage.empty()) {
        // Shown here because this is a developer tool on the trusted side. A frontend
        // would show `message` only — which is exactly why the two are separate fields.
        out << "Server:  " << e.databaseMessage << "\n";
    }
    if (!e.sqlState.empty()) out << "SQLSTATE: " << e.sqlState << "\n";
    if (!e.hint.empty()) out << "Hint:    " << e.hint << "\n";
}

/// Emit a single JSON failure document and nothing else.
///
/// Why this exists: `--json` promises stdout holds exactly one JSON document. An error
/// path that printed a sentence instead would hand the server a parse failure where it
/// expected a structured reason, and the UI would show "unexpected end of JSON input"
/// in place of what actually went wrong.
int jsonFailure(const std::string& command, const std::string& stage,
                const std::string& message, const qpe::DatabaseError* error = nullptr,
                int exitCode = 4) {
    qpe::JsonWriter w(true);
    w.beginObject();
    w.field("ok", false);
    w.field("command", command);
    w.field("stage", stage);
    w.field("message", message);
    w.key("error");
    if (error) {
        // `includeDatabaseMessage = true`: qpe-pg runs on the trusted side, for a
        // developer. The HTTP server is what strips this before it reaches a browser.
        qpe::serializeDatabaseError(w, *error, true);
    } else {
        w.nullValue();
    }
    w.endObject();
    std::cout << w.str() << "\n";
    return exitCode;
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

    // In `--json` mode stdout carries exactly one JSON document and every human-facing
    // line goes to stderr instead. That is what lets a caller do
    //
    //     qpe-pg compare --json --sql "..." | jq .
    //
    // and what lets the HTTP server in `server/` parse the output without having to
    // strip a banner first. `log` is used for every narrative line below.
    std::ostream& log = json ? std::cerr : std::cout;

    if (!qpe::postgresSupportCompiledIn()) {
        const char* why =
            "This build has no PostgreSQL support: libpq was not found at configure "
            "time. Install the libpq development package and re-run cmake.";
        if (json) return jsonFailure(command, "build", why, nullptr, 3);
        std::cout << why << "\n";
        return 3;
    }

    const qpe::ConnectionConfig config = qpe::ConnectionConfig::fromEnvironment();
    if (!qpe::ConnectionConfig::configuredInEnvironment()) {
        const char* why =
            "No database is configured in the environment. Set PGDATABASE and PGHOST "
            "(or PGSOCKETDIR).";
        if (json) return jsonFailure(command, "configuration", why, nullptr, 3);
        std::cout << why << "\n"
                  << "For a local cluster: eval \"$(./scripts/local-postgres.sh env)\"\n";
        return 3;
    }

    auto adapter = qpe::PostgresAdapter::create(config);
    if (!adapter) {
        const char* why = "Could not create the PostgreSQL adapter.";
        if (json) return jsonFailure(command, "adapter", why, nullptr, 3);
        std::cout << why << "\n";
        return 3;
    }

    // Note what is printed: host, port, database, user. NEVER the password.
    log << "Connecting to " << config.describe() << " ...\n";
    if (const qpe::DatabaseError e = adapter->connect(); !e.ok()) {
        if (json) return jsonFailure(command, "connect", e.message, &e, 4);
        printError(std::cout, e);
        return 4;
    }
    log << "Connected: " << adapter->describe() << "\n";

    // Read the REAL schema, so our binder and PostgreSQL's parser agree. Without this,
    // our engine binds against a hardcoded fixture and will happily plan a query the
    // database then rejects — which makes a plan comparison meaningless for exactly the
    // queries where the two schemas differ.
    qpe::PostgresCatalogProvider   catalogProvider(adapter);
    qpe::PostgresCatalogProvider::Result schema = catalogProvider.read();
    std::vector<std::string>       tables = kFallbackTables;
    if (schema.ok) {
        tables = schema.tables;
        log << "Schema: " << schema.tables.size() << " table"
            << (schema.tables.size() == 1 ? "" : "s") << " read from information_schema (";
        for (size_t i = 0; i < schema.tables.size(); ++i) {
            log << (i ? ", " : "") << schema.tables[i];
        }
        log << ")\n";
        if (!schema.unmappedColumns.empty()) {
            log << "Note: " << schema.unmappedColumns.size()
                << " column(s) have a PostgreSQL type this engine does not model; "
                   "they are usable in a projection but not in arithmetic.\n";
        }
    } else {
        log << "Schema: could not be read (" << schema.error
            << "); falling back to the built-in sample catalog.\n"
            << "        Queries valid against the real database may fail to bind.\n";
    }
    // Held by value: `schema.catalog` is empty when the read failed, so the fallback has
    // to be a real object rather than a reference to a temporary.
    const qpe::Catalog catalog =
        schema.ok ? schema.catalog : qpe::Catalog::sampleCatalog();
    log << "\n";

    /// The connection and schema preamble every JSON document carries.
    ///
    /// A UI needs it on every response, not just on `ping`: the schema it binds
    /// against and the server it is talking to are what make the rest of the document
    /// mean anything, and a tab that showed a plan without saying which database
    /// produced it would be the same mistake as presenting fixture statistics as
    /// PostgreSQL's.
    const auto writePreamble = [&](qpe::JsonWriter& w) {
        w.key("connection");
        w.beginObject();
        // config.describe() prints host, port, database and user. Never the password.
        w.field("describe", config.describe());
        w.field("server", adapter->describe());
        w.field("connected", true);
        w.field("statementTimeoutMs", static_cast<int64_t>(config.statementTimeoutMs));
        w.field("readOnlySession", true);
        w.endObject();

        w.key("schema");
        w.beginObject();
        w.field("ok", schema.ok);
        w.field("source", schema.ok ? "information_schema" : "built-in sample catalog");
        w.field("error", schema.error);
        w.key("tables");
        w.beginArray();
        for (const auto& name : tables) w.value(name);
        w.endArray();
        w.key("unmappedColumns");
        w.beginArray();
        for (const auto& c : schema.unmappedColumns) w.value(c);
        w.endArray();
        w.endObject();
    };

    // ---------------------------------------------------------------- ping ---
    if (command == "ping") {
        auto r = adapter->execute("SELECT current_database() AS db, current_user AS usr, "
                                  "version() AS version");
        if (!r.ok()) {
            if (json) return jsonFailure(command, "query", r.error.message, &r.error, 4);
            printError(std::cout, r.error);
            return 4;
        }
        if (json) {
            qpe::JsonWriter w(true);
            w.beginObject();
            w.field("ok", true);
            w.field("command", command);
            writePreamble(w);
            w.key("result");
            qpe::serializeQueryResult(w, *r);
            w.endObject();
            std::cout << w.str() << "\n";
            return 0;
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

        if (json) {
            qpe::JsonWriter w(true);
            w.beginObject();
            w.field("ok", true);
            w.field("command", command);
            writePreamble(w);
            w.key("import");
            qpe::serializeStatisticsImportReport(w, report);
            w.key("statistics");
            qpe::serializeStatistics(w, statsCatalog->statistics());
            w.field("statisticsSource", statsCatalog->name());
            w.endObject();
            std::cout << w.str() << "\n";
            return 0;
        }

        std::cout << report.render() << "\n";
        std::cout << qpe::renderStatistics(*statsCatalog, tables);
        return 0;
    }

    if (sql.empty()) {
        const char* why = "This command needs a query: --sql \"SELECT ...\"";
        if (json) return jsonFailure(command, "arguments", why, nullptr, 2);
        std::cout << why << "\n";
        return 2;
    }

    // The gate, reported before anything is sent, so its verdict is visible.
    const qpe::PolicyVerdict verdict = qpe::SqlPolicy::check(sql);
    log << "Read-only policy: " << (verdict.allowed ? "ALLOWED" : "REFUSED") << "  ("
        << qpe::toString(verdict.kind) << ", rule=" << verdict.rule << ")\n";
    if (!verdict.allowed) {
        // A refusal is a normal, expected outcome — a user asked what `DROP TABLE`
        // would do — so it is reported as structured data, not as a crash. Exit code 5
        // distinguishes it from a database failure for a shell caller.
        if (json) {
            qpe::JsonWriter w(true);
            w.beginObject();
            w.field("ok", false);
            w.field("command", command);
            w.field("stage", "policy");
            w.field("message", verdict.message);
            w.key("policy");
            qpe::serializePolicyVerdict(w, verdict);
            w.key("error");
            w.nullValue();
            w.endObject();
            std::cout << w.str() << "\n";
            return 5;
        }
        std::cout << verdict.message << "\n";
        return 5;
    }
    if (verdict.executesQuery) {
        log << "WARNING: this statement EXECUTES the query against the database.\n";
    }
    log << "\n";

    // ----------------------------------------------------------------- run ---
    if (command == "run") {
        auto r = adapter->execute(sql);
        if (!r.ok()) {
            if (json) return jsonFailure(command, "query", r.error.message, &r.error, 4);
            printError(std::cout, r.error);
            return 4;
        }
        if (json) {
            qpe::JsonWriter w(true);
            w.beginObject();
            w.field("ok", true);
            w.field("command", command);
            writePreamble(w);
            w.key("policy");
            qpe::serializePolicyVerdict(w, verdict);
            w.key("result");
            qpe::serializeQueryResult(w, *r);
            w.endObject();
            std::cout << w.str() << "\n";
            return 0;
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
            log << "*** EXPLAIN ANALYZE EXECUTES THE QUERY. ***\n"
                   "The statement passed the read-only gate, so it cannot modify "
                   "data,\nbut it does consume server resources.\n\n";
        }
        auto plan = analyze ? adapter->explainAnalyze(sql, /*acknowledgeExecution=*/true)
                            : adapter->explain(sql);
        if (!plan.ok()) {
            if (json) return jsonFailure(command, "explain", plan.error.message, &plan.error, 4);
            printError(std::cout, plan.error);
            return 4;
        }
        if (json) {
            qpe::JsonWriter w(true);
            w.beginObject();
            w.field("ok", true);
            w.field("command", command);
            writePreamble(w);
            w.key("policy");
            qpe::serializePolicyVerdict(w, verdict);
            w.key("plan");
            qpe::serializePostgresPlan(w, *plan);
            // Whether the database did real work. The UI shows this prominently and
            // it is a fact from the adapter, not an inference from the command name.
            w.field("executed", plan->analyzed);
            w.endObject();
            std::cout << w.str() << "\n";
            return 0;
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
        qpe::StatisticsImportReport importReport;
        if (usePgStats) {
            qpe::PostgresStatisticsProvider provider(adapter);
            auto imported = provider.importCatalog(tables, &importReport);
            log << importReport.render() << "\n";
            statisticsSource = imported->name();
            statistics       = imported;
        } else {
            auto sample = std::make_shared<qpe::InMemoryStatisticsCatalog>(
                qpe::InMemoryStatisticsCatalog::sampleStatistics());
            statisticsSource = sample->name();
            statistics       = sample;
            log << "Using the built-in sample statistics (--no-pg-stats).\n"
                   "These describe the FIXTURE database, not the one connected.\n\n";
        }

        OurPlan ours = buildOurPlan(sql, catalog, statistics);
        if (!ours.ok) {
            // Our engine refusing a query the database would accept is a real and
            // interesting outcome — the frozen SQL subset is narrower than
            // PostgreSQL's grammar — so it gets its own stage rather than being
            // dressed up as a database error.
            if (json) return jsonFailure(command, "our-engine", ours.error, nullptr, 6);
            std::cout << "Our engine could not plan this query:\n" << ours.error << "\n";
            return 6;
        }

        if (analyze) {
            log << "*** EXPLAIN ANALYZE EXECUTES THE QUERY. ***\n\n";
        }
        auto pgPlan = analyze ? adapter->explainAnalyze(sql, true) : adapter->explain(sql);

        qpe::PlanComparison comparison =
            pgPlan.ok()
                ? qpe::PlanComparer::compare(sql, ours.plan->root(), &*pgPlan)
                : qpe::PlanComparer::ourPlanOnly(sql, ours.plan->root(),
                                                 pgPlan.error.message);
        comparison.ourStatisticsSource = statisticsSource;

        if (json) {
            qpe::JsonWriter w(true);
            w.beginObject();
            w.field("ok", true);
            w.field("command", command);
            writePreamble(w);
            w.key("policy");
            qpe::serializePolicyVerdict(w, verdict);
            w.key("comparison");
            qpe::serializePlanComparison(w, comparison);
            w.key("import");
            qpe::serializeStatisticsImportReport(w, importReport);
            // The optimization events behind our plan, so the UI can show *why* our
            // side looks the way it does next to PostgreSQL's.
            w.key("optimization");
            w.beginObject();
            w.field("passes", static_cast<int64_t>(ours.optimization.passes));
            w.key("rulesApplied");
            w.beginArray();
            for (const auto& r : ours.optimization.rulesApplied) w.value(r);
            w.endArray();
            w.field("eventCount", static_cast<int64_t>(ours.optimization.events.size()));
            w.endObject();
            w.key("postgresPlanError");
            if (!pgPlan.ok()) {
                qpe::serializeDatabaseError(w, pgPlan.error, true);
            } else {
                w.nullValue();
            }
            w.endObject();
            std::cout << w.str() << "\n";
            return 0;
        }

        std::cout << comparison.render();
        if (!pgPlan.ok()) printError(std::cout, pgPlan.error);
        return 0;
    }

    if (json) return jsonFailure(command, "arguments", "Unknown command.", nullptr, 2);
    std::cout << "Unknown command: " << command << "\n";
    printUsage();
    return 2;
}
