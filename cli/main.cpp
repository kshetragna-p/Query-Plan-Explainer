// qpe — Query Plan Explainer CLI.
//
// Milestone 3 scope: SQL -> tokens -> AST -> bound query -> relational algebra
// -> logical plan. No optimizer, no cost model, no PostgreSQL, no frontend.

#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#include "../core/src/algebra/relational_expr.hpp"
#include "../core/src/ast/ast_printer.hpp"
#include "../core/src/binder/binder.hpp"
#include "../core/src/json/serialize_ast.hpp"
#include "../core/src/json/serialize_plan.hpp"
#include "../core/src/plan/plan_printer.hpp"
#include "../core/src/plan/planner.hpp"
#include "../core/src/sql/lexer.hpp"
#include "../core/src/sql/parser.hpp"

namespace {

struct Options {
    bool tokens = false, ast = false, algebra = false, plan = false;
    bool json = false, pretty = true;
    bool nodeIds = false, schema = false, relations = false;
};

void printUsage() {
    std::cout <<
        "qpe — Query Plan Explainer (Milestone 3: lexer, parser, binder, planner)\n"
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
        "  --json          JSON for the selected stages\n"
        "  --all           Every stage\n"
        "\n"
        "Plan detail:\n"
        "  --ids           Show plan node IDs\n"
        "  --schema        Show each node's output schema\n"
        "  --rels          Show each node's RelationSet\n"
        "  --compact       Non-pretty JSON\n"
        "  -h, --help      This message\n";
}

void printDiagnostics(const char* heading, const qpe::Diagnostics& diags,
                      const std::string& sql) {
    std::cout << "=== " << heading << " ===\n";
    for (const auto& d : diags) std::cout << d.format(sql) << "\n";
}

int run(const std::string& sql, const Options& opt) {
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
        else if (arg == "--all") {
            opt.tokens = opt.ast = opt.algebra = opt.plan = opt.json = true;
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
