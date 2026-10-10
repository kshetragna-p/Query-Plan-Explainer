#include "analyze.hpp"

#include <sstream>

#include "../algebra/relational_expr.hpp"
#include "../binder/binder.hpp"
#include "../cost/statistics_cost_estimator.hpp"
#include "../db/sql_policy.hpp"
#include "../json/json_writer.hpp"
#include "../json/serialize_ast.hpp"
#include "../json/serialize_optimizer.hpp"
#include "../json/serialize_physical.hpp"
#include "../json/serialize_plan.hpp"
#include "../opt/optimizer.hpp"
#include "../physical/physical_planner.hpp"
#include "../plan/planner.hpp"
#include "../sql/lexer.hpp"
#include "../sql/parser.hpp"

namespace qpe {

/// The engine's version. **The single source of truth** — the CLI banner, the
/// WebAssembly export and every serialized document read it from here.
///
/// It is not a milestone number. The CLI banner used to carry one, and it still said
/// "Milestone 6" two milestones later; a number nobody has to remember to update is
/// the only kind that stays correct.
///
/// Distinct from the *contract* version, which is 1 and changes only when a field
/// changes meaning. This moves whenever the engine does.
const char* engineVersion() { return "1.0.0"; }
int         contractVersion() { return 1; }

const char* toString(ApiErrorType t) {
    switch (t) {
        case ApiErrorType::None:              return "None";
        case ApiErrorType::ParseError:        return "ParseError";
        case ApiErrorType::SemanticError:     return "SemanticError";
        case ApiErrorType::UnsupportedQuery:  return "UnsupportedQuery";
        case ApiErrorType::OptimizationError: return "OptimizationError";
        case ApiErrorType::DatabaseError:     return "DatabaseError";
        case ApiErrorType::InternalError:     return "InternalError";
    }
    return "InternalError";
}

namespace {

/// Map an internal diagnostic stage onto the published error category.
ApiErrorType categoryOf(DiagnosticStage stage) {
    switch (stage) {
        case DiagnosticStage::Lexer:
        case DiagnosticStage::Parser:
            return ApiErrorType::ParseError;
        case DiagnosticStage::Binder:
            return ApiErrorType::SemanticError;
        case DiagnosticStage::Planner:
            return ApiErrorType::UnsupportedQuery;
        case DiagnosticStage::Optimizer:
            return ApiErrorType::OptimizationError;
        case DiagnosticStage::Statistics:
            return ApiErrorType::DatabaseError;
    }
    return ApiErrorType::InternalError;
}

void writeError(JsonWriter& w, ApiErrorType type, const std::string& message,
                const Diagnostic* diag, const std::string& hint = {}) {
    w.field("success", false);
    w.key("error");
    w.beginObject();
    w.field("type", toString(type));
    w.field("message", message);
    if (diag) {
        w.field("line", static_cast<int64_t>(diag->location.line));
        w.field("column", static_cast<int64_t>(diag->location.column));
        w.field("offset", static_cast<int64_t>(diag->location.offset));
        w.field("length", static_cast<int64_t>(diag->location.length));
        if (!diag->expected.empty()) w.field("expected", diag->expected);
        if (!diag->found.empty()) w.field("found", diag->found);
        if (!diag->hint.empty()) w.field("hint", diag->hint);
    } else {
        w.key("line");
        w.nullValue();
        w.key("column");
        w.nullValue();
    }
    if (!hint.empty() && (!diag || diag->hint.empty())) w.field("hint", hint);
    w.endObject();
}

/// All diagnostics, so a UI can underline every problem rather than only the first.
void writeAllDiagnostics(JsonWriter& w, const Diagnostics& diags, const std::string& sql) {
    w.key("diagnostics");
    w.beginArray();
    for (const auto& d : diags) {
        w.beginObject();
        w.field("stage", toString(d.stage));
        w.field("type", toString(categoryOf(d.stage)));
        w.field("message", d.message);
        w.field("line", static_cast<int64_t>(d.location.line));
        w.field("column", static_cast<int64_t>(d.location.column));
        w.field("offset", static_cast<int64_t>(d.location.offset));
        w.field("length", static_cast<int64_t>(d.location.length));
        if (!d.expected.empty()) w.field("expected", d.expected);
        if (!d.found.empty()) w.field("found", d.found);
        if (!d.hint.empty()) w.field("hint", d.hint);
        // The rendered form with the caret, so a plain-text consumer need not
        // reimplement the layout.
        w.field("rendered", d.format(sql));
        w.endObject();
    }
    w.endArray();
}

void writeHeader(JsonWriter& w, const std::string& sql) {
    w.field("contractVersion", static_cast<int64_t>(contractVersion()));
    w.field("engineVersion", engineVersion());
    w.field("sql", sql);
}

}  // namespace

std::string analyzeQueryToJson(const std::string& sql, const AnalyzeOptions& options) {
    JsonWriter w(options.pretty);
    w.beginObject();
    writeHeader(w, sql);

    // --- policy -------------------------------------------------------------
    //
    // The read-only gate runs on *analysis* too, not only on execution. Analysing
    // `DROP TABLE users` is harmless in itself, but the frontend would then show a
    // plan for a statement the system will refuse to run, and a user would
    // reasonably conclude it was about to run it. Refusing at the same boundary
    // keeps one rule instead of two.
    const PolicyVerdict verdict = SqlPolicy::check(sql);
    if (!verdict.allowed) {
        writeError(w, ApiErrorType::UnsupportedQuery, verdict.message, nullptr,
                   "Refused by the read-only policy (" + verdict.rule + ").");
        w.field("statementKind", toString(verdict.kind));
        w.endObject();
        return w.str();
    }
    w.field("statementKind", toString(verdict.kind));
    w.field("executesQuery", verdict.executesQuery);

    // --- lex ----------------------------------------------------------------
    Lexer                    lexer(sql);
    const std::vector<Token> tokens = lexer.tokenize();

    if (lexer.hasErrors()) {
        writeError(w, ApiErrorType::ParseError, lexer.errors()[0].message,
                   &lexer.errors()[0]);
        writeAllDiagnostics(w, lexer.errors(), sql);
        w.endObject();
        return w.str();
    }

    if (options.includeTokens) {
        // Reuse the Milestone 2 serializer rather than re-emitting tokens by hand:
        // one wire format for tokens, defined in one place.
        w.key("tokens");
        serializeTokens(w, tokens);
    }

    // --- parse --------------------------------------------------------------
    Parser parser(tokens, sql);
    auto   parsed = parser.parseStatement();
    if (!parsed.ok()) {
        const Diagnostic* first = parsed.errors().empty() ? nullptr : &parsed.errors()[0];
        writeError(w, ApiErrorType::ParseError,
                   first ? first->message : "The query could not be parsed.", first);
        writeAllDiagnostics(w, parsed.errors(), sql);
        w.endObject();
        return w.str();
    }

    w.key("ast");
    serializeSelectStatement(w, **parsed);

    // --- bind ---------------------------------------------------------------
    const Catalog catalog = Catalog::sampleCatalog();
    Binder        binder(catalog, sql);
    auto          bound = binder.bind(**parsed);
    if (!bound.ok()) {
        const Diagnostic* first = bound.errors().empty() ? nullptr : &bound.errors()[0];
        writeError(w, first ? categoryOf(first->stage) : ApiErrorType::SemanticError,
                   first ? first->message : "The query could not be bound.", first);
        writeAllDiagnostics(w, bound.errors(), sql);
        w.endObject();
        return w.str();
    }

    // --- plan ---------------------------------------------------------------
    Planner planner;
    auto    algebra = planner.buildRelationalAlgebra(**bound);
    auto    logical = planner.buildLogicalPlan(**bound);

    if (!logical) {
        writeError(w, ApiErrorType::InternalError,
                   "The planner produced no logical plan for a query that bound "
                   "successfully.",
                   nullptr, "This is an engine bug; please report the query.");
        w.endObject();
        return w.str();
    }

    if (options.includeRelationalAlgebra && algebra) {
        w.key("relationalAlgebra");
        w.beginObject();
        w.field("notation", renderRelationalAlgebra(*algebra));
        w.field("tree", renderRelationalAlgebraTree(*algebra));
        w.key("expression");
        serializeRelationalExpr(w, *algebra);
        w.endObject();
    }

    w.key("logicalPlan");
    serializePlanNode(w, logical->root());

    // --- optimize -----------------------------------------------------------
    std::shared_ptr<const StatisticsCatalog> stats = options.statistics;
    bool usingSampleStatistics = false;
    if (!stats) {
        // No statistics supplied: use the fixture, and SAY SO. A frontend that
        // displayed fixture-derived costs as if they described the user's database
        // would be actively misleading.
        stats = std::make_shared<InMemoryStatisticsCatalog>(
            InMemoryStatisticsCatalog::sampleStatistics());
        usingSampleStatistics = true;
    }

    auto estimator = std::make_shared<StatisticsCostEstimator>(stats);
    estimator->setRelationNames(CardinalityEstimator::collectRelationNames(logical->root()));

    Optimizer optimizer = Optimizer::withDefaultRules(estimator);
    optimizer.setCollectTrace(options.includeEnumerationTrace);
    const OptimizationResult optimization = optimizer.optimize(*logical);

    w.key("optimization");
    serializeOptimizationResult(w, optimization);

    w.key("optimizedPlan");
    serializePlanNode(w, optimization.optimizedPlan->root());

    // --- physical -----------------------------------------------------------
    PhysicalPlanner         physicalPlanner(*estimator);
    PhysicalPlanner::Result physical = physicalPlanner.plan(*optimization.optimizedPlan);

    if (!physical.plan) {
        writeError(w, ApiErrorType::InternalError,
                   "Physical planning produced no plan.", nullptr);
        w.endObject();
        return w.str();
    }

    w.key("physicalPlan");
    serializePhysicalNode(w, physical.plan->root());

    w.key("physicalOperatorSelection");
    w.beginArray();
    for (const auto& e : physical.events) serializeOptimizationEvent(w, e);
    w.endArray();

    // --- cost summary -------------------------------------------------------
    const PhysicalNode& root = physical.plan->root();
    w.key("costSummary");
    w.beginObject();
    w.field("estimatedRows", root.cardinality.rows);
    w.field("estimatedTotalCost", root.cost.total);
    w.field("estimatedStartupCost", root.cost.startup);
    w.field("confidence", toString(root.cardinality.confidence));
    w.field("anyDefaultedEstimate", physical.anyDefaultedEstimate);
    w.field("statisticsSource", stats->name());
    w.field("usingSampleStatistics", usingSampleStatistics);
    w.field("costUnits",
            "Internal cost units. Not milliseconds, not I/O operations, and not "
            "comparable with any other system's cost numbers. Nothing was executed.");
    w.field("logicalNodeCount", static_cast<int64_t>(optimization.optimizedPlan->nodeCount()));
    w.field("physicalNodeCount", static_cast<int64_t>(physical.plan->nodeCount()));
    w.endObject();

    // Warnings rather than errors: the analysis succeeded, but the caller should
    // know the ground it rests on.
    w.key("warnings");
    w.beginArray();
    if (usingSampleStatistics) {
        w.value("No statistics were supplied, so the built-in sample statistics were "
                "used. The costs describe the fixture database, not yours.");
    }
    if (physical.anyDefaultedEstimate) {
        w.value("At least one estimate rests on a documented default rather than a "
                "supplied statistic.");
    }
    if (optimization.fellBack) {
        w.value("An optimizer rule produced an invalid plan, so the original plan was "
                "kept. This is an engine bug.");
    }
    w.endArray();

    w.field("success", true);
    w.endObject();
    return w.str();
}

}  // namespace qpe
