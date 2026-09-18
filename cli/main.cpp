// qpe — Query Plan Explainer CLI.
//
// Milestone 2 scope: SQL -> tokens -> AST. No binder, planner or optimizer yet;
// those arrive in Milestone 3 and 4 and will extend this CLI, not replace it.

#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#include "../core/src/ast/ast_printer.hpp"
#include "../core/src/json/serialize_ast.hpp"
#include "../core/src/sql/lexer.hpp"
#include "../core/src/sql/parser.hpp"

namespace {

void printUsage() {
    std::cout <<
        "qpe — Query Plan Explainer (Milestone 2: lexer + parser)\n"
        "\n"
        "Usage:\n"
        "  qpe --sql \"SELECT ...\" [options]\n"
        "  qpe --file query.sql     [options]\n"
        "\n"
        "Options:\n"
        "  --tokens        Print the token stream\n"
        "  --ast           Print the AST as a tree (default)\n"
        "  --json          Print the AST as JSON\n"
        "  --all           Print tokens, AST and JSON\n"
        "  --compact       Non-pretty JSON\n"
        "  -h, --help      This message\n";
}

int runOne(const std::string& sql, bool showTokens, bool showAst, bool showJson,
           bool pretty) {
    qpe::Lexer lexer(sql);
    const std::vector<qpe::Token> tokens = lexer.tokenize();

    if (showTokens) {
        std::cout << "=== TOKENS ===\n";
        for (const auto& t : tokens) {
            if (t.isEnd()) { std::cout << "  <end of input>\n"; break; }
            std::cout << "  " << qpe::toString(t.kind);
            // pad for alignment
            const size_t w = std::string(qpe::toString(t.kind)).size();
            for (size_t i = w; i < 12; ++i) std::cout << ' ';
            std::cout << "'" << t.text << "'";
            const size_t tw = t.text.size();
            for (size_t i = tw; i < 12; ++i) std::cout << ' ';
            std::cout << "  " << t.location.line << ":" << t.location.column << "\n";
        }
        std::cout << "\n";
    }

    // Lexer errors are reported but do not stop parsing: the parser will
    // encounter the Invalid token and produce its own message. Showing both
    // is more informative than stopping at the first.
    if (lexer.hasErrors()) {
        std::cout << "=== LEXER ERRORS ===\n";
        for (const auto& d : lexer.errors()) std::cout << d.format(sql) << "\n";
    }

    qpe::Parser parser(tokens, sql);
    auto result = parser.parseStatement();

    if (!result.ok()) {
        std::cout << "=== PARSE ERRORS ===\n";
        for (const auto& d : result.errors()) std::cout << d.format(sql) << "\n";
        return 1;
    }

    const auto& stmt = *result;
    if (showAst) {
        std::cout << "=== AST ===\n" << qpe::printAst(*stmt) << "\n";
    }
    if (showJson) {
        std::cout << "=== JSON ===\n" << qpe::astToJson(*stmt, pretty) << "\n\n";
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::string sql;
    bool showTokens = false, showAst = false, showJson = false;
    bool pretty = true, explicitMode = false;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--sql" && i + 1 < argc) {
            sql = argv[++i];
        } else if (arg == "--file" && i + 1 < argc) {
            std::ifstream f(argv[++i]);
            if (!f) { std::cerr << "Cannot open file: " << argv[i] << "\n"; return 2; }
            std::ostringstream ss; ss << f.rdbuf(); sql = ss.str();
        } else if (arg == "--tokens") { showTokens = true; explicitMode = true; }
        else if (arg == "--ast")      { showAst = true;    explicitMode = true; }
        else if (arg == "--json")     { showJson = true;   explicitMode = true; }
        else if (arg == "--all")      { showTokens = showAst = showJson = true; explicitMode = true; }
        else if (arg == "--compact")  { pretty = false; }
        else if (arg == "-h" || arg == "--help") { printUsage(); return 0; }
        else { std::cerr << "Unknown argument: " << arg << "\n"; printUsage(); return 2; }
    }

    if (sql.empty()) { printUsage(); return 2; }
    if (!explicitMode) showAst = true;  // default view

    return runOne(sql, showTokens, showAst, showJson, pretty);
}
