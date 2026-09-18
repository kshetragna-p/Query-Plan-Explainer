#include "expression.hpp"

#include <utility>

namespace qpe {

const char* toString(ExprKind k) {
    switch (k) {
        case ExprKind::Literal:      return "Literal";
        case ExprKind::ColumnRef:    return "ColumnRef";
        case ExprKind::BinaryOp:     return "BinaryExpression";
        case ExprKind::UnaryOp:      return "UnaryExpression";
        case ExprKind::FunctionCall: return "FunctionCall";
        case ExprKind::Star:         return "Star";
    }
    return "Unknown";
}

const char* toString(LiteralKind k) {
    switch (k) {
        case LiteralKind::Integer: return "Integer";
        case LiteralKind::Float:   return "Float";
        case LiteralKind::String:  return "String";
        case LiteralKind::Boolean: return "Boolean";
        case LiteralKind::Null:    return "Null";
    }
    return "Unknown";
}

const char* toString(BinaryOperator op) {
    switch (op) {
        case BinaryOperator::Equal:        return "Equal";
        case BinaryOperator::NotEqual:     return "NotEqual";
        case BinaryOperator::Less:         return "Less";
        case BinaryOperator::Greater:      return "Greater";
        case BinaryOperator::LessEqual:    return "LessEqual";
        case BinaryOperator::GreaterEqual: return "GreaterEqual";
        case BinaryOperator::Add:          return "Add";
        case BinaryOperator::Subtract:     return "Subtract";
        case BinaryOperator::Multiply:     return "Multiply";
        case BinaryOperator::Divide:       return "Divide";
        case BinaryOperator::Modulo:       return "Modulo";
        case BinaryOperator::And:          return "And";
        case BinaryOperator::Or:           return "Or";
    }
    return "Unknown";
}

const char* symbolOf(BinaryOperator op) {
    switch (op) {
        case BinaryOperator::Equal:        return "=";
        case BinaryOperator::NotEqual:     return "!=";
        case BinaryOperator::Less:         return "<";
        case BinaryOperator::Greater:      return ">";
        case BinaryOperator::LessEqual:    return "<=";
        case BinaryOperator::GreaterEqual: return ">=";
        case BinaryOperator::Add:          return "+";
        case BinaryOperator::Subtract:     return "-";
        case BinaryOperator::Multiply:     return "*";
        case BinaryOperator::Divide:       return "/";
        case BinaryOperator::Modulo:       return "%";
        case BinaryOperator::And:          return "AND";
        case BinaryOperator::Or:           return "OR";
    }
    return "?";
}

const char* toString(UnaryOperator op) {
    switch (op) {
        case UnaryOperator::Not:    return "Not";
        case UnaryOperator::Negate: return "Negate";
        case UnaryOperator::Plus:   return "Plus";
    }
    return "Unknown";
}

const char* symbolOf(UnaryOperator op) {
    switch (op) {
        case UnaryOperator::Not:    return "NOT";
        case UnaryOperator::Negate: return "-";
        case UnaryOperator::Plus:   return "+";
    }
    return "?";
}

ExprPtr Expression::makeInteger(int64_t v, std::string text, SourceLocation loc) {
    auto e = std::make_unique<Expression>(ExprKind::Literal);
    e->literalKind = LiteralKind::Integer;
    e->intValue    = v;
    e->literalText = std::move(text);
    e->location    = loc;
    return e;
}

ExprPtr Expression::makeFloat(double v, std::string text, SourceLocation loc) {
    auto e = std::make_unique<Expression>(ExprKind::Literal);
    e->literalKind = LiteralKind::Float;
    e->floatValue  = v;
    e->literalText = std::move(text);
    e->location    = loc;
    return e;
}

ExprPtr Expression::makeString(std::string v, SourceLocation loc) {
    auto e = std::make_unique<Expression>(ExprKind::Literal);
    e->literalKind = LiteralKind::String;
    e->literalText = std::move(v);
    e->location    = loc;
    return e;
}

ExprPtr Expression::makeBoolean(bool v, SourceLocation loc) {
    auto e = std::make_unique<Expression>(ExprKind::Literal);
    e->literalKind = LiteralKind::Boolean;
    e->boolValue   = v;
    e->literalText = v ? "TRUE" : "FALSE";
    e->location    = loc;
    return e;
}

ExprPtr Expression::makeNull(SourceLocation loc) {
    auto e = std::make_unique<Expression>(ExprKind::Literal);
    e->literalKind = LiteralKind::Null;
    e->literalText = "NULL";
    e->location    = loc;
    return e;
}

ExprPtr Expression::makeColumnRef(std::optional<std::string> qualifier,
                                  std::string name, SourceLocation loc) {
    auto e = std::make_unique<Expression>(ExprKind::ColumnRef);
    e->qualifier  = std::move(qualifier);
    e->columnName = std::move(name);
    e->location   = loc;
    return e;
}

ExprPtr Expression::makeBinary(BinaryOperator op, ExprPtr lhs, ExprPtr rhs) {
    auto e = std::make_unique<Expression>(ExprKind::BinaryOp);
    e->binaryOp = op;
    // Span the whole subexpression so an error on `a + b` underlines both sides.
    e->location = SourceLocation::merge(lhs->location, rhs->location);
    e->left     = std::move(lhs);
    e->right    = std::move(rhs);
    return e;
}

ExprPtr Expression::makeUnary(UnaryOperator op, ExprPtr operand, SourceLocation opLoc) {
    auto e = std::make_unique<Expression>(ExprKind::UnaryOp);
    e->unaryOp  = op;
    e->location = SourceLocation::merge(opLoc, operand->location);
    e->left     = std::move(operand);
    return e;
}

ExprPtr Expression::makeFunctionCall(std::string name, std::vector<ExprPtr> args,
                                     bool starArg, SourceLocation loc) {
    auto e = std::make_unique<Expression>(ExprKind::FunctionCall);
    e->functionName = std::move(name);
    e->arguments    = std::move(args);
    e->starArgument = starArg;
    e->location     = loc;
    return e;
}

ExprPtr Expression::makeStar(SourceLocation loc) {
    auto e = std::make_unique<Expression>(ExprKind::Star);
    e->location = loc;
    return e;
}

}  // namespace qpe
