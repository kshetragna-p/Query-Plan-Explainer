#pragma once
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "../common/source_location.hpp"

namespace qpe {

class Expression;
using ExprPtr = std::unique_ptr<Expression>;

/// What kind of expression a node is.
///
/// Architecture Decision 8 asks for a tagged union rather than a virtual class
/// hierarchy, so the optimizer can pattern-match structurally without vtable
/// dispatch. We implement the tag as an enum + switch rather than std::variant:
/// the type is *recursive*, and a recursive std::variant needs unique_ptr
/// indirection anyway, which costs the ceremony without buying the payoff.
/// `-Werror=switch` recovers most of variant's exhaustiveness checking.
enum class ExprKind {
    Literal,
    ColumnRef,
    BinaryOp,
    UnaryOp,
    FunctionCall,
    Star,      ///< `*` in SELECT *, or COUNT(*)
};

enum class LiteralKind { Integer, Float, String, Boolean, Null };

enum class BinaryOperator {
    // comparison
    Equal, NotEqual, Less, Greater, LessEqual, GreaterEqual,
    // arithmetic
    Add, Subtract, Multiply, Divide, Modulo,
    // logical
    And, Or
};

enum class UnaryOperator { Not, Negate, Plus };

const char* toString(ExprKind k);
const char* toString(LiteralKind k);
const char* toString(BinaryOperator op);
const char* toString(UnaryOperator op);

/// Symbolic spelling for display, e.g. BinaryOperator::Equal -> "=".
const char* symbolOf(BinaryOperator op);
const char* symbolOf(UnaryOperator op);

/// One expression node.
///
/// Ownership: strictly unique. An AST is a tree, never a DAG, so unique_ptr is
/// exactly right; shared_ptr would pay refcount cost for a guarantee we don't
/// need. There is no `delete` anywhere in this codebase.
///
/// The struct carries fields for every kind (rather than a union) because the
/// node is small, the vocabulary is fixed, and readable code matters more here
/// than the few bytes saved. Only the fields relevant to `kind` are meaningful.
class Expression {
public:
    ExprKind       kind;
    SourceLocation location;

    // --- Literal ---
    LiteralKind literalKind = LiteralKind::Null;
    std::string literalText;     ///< source spelling, or decoded value for strings
    int64_t     intValue   = 0;
    double      floatValue = 0.0;
    bool        boolValue  = false;

    // --- ColumnRef ---
    /// Qualifier and name are kept SEPARATE, never joined into "u.name".
    /// The binder (Milestone 3) needs them apart, and re-splitting a joined
    /// string is exactly the kind of avoidable work that makes binders wrong.
    std::optional<std::string> qualifier;   ///< table name or alias, if written
    std::string                columnName;

    // --- BinaryOp / UnaryOp ---
    BinaryOperator binaryOp = BinaryOperator::Equal;
    UnaryOperator  unaryOp  = UnaryOperator::Not;
    ExprPtr        left;     ///< binary lhs, or unary operand
    ExprPtr        right;    ///< binary rhs only

    // --- FunctionCall ---
    std::string          functionName;
    std::vector<ExprPtr> arguments;
    /// True for COUNT(*). The parser records the shape; it does NOT validate
    /// that COUNT is a real aggregate or that its arity is right — that is
    /// semantic analysis and belongs to the binder in Milestone 3.
    bool                 starArgument = false;

    explicit Expression(ExprKind k) : kind(k) {}

    // Non-copyable (unique_ptr members), movable.
    Expression(const Expression&)            = delete;
    Expression& operator=(const Expression&) = delete;
    Expression(Expression&&)                 = default;
    Expression& operator=(Expression&&)      = default;

    // --- factory helpers; these keep parser code readable ---
    static ExprPtr makeInteger(int64_t v, std::string text, SourceLocation loc);
    static ExprPtr makeFloat(double v, std::string text, SourceLocation loc);
    static ExprPtr makeString(std::string v, SourceLocation loc);
    static ExprPtr makeBoolean(bool v, SourceLocation loc);
    static ExprPtr makeNull(SourceLocation loc);
    static ExprPtr makeColumnRef(std::optional<std::string> qualifier,
                                 std::string name, SourceLocation loc);
    static ExprPtr makeBinary(BinaryOperator op, ExprPtr lhs, ExprPtr rhs);
    static ExprPtr makeUnary(UnaryOperator op, ExprPtr operand, SourceLocation opLoc);
    static ExprPtr makeFunctionCall(std::string name, std::vector<ExprPtr> args,
                                    bool starArg, SourceLocation loc);
    static ExprPtr makeStar(SourceLocation loc);
};

}  // namespace qpe
