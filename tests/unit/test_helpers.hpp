#pragma once
#include <memory>
#include <string>
#include <vector>

#include "ast/ast.hpp"
#include "ast/ast_printer.hpp"
#include "sql/lexer.hpp"
#include "sql/parser.hpp"

namespace qpe::test {

/// Lex a string, asserting nothing — tests inspect errors themselves.
inline std::vector<Token> lex(const std::string& sql) {
    Lexer l(sql);
    return l.tokenize();
}

/// Tokens excluding the trailing EndOfInput, which every test would otherwise
/// have to account for.
inline std::vector<Token> lexNoEnd(const std::string& sql) {
    auto ts = lex(sql);
    if (!ts.empty() && ts.back().isEnd()) ts.pop_back();
    return ts;
}

struct ParseOutcome {
    SelectStatementPtr stmt;
    Diagnostics        errors;
    bool ok() const { return stmt != nullptr && errors.empty(); }
};

inline ParseOutcome parse(const std::string& sql) {
    Lexer  lexer(sql);
    auto   tokens = lexer.tokenize();
    Parser parser(tokens, sql);
    auto   result = parser.parseStatement();

    ParseOutcome out;
    out.errors = result.errors();
    // Lexer errors matter too: `SELECT 'unterminated` must be reported.
    for (const auto& d : lexer.errors()) out.errors.push_back(d);
    if (result.hasValue()) out.stmt = const_cast<Result<SelectStatementPtr>&>(result).release();
    return out;
}

/// Canonical one-line form of an expression, e.g. "((a = 1) OR (b = 2))".
/// Comparing these strings is how the precedence tests assert *structure*
/// without hand-walking the tree in every case.
inline std::string sqlOf(const Expression& e) { return expressionToSql(e); }

}  // namespace qpe::test
