#include "parser.hpp"

#include <cstdlib>
#include <utility>

namespace qpe {

namespace {

/// Precedence levels, matching docs/sql-subset.md.
///
///   1  OR
///   2  AND
///   3  NOT              (prefix)
///   4  = != <> < > <= >=
///   5  + -              (binary)
///   6  * / %
///   7  - +              (prefix/unary)
///
/// Multiplied by 10 so intermediate levels can be inserted later without
/// renumbering everything.
constexpr int kBpOr         = 10;
constexpr int kBpAnd        = 20;
constexpr int kBpNot        = 30;   // prefix only
constexpr int kBpComparison = 40;
constexpr int kBpAdditive   = 50;
constexpr int kBpMultiplic  = 60;
constexpr int kBpUnary      = 70;   // prefix only

std::optional<BinaryOperator> binaryOperatorFor(const Token& t) {
    if (t.kind == TokenKind::Keyword) {
        switch (t.keyword) {
            case Keyword::And: return BinaryOperator::And;
            case Keyword::Or:  return BinaryOperator::Or;
            default:           return std::nullopt;
        }
    }
    if (t.kind != TokenKind::Operator) return std::nullopt;
    switch (t.symbol) {
        case Symbol::Equal:        return BinaryOperator::Equal;
        case Symbol::NotEqual:     return BinaryOperator::NotEqual;
        case Symbol::Less:         return BinaryOperator::Less;
        case Symbol::Greater:      return BinaryOperator::Greater;
        case Symbol::LessEqual:    return BinaryOperator::LessEqual;
        case Symbol::GreaterEqual: return BinaryOperator::GreaterEqual;
        case Symbol::Plus:         return BinaryOperator::Add;
        case Symbol::Minus:        return BinaryOperator::Subtract;
        case Symbol::Star:         return BinaryOperator::Multiply;
        case Symbol::Slash:        return BinaryOperator::Divide;
        case Symbol::Percent:      return BinaryOperator::Modulo;
        default:                   return std::nullopt;
    }
}

}  // namespace

BindingPower infixBindingPower(const Token& t) {
    const auto op = binaryOperatorFor(t);
    if (!op) return {0, 0};
    switch (*op) {
        case BinaryOperator::Or:  return {kBpOr,  kBpOr + 1};
        case BinaryOperator::And: return {kBpAnd, kBpAnd + 1};

        case BinaryOperator::Equal:
        case BinaryOperator::NotEqual:
        case BinaryOperator::Less:
        case BinaryOperator::Greater:
        case BinaryOperator::LessEqual:
        case BinaryOperator::GreaterEqual:
            return {kBpComparison, kBpComparison + 1};

        case BinaryOperator::Add:
        case BinaryOperator::Subtract:
            return {kBpAdditive, kBpAdditive + 1};

        case BinaryOperator::Multiply:
        case BinaryOperator::Divide:
        case BinaryOperator::Modulo:
            return {kBpMultiplic, kBpMultiplic + 1};
    }
    return {0, 0};
}

Parser::Parser(std::vector<Token> tokens, std::string source)
    : tokens_(std::move(tokens)), source_(std::move(source)) {
    // The lexer always appends EndOfInput, but be defensive: an empty token
    // vector would make peek() read out of bounds.
    if (tokens_.empty()) {
        Token end;
        end.kind = TokenKind::EndOfInput;
        tokens_.push_back(end);
    }
}

// ---------------------------------------------------------------- cursor ----

const Token& Parser::peek(size_t ahead) const {
    const size_t i = current_ + ahead;
    return (i < tokens_.size()) ? tokens_[i] : tokens_.back();
}

const Token& Parser::previous() const {
    return (current_ > 0) ? tokens_[current_ - 1] : tokens_.front();
}

bool Parser::atEnd() const { return peek().isEnd(); }

const Token& Parser::advance() {
    if (!atEnd()) current_++;
    return previous();
}

bool Parser::check(Keyword k) const { return peek().isKeyword(k); }
bool Parser::check(Symbol s) const  { return peek().isSymbol(s); }
bool Parser::checkKind(TokenKind k) const { return peek().kind == k; }

bool Parser::matchKeyword(Keyword k) {
    if (!check(k)) return false;
    advance();
    return true;
}

bool Parser::matchSymbol(Symbol s) {
    if (!check(s)) return false;
    advance();
    return true;
}

bool Parser::expectKeyword(Keyword k, const std::string& context) {
    if (matchKeyword(k)) return true;
    error(std::string("Expected ") + toString(k) + " " + context +
              ", but found " + describe(peek()),
          peek(), toString(k));
    return false;
}

bool Parser::expectSymbol(Symbol s, const std::string& context) {
    if (matchSymbol(s)) return true;
    error(std::string("Expected '") + toString(s) + "' " + context +
              ", but found " + describe(peek()),
          peek(), toString(s));
    return false;
}

bool Parser::expectIdentifier(std::string& out, const std::string& what) {
    if (checkKind(TokenKind::Identifier)) {
        out = advance().text;
        return true;
    }
    // A keyword where an identifier belongs is the single most common SQL typo
    // (`SELECT name FROM order`), so we give it a tailored hint.
    std::string hint;
    if (peek().kind == TokenKind::Keyword) {
        hint = std::string("'") + toString(peek().keyword) +
               "' is a reserved keyword. Quote it as \"" + peek().text +
               "\" if you meant it as a name.";
    }
    error("Expected " + what + ", but found " + describe(peek()), peek(), what, hint);
    return false;
}

// ----------------------------------------------------------------- errors ----

void Parser::error(const std::string& message, const Token& at,
                   const std::string& expected, const std::string& hint) {
    // In panic mode we have already reported an error and are skipping tokens;
    // reporting again would produce a cascade of noise from one real mistake.
    if (panicMode_) return;
    panicMode_ = true;

    Diagnostic d;
    d.stage    = DiagnosticStage::Parser;
    d.message  = message;
    d.location = at.location;
    d.expected = expected;
    d.found    = describe(at);
    d.hint     = hint;
    errors_.push_back(std::move(d));
}

void Parser::synchronize() {
    panicMode_ = false;
    while (!atEnd()) {
        // A semicolon ends the statement: safe resume point.
        if (previous().isSymbol(Symbol::Semicolon)) return;
        // Clause keywords are the natural recovery boundaries.
        switch (peek().keyword) {
            case Keyword::Select:
            case Keyword::From:
            case Keyword::Where:
            case Keyword::Join:
            case Keyword::Group:
            case Keyword::Order:
            case Keyword::Limit:
                return;
            default:
                break;
        }
        advance();
    }
}

// -------------------------------------------------------------- statement ----

Result<SelectStatementPtr> Parser::parseStatement() {
    if (atEnd()) {
        Diagnostic d;
        d.stage    = DiagnosticStage::Parser;
        d.message  = "Empty query";
        d.location = peek().location;
        d.hint     = "Provide a SELECT statement.";
        return Result<SelectStatementPtr>::failure(std::move(d));
    }

    SelectStatementPtr stmt = parseSelectStatement();

    // Trailing tokens after a complete statement are an error: `SELECT a FROM t t2`
    // would otherwise be silently truncated.
    if (stmt && !atEnd() && !panicMode_) {
        error("Unexpected " + describe(peek()) + " after end of statement", peek(),
              "end of input or ';'");
    }

    if (!errors_.empty()) {
        // Partial success: return the best-effort AST *and* the errors, so the
        // caller can still display what was recovered (Architecture 6.3:
        // "partial results on failure are deliberate").
        //
        // NOTE: `stmt` is moved into the Result, so it is null afterwards.
        // Capture whether we had a statement BEFORE moving it — testing `stmt`
        // after the move silently skipped the error-copy loop and made ok()
        // wrongly report success.
        const bool hadStatement = (stmt != nullptr);
        if (hadStatement) {
            auto r = Result<SelectStatementPtr>::success(std::move(stmt));
            for (const auto& e : errors_) r.addError(e);
            return r;
        }
        return Result<SelectStatementPtr>::failure(errors_);
    }
    return Result<SelectStatementPtr>::success(std::move(stmt));
}

SelectStatementPtr Parser::parseSelectStatement() {
    auto stmt = std::make_unique<SelectStatement>();
    stmt->location = peek().location;

    if (!expectKeyword(Keyword::Select, "at the start of a query")) {
        synchronize();
        return stmt;
    }

    if (!parseSelectList(*stmt))   { synchronize(); }
    if (!parseFromClause(*stmt))   { synchronize(); }
    if (!parseJoins(*stmt))        { synchronize(); }
    if (!parseWhereClause(*stmt))  { synchronize(); }
    if (!parseGroupByClause(*stmt)){ synchronize(); }
    if (!parseOrderByClause(*stmt)){ synchronize(); }
    if (!parseLimitClause(*stmt))  { synchronize(); }

    matchSymbol(Symbol::Semicolon);  // optional terminator
    return stmt;
}

bool Parser::parseSelectList(SelectStatement& stmt) {
    // `SELECT *` — a bare star, not followed by a dot (which would make it
    // a qualified star like `u.*`, which our subset does not support).
    if (check(Symbol::Star) && !peek(1).isSymbol(Symbol::Dot)) {
        advance();
        stmt.selectAll = true;
        // `SELECT *, name` is not in our subset; catch it rather than silently
        // dropping the rest.
        if (check(Symbol::Comma)) {
            error("Cannot mix '*' with other select items", peek(),
                  "FROM", "Write out the columns explicitly instead of using '*'.");
            return false;
        }
        return true;
    }

    for (;;) {
        SelectItem item;
        item.location = peek().location;

        item.expression = parseExpression();
        if (!item.expression) return false;

        // Optional output alias: `expr AS name` or `expr name`.
        parseOptionalAlias(item.alias);

        item.location = SourceLocation::merge(item.location, previous().location);
        stmt.selectList.push_back(std::move(item));

        if (!matchSymbol(Symbol::Comma)) break;
    }
    return true;
}

bool Parser::parseOptionalAlias(std::optional<std::string>& out) {
    if (matchKeyword(Keyword::As)) {
        std::string name;
        if (!expectIdentifier(name, "an alias after AS")) return false;
        out = name;
        return true;
    }
    // Alias without AS: only when the next token is a plain identifier.
    // A keyword here belongs to the next clause (FROM, WHERE, ...), not to us.
    if (checkKind(TokenKind::Identifier)) {
        out = advance().text;
        return true;
    }
    return false;
}

bool Parser::parseFromClause(SelectStatement& stmt) {
    if (!expectKeyword(Keyword::From, "after the select list")) return false;
    TableRef ref;
    if (!parseTableRef(ref)) return false;
    stmt.fromTable = std::move(ref);
    return true;
}

bool Parser::parseTableRef(TableRef& out) {
    out.location = peek().location;
    if (!expectIdentifier(out.tableName, "a table name")) return false;
    parseOptionalAlias(out.alias);
    out.location = SourceLocation::merge(out.location, previous().location);
    return true;
}

bool Parser::parseJoins(SelectStatement& stmt) {
    for (;;) {
        // Our subset accepts `JOIN` and `INNER JOIN`. Outer joins are rejected
        // explicitly (with a clear message) rather than silently mis-parsed.
        const bool sawInner = check(Keyword::Inner);
        if (!sawInner && !check(Keyword::Join)) break;

        JoinClause join;
        join.location = peek().location;
        join.type     = JoinType::Inner;

        if (sawInner) advance();
        if (!expectKeyword(Keyword::Join, "to begin a join")) return false;

        if (!parseTableRef(join.table)) return false;

        if (!expectKeyword(Keyword::On, "to specify the join condition")) return false;

        join.onCondition = parseExpression();
        if (!join.onCondition) return false;

        join.location = SourceLocation::merge(join.location, previous().location);
        stmt.joins.push_back(std::move(join));
    }
    return true;
}

bool Parser::parseWhereClause(SelectStatement& stmt) {
    if (!matchKeyword(Keyword::Where)) return true;
    stmt.whereClause = parseExpression();
    return stmt.whereClause != nullptr;
}

bool Parser::parseGroupByClause(SelectStatement& stmt) {
    if (!check(Keyword::Group)) return true;
    advance();
    if (!expectKeyword(Keyword::By, "after GROUP")) return false;
    for (;;) {
        ExprPtr e = parseExpression();
        if (!e) return false;
        stmt.groupBy.push_back(std::move(e));
        if (!matchSymbol(Symbol::Comma)) break;
    }
    return true;
}

bool Parser::parseOrderByClause(SelectStatement& stmt) {
    if (!check(Keyword::Order)) return true;
    advance();
    if (!expectKeyword(Keyword::By, "after ORDER")) return false;
    for (;;) {
        OrderByItem item;
        item.location   = peek().location;
        item.expression = parseExpression();
        if (!item.expression) return false;

        if (matchKeyword(Keyword::Desc))      item.direction = SortDirection::Descending;
        else if (matchKeyword(Keyword::Asc))  item.direction = SortDirection::Ascending;

        item.location = SourceLocation::merge(item.location, previous().location);
        stmt.orderBy.push_back(std::move(item));
        if (!matchSymbol(Symbol::Comma)) break;
    }
    return true;
}

bool Parser::parseLimitClause(SelectStatement& stmt) {
    if (!matchKeyword(Keyword::Limit)) return true;
    if (!checkKind(TokenKind::Integer)) {
        error("Expected an integer after LIMIT, but found " + describe(peek()),
              peek(), "an integer literal");
        return false;
    }
    const Token& t = advance();
    stmt.limit = std::strtoll(t.text.c_str(), nullptr, 10);
    return true;
}

// ------------------------------------------------------------- expressions ---

ExprPtr Parser::parseExpression(int minBindingPower) {
    // The one place expression recursion can be bounded: every nested expression,
    // parenthesised or not, arrives here. See `depth_` in the header for why an
    // unbounded version segfaulted rather than erroring.
    if (depth_ >= kMaxExpressionDepth) {
        error("Expression nesting is too deep.", peek(), "",
              "This parser allows expressions nested up to " +
                  std::to_string(kMaxExpressionDepth) +
                  " levels. Simplify the expression, or remove redundant parentheses.");
        return nullptr;
    }
    const DepthGuard guard(depth_);

    ExprPtr lhs = parsePrefix();
    if (!lhs) return nullptr;

    // The Pratt loop: keep absorbing infix operators while they bind at least
    // as tightly as our caller allows.
    for (;;) {
        const BindingPower bp = infixBindingPower(peek());
        if (bp.left == 0 || bp.left < minBindingPower) break;

        const Token& opToken = advance();
        const auto   op      = binaryOperatorFor(opToken);
        if (!op) break;  // unreachable: infixBindingPower already validated

        // Recurse with the operator's RIGHT binding power. For a left-assoc
        // operator that is (left + 1), so an operator of equal precedence on
        // the right is NOT absorbed -> `a - b - c` becomes `(a - b) - c`.
        ExprPtr rhs = parseExpression(bp.right);
        if (!rhs) return nullptr;

        lhs = Expression::makeBinary(*op, std::move(lhs), std::move(rhs));
    }
    return lhs;
}

ExprPtr Parser::parsePrefix() {
    // NOT binds looser than comparison: `NOT a = 1` is `NOT (a = 1)`.
    if (check(Keyword::Not)) {
        const SourceLocation loc = advance().location;
        ExprPtr operand = parseExpression(kBpNot);
        if (!operand) return nullptr;
        return Expression::makeUnary(UnaryOperator::Not, std::move(operand), loc);
    }
    // Unary minus/plus bind tighter than any binary operator:
    // `-a * b` is `(-a) * b`.
    if (check(Symbol::Minus) || check(Symbol::Plus)) {
        const bool           negate = check(Symbol::Minus);
        const SourceLocation loc    = advance().location;
        ExprPtr operand = parseExpression(kBpUnary);
        if (!operand) return nullptr;
        return Expression::makeUnary(negate ? UnaryOperator::Negate : UnaryOperator::Plus,
                                     std::move(operand), loc);
    }
    return parsePrimary();
}

ExprPtr Parser::parsePrimary() {
    const Token& t = peek();

    switch (t.kind) {
        case TokenKind::Integer: {
            advance();
            return Expression::makeInteger(std::strtoll(t.text.c_str(), nullptr, 10),
                                           t.text, t.location);
        }
        case TokenKind::Float: {
            advance();
            return Expression::makeFloat(std::strtod(t.text.c_str(), nullptr),
                                         t.text, t.location);
        }
        case TokenKind::String: {
            advance();
            return Expression::makeString(t.text, t.location);
        }
        case TokenKind::Keyword: {
            if (t.keyword == Keyword::True || t.keyword == Keyword::False) {
                advance();
                return Expression::makeBoolean(t.keyword == Keyword::True, t.location);
            }
            if (t.keyword == Keyword::Null) {
                advance();
                return Expression::makeNull(t.location);
            }
            break;  // any other keyword is not a valid expression start
        }
        case TokenKind::Identifier: {
            const Token& first = advance();

            // Function call: identifier immediately followed by '('.
            if (check(Symbol::LeftParen)) {
                advance();
                std::vector<ExprPtr> args;
                bool starArg = false;

                if (check(Symbol::Star)) {
                    // COUNT(*). The parser records the shape only; whether COUNT
                    // is a real aggregate with valid arity is a binder concern (M3).
                    advance();
                    starArg = true;
                } else if (!check(Symbol::RightParen)) {
                    for (;;) {
                        ExprPtr arg = parseExpression();
                        if (!arg) return nullptr;
                        args.push_back(std::move(arg));
                        if (!matchSymbol(Symbol::Comma)) break;
                    }
                }
                if (!expectSymbol(Symbol::RightParen, "to close the argument list")) {
                    return nullptr;
                }
                return Expression::makeFunctionCall(
                    first.text, std::move(args), starArg,
                    SourceLocation::merge(first.location, previous().location));
            }

            // Qualified column reference: `u.name`.
            if (check(Symbol::Dot)) {
                advance();
                std::string column;
                if (!expectIdentifier(column, "a column name after '.'")) return nullptr;
                return Expression::makeColumnRef(
                    first.text, column,
                    SourceLocation::merge(first.location, previous().location));
            }

            return Expression::makeColumnRef(std::nullopt, first.text, first.location);
        }
        case TokenKind::Punctuation: {
            if (t.symbol == Symbol::LeftParen) {
                advance();
                // Reset binding power inside parentheses: they are the base case
                // that lets the user override precedence.
                ExprPtr inner = parseExpression(0);
                if (!inner) return nullptr;
                if (!expectSymbol(Symbol::RightParen, "to close the parenthesis")) {
                    return nullptr;
                }
                return inner;
            }
            break;
        }
        default:
            break;
    }

    // Tailored message for the classic `SELECT FROM users` mistake.
    std::string hint;
    if (t.kind == TokenKind::Keyword && t.keyword == Keyword::From) {
        hint = "The select list cannot be empty. Name a column, or use '*'.";
    }
    error("Expected an expression, but found " + describe(t), t, "an expression", hint);
    return nullptr;
}

}  // namespace qpe
