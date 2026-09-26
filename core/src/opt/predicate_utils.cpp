#include "predicate_utils.hpp"

#include <utility>

namespace qpe {

namespace {
void splitInto(const BoundExpression& e, std::vector<BoundExprPtr>& out) {
    if (e.kind == BoundExprKind::BinaryOp && e.binaryOp == BinaryOperator::And) {
        splitInto(*e.left, out);
        splitInto(*e.right, out);
        return;
    }
    out.push_back(e.clone());
}
}  // namespace

std::vector<BoundExprPtr> splitConjuncts(const BoundExpression& predicate) {
    std::vector<BoundExprPtr> out;
    splitInto(predicate, out);
    return out;
}

BoundExprPtr combineConjuncts(std::vector<BoundExprPtr> conjuncts) {
    if (conjuncts.empty()) return nullptr;
    BoundExprPtr acc = std::move(conjuncts[0]);
    for (size_t i = 1; i < conjuncts.size(); ++i) {
        auto node = std::make_unique<BoundExpression>(BoundExprKind::BinaryOp);
        node->binaryOp  = BinaryOperator::And;
        node->type      = DataType::Boolean;
        node->relations = acc->relations | conjuncts[i]->relations;
        node->location  = SourceLocation::merge(acc->location, conjuncts[i]->location);
        node->left      = std::move(acc);
        node->right     = std::move(conjuncts[i]);
        acc = std::move(node);
    }
    return acc;
}

bool isComputableFrom(const BoundExpression& expr, const Schema& schema) {
    switch (expr.kind) {
        case BoundExprKind::Literal:
            return true;
        case BoundExprKind::ColumnRef:
            for (const auto& c : schema.columns()) {
                if (!c.derived && c.relation == expr.relation &&
                    c.columnIndex == expr.columnIndex) {
                    return true;
                }
            }
            return false;
        case BoundExprKind::Aggregate: {
            const std::string display = boundExpressionToString(expr);
            for (const auto& c : schema.columns()) {
                if (c.derived && c.name == display) return true;
            }
            return false;
        }
        case BoundExprKind::BinaryOp:
            return isComputableFrom(*expr.left, schema) &&
                   isComputableFrom(*expr.right, schema);
        case BoundExprKind::UnaryOp:
            return isComputableFrom(*expr.left, schema);
        case BoundExprKind::FunctionCall:
            for (const auto& a : expr.arguments) {
                if (!isComputableFrom(*a, schema)) return false;
            }
            return true;
    }
    return false;
}

bool containsScalarFunction(const BoundExpression& expr) {
    if (expr.kind == BoundExprKind::FunctionCall) return true;
    if (expr.left  && containsScalarFunction(*expr.left))  return true;
    if (expr.right && containsScalarFunction(*expr.right)) return true;
    for (const auto& a : expr.arguments) {
        if (containsScalarFunction(*a)) return true;
    }
    return false;
}

void collectColumnRefs(const BoundExpression& expr,
                       std::vector<const BoundExpression*>& out) {
    if (expr.kind == BoundExprKind::ColumnRef) {
        out.push_back(&expr);
        return;
    }
    if (expr.left)  collectColumnRefs(*expr.left, out);
    if (expr.right) collectColumnRefs(*expr.right, out);
    for (const auto& a : expr.arguments) collectColumnRefs(*a, out);
}

}  // namespace qpe
