#include "bound_expression.hpp"

#include <cctype>
#include <sstream>

namespace qpe {

const char* toString(BoundExprKind k) {
    switch (k) {
        case BoundExprKind::Literal:      return "Literal";
        case BoundExprKind::ColumnRef:    return "ColumnRef";
        case BoundExprKind::BinaryOp:     return "BinaryExpression";
        case BoundExprKind::UnaryOp:      return "UnaryExpression";
        case BoundExprKind::FunctionCall: return "FunctionCall";
        case BoundExprKind::Aggregate:    return "Aggregate";
    }
    return "Unknown";
}

const char* toString(AggregateFunction f) {
    switch (f) {
        case AggregateFunction::Count: return "COUNT";
        case AggregateFunction::Sum:   return "SUM";
        case AggregateFunction::Avg:   return "AVG";
        case AggregateFunction::Min:   return "MIN";
        case AggregateFunction::Max:   return "MAX";
    }
    return "?";
}

std::optional<AggregateFunction> lookupAggregate(const std::string& name) {
    std::string upper;
    upper.reserve(name.size());
    for (char c : name) upper += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (upper == "COUNT") return AggregateFunction::Count;
    if (upper == "SUM")   return AggregateFunction::Sum;
    if (upper == "AVG")   return AggregateFunction::Avg;
    if (upper == "MIN")   return AggregateFunction::Min;
    if (upper == "MAX")   return AggregateFunction::Max;
    return std::nullopt;
}

BoundExprPtr BoundExpression::clone() const {
    auto c = std::make_unique<BoundExpression>(kind);
    c->location    = location;
    c->type        = type;
    c->relations   = relations;
    c->literalKind = literalKind;
    c->literalText = literalText;
    c->intValue    = intValue;
    c->floatValue  = floatValue;
    c->boolValue   = boolValue;
    c->relation    = relation;
    c->columnIndex = columnIndex;
    c->columnName  = columnName;
    c->qualifier   = qualifier;
    c->binaryOp    = binaryOp;
    c->unaryOp     = unaryOp;
    c->functionName = functionName;
    c->aggregate    = aggregate;
    c->countStar    = countStar;
    if (left)  c->left  = left->clone();
    if (right) c->right = right->clone();
    for (const auto& a : arguments) c->arguments.push_back(a->clone());
    return c;
}

bool BoundExpression::containsAggregate() const {
    if (kind == BoundExprKind::Aggregate) return true;
    if (left  && left->containsAggregate())  return true;
    if (right && right->containsAggregate()) return true;
    for (const auto& a : arguments) {
        if (a->containsAggregate()) return true;
    }
    return false;
}

std::string boundExpressionToString(const BoundExpression& e) {
    std::ostringstream s;
    switch (e.kind) {
        case BoundExprKind::Literal:
            switch (e.literalKind) {
                case LiteralKind::String:  s << "'" << e.literalText << "'"; break;
                case LiteralKind::Integer: s << e.intValue; break;
                default:                   s << e.literalText; break;
            }
            break;

        case BoundExprKind::ColumnRef:
            if (!e.qualifier.empty()) s << e.qualifier << ".";
            s << e.columnName;
            break;

        case BoundExprKind::BinaryOp:
            s << "(" << boundExpressionToString(*e.left) << " "
              << symbolOf(e.binaryOp) << " "
              << boundExpressionToString(*e.right) << ")";
            break;

        case BoundExprKind::UnaryOp:
            s << "(" << symbolOf(e.unaryOp)
              << (e.unaryOp == UnaryOperator::Not ? " " : "")
              << boundExpressionToString(*e.left) << ")";
            break;

        case BoundExprKind::FunctionCall:
        case BoundExprKind::Aggregate: {
            const std::string name = (e.kind == BoundExprKind::Aggregate)
                                         ? toString(e.aggregate)
                                         : e.functionName;
            s << name << "(";
            if (e.countStar) {
                s << "*";
            } else {
                for (size_t i = 0; i < e.arguments.size(); ++i) {
                    if (i) s << ", ";
                    s << boundExpressionToString(*e.arguments[i]);
                }
            }
            s << ")";
            break;
        }
    }
    return s.str();
}

}  // namespace qpe
