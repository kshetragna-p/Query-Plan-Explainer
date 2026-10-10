#pragma once
#include <string>
#include <vector>

#include "../ast/ast.hpp"
#include "../common/diagnostic.hpp"
#include "../common/result.hpp"
#include "token.hpp"

namespace qpe {

/// SQL parser: token stream -> AST.
///
/// Strategy (Architecture, Section 2.2):
///  - **Recursive descent** for statement structure. The clause grammar is a
///    fixed sequence, so one function per production mirrors the EBNF directly.
///  - **Pratt / precedence climbing** for expressions. Seven precedence levels
///    written as pure recursive descent would be seven near-identical chained
///    functions; Pratt collapses them into one loop plus a binding-power table.
///    Adding an operator later is a table row, not a new function.
///
/// Never throws (Architecture Decision 3). Errors are collected as Diagnostics.
/// On error the parser synchronizes to a clause boundary and keeps going, so a
/// single run can report several problems.
class Parser {
public:
    /// `source` is retained only so diagnostics can render a caret line.
    Parser(std::vector<Token> tokens, std::string source);

    /// Parse one SELECT statement.
    ///
    /// Returns a Result that may hold BOTH a value and errors: a partially
    /// recovered AST is still useful to display. Callers should check ok().
    Result<SelectStatementPtr> parseStatement();

    const Diagnostics& errors() const { return errors_; }
    bool hasErrors() const { return !errors_.empty(); }

private:
    // ---- token cursor ----
    const Token& peek(size_t ahead = 0) const;
    const Token& previous() const;
    bool  atEnd() const;
    const Token& advance();
    bool  check(Keyword k) const;
    bool  check(Symbol s) const;
    bool  checkKind(TokenKind k) const;
    bool  matchKeyword(Keyword k);
    bool  matchSymbol(Symbol s);

    /// Consume a token of the expected shape or record an error.
    /// Returns false on failure; the caller decides whether to recover.
    bool  expectKeyword(Keyword k, const std::string& context);
    bool  expectSymbol(Symbol s, const std::string& context);
    bool  expectIdentifier(std::string& out, const std::string& what);

    // ---- statement grammar (recursive descent) ----
    SelectStatementPtr parseSelectStatement();
    bool parseSelectList(SelectStatement& stmt);
    bool parseFromClause(SelectStatement& stmt);
    bool parseJoins(SelectStatement& stmt);
    bool parseWhereClause(SelectStatement& stmt);
    bool parseGroupByClause(SelectStatement& stmt);
    bool parseOrderByClause(SelectStatement& stmt);
    bool parseLimitClause(SelectStatement& stmt);
    bool parseTableRef(TableRef& out);
    /// Optional alias, with or without AS. Returns true if one was consumed.
    bool parseOptionalAlias(std::optional<std::string>& out);

    // ---- expression grammar (Pratt) ----
    /// Parse an expression whose operators bind at least as tightly as
    /// `minBindingPower`. This single function replaces the cascade of
    /// per-precedence-level functions a naive recursive-descent parser needs.
    ExprPtr parseExpression(int minBindingPower = 0);
    ExprPtr parsePrefix();   ///< literals, columns, calls, parens, unary ops
    ExprPtr parsePrimary();

    // ---- error handling ----
    void error(const std::string& message, const Token& at,
               const std::string& expected = "", const std::string& hint = "");
    /// Skip tokens until something that plausibly starts a new clause, so one
    /// bad expression does not cascade into dozens of spurious errors.
    void synchronize();

    /// How deeply `parseExpression` is currently nested.
    ///
    /// ### Why this exists
    ///
    /// The expression grammar is recursive: a parenthesised expression calls back into
    /// `parseExpression`, which is what lets `((((a))))` work. With nothing bounding
    /// it, nesting depth is bounded only by the C stack — and
    /// `SELECT name FROM users WHERE ` followed by 50,000 `(` **segfaulted the
    /// parser**. Found by probing pathological inputs in Milestone 9; the risk had
    /// been noted in Milestone 5 and left unaddressed.
    ///
    /// It matters more than a crashing CLI suggests. The parser runs in the browser as
    /// WebAssembly, where a stack overflow is a trap that kills the module: the user
    /// has to reload the page, and any unsaved query goes with it.
    ///
    /// A depth limit turns that into an ordinary parse error with a position and a
    /// hint — the same treatment every other malformed input gets.
    int depth_ = 0;

    /// The limit.
    ///
    /// 256 is far beyond any hand-written or generated query and far below what the
    /// stack can take: each level costs roughly 200 bytes across `parseExpression`,
    /// `parsePrefix` and `parsePrimary`, so 256 levels is about 50 KB of a stack that
    /// is megabytes on every platform this runs on — including the 1 MB a WebAssembly
    /// module gets by default. The same figure the JSON parser uses, for the same
    /// reason.
    static constexpr int kMaxExpressionDepth = 256;

    /// RAII: increments on construction, decrements on destruction, so an early
    /// return or an error path cannot leak depth. The alternative — decrementing by
    /// hand at every `return` in a function with eleven of them — is the kind of
    /// bookkeeping that is wrong within a month.
    struct DepthGuard {
        explicit DepthGuard(int& depth) : depth_(depth) { ++depth_; }
        ~DepthGuard() { --depth_; }
        DepthGuard(const DepthGuard&) = delete;
        DepthGuard& operator=(const DepthGuard&) = delete;

    private:
        int& depth_;
    };

    std::vector<Token> tokens_;
    std::string        source_;
    size_t             current_ = 0;
    Diagnostics        errors_;
    bool               panicMode_ = false;  ///< suppress errors until synchronized
};

/// Binding powers for infix operators. Higher binds tighter.
///
/// Left-associative operators use (bp, bp+1): the right operand must bind
/// strictly tighter to be absorbed, so `a - b - c` groups as `(a-b)-c`.
/// A right-associative operator would use (bp+1, bp).
struct BindingPower {
    int left  = 0;
    int right = 0;
};

/// Returns {0,0} when the token is not an infix operator.
BindingPower infixBindingPower(const Token& t);

}  // namespace qpe
