#include "ast_printer.hpp"

#include <sstream>

namespace qpe {

namespace {

/// Accumulates lines with box-drawing prefixes.
///
/// `prefix` is the indentation carried down from ancestors; `isLast` decides
/// whether this node gets a corner or a tee.
class TreePrinter {
public:
    std::string result() const { return out_.str(); }

    void node(const std::string& prefix, bool isLast, const std::string& label,
              const std::string& childPrefixOut, bool isRoot = false) {
        if (isRoot) {
            out_ << label << "\n";
            return;
        }
        out_ << prefix << (isLast ? "└── " : "├── ") << label << "\n";
        (void)childPrefixOut;
    }

    static std::string childPrefix(const std::string& prefix, bool isLast) {
        return prefix + (isLast ? "    " : "│   ");
    }

    std::ostringstream out_;
};

std::string literalLabel(const Expression& e) {
    std::ostringstream s;
    s << "Literal(" << toString(e.literalKind) << ", ";
    switch (e.literalKind) {
        case LiteralKind::Integer: s << e.intValue; break;
        case LiteralKind::Float:   s << e.literalText; break;
        case LiteralKind::String:  s << "'" << e.literalText << "'"; break;
        case LiteralKind::Boolean: s << (e.boolValue ? "TRUE" : "FALSE"); break;
        case LiteralKind::Null:    s << "NULL"; break;
    }
    s << ")";
    return s.str();
}

std::string columnLabel(const Expression& e) {
    std::ostringstream s;
    s << "ColumnRef(";
    if (e.qualifier.has_value()) s << "table=" << *e.qualifier << ", ";
    s << "column=" << e.columnName << ")";
    return s.str();
}

std::string exprLabel(const Expression& e) {
    switch (e.kind) {
        case ExprKind::Literal:   return literalLabel(e);
        case ExprKind::ColumnRef: return columnLabel(e);
        case ExprKind::BinaryOp:
            return std::string("BinaryExpression(") + symbolOf(e.binaryOp) + ")";
        case ExprKind::UnaryOp:
            return std::string("UnaryExpression(") + symbolOf(e.unaryOp) + ")";
        case ExprKind::FunctionCall:
            return "FunctionCall(" + e.functionName + (e.starArgument ? ", *" : "") + ")";
        case ExprKind::Star: return "Star(*)";
    }
    return "Unknown";
}

void printExpr(TreePrinter& tp, const Expression& e, const std::string& prefix, bool isLast) {
    tp.node(prefix, isLast, exprLabel(e), "");
    const std::string cp = TreePrinter::childPrefix(prefix, isLast);

    switch (e.kind) {
        case ExprKind::BinaryOp:
            if (e.left)  printExpr(tp, *e.left,  cp, false);
            if (e.right) printExpr(tp, *e.right, cp, true);
            break;
        case ExprKind::UnaryOp:
            if (e.left) printExpr(tp, *e.left, cp, true);
            break;
        case ExprKind::FunctionCall:
            for (size_t i = 0; i < e.arguments.size(); ++i) {
                printExpr(tp, *e.arguments[i], cp, i + 1 == e.arguments.size());
            }
            break;
        case ExprKind::Literal:
        case ExprKind::ColumnRef:
        case ExprKind::Star:
            break;  // leaves
    }
}

}  // namespace

std::string expressionToSql(const Expression& e) {
    std::ostringstream s;
    switch (e.kind) {
        case ExprKind::Literal:
            if (e.literalKind == LiteralKind::String) s << "'" << e.literalText << "'";
            else if (e.literalKind == LiteralKind::Integer) s << e.intValue;
            else s << e.literalText;
            break;
        case ExprKind::ColumnRef:
            if (e.qualifier.has_value()) s << *e.qualifier << ".";
            s << e.columnName;
            break;
        case ExprKind::BinaryOp:
            s << "(" << expressionToSql(*e.left) << " " << symbolOf(e.binaryOp)
              << " " << expressionToSql(*e.right) << ")";
            break;
        case ExprKind::UnaryOp:
            s << "(" << symbolOf(e.unaryOp)
              << (e.unaryOp == UnaryOperator::Not ? " " : "")
              << expressionToSql(*e.left) << ")";
            break;
        case ExprKind::FunctionCall: {
            s << e.functionName << "(";
            if (e.starArgument) {
                s << "*";
            } else {
                for (size_t i = 0; i < e.arguments.size(); ++i) {
                    if (i) s << ", ";
                    s << expressionToSql(*e.arguments[i]);
                }
            }
            s << ")";
            break;
        }
        case ExprKind::Star:
            s << "*";
            break;
    }
    return s.str();
}

std::string printExpression(const Expression& e) {
    TreePrinter tp;
    printExpr(tp, e, "", true);
    return tp.result();
}

std::string printAst(const SelectStatement& stmt) {
    TreePrinter tp;
    tp.node("", true, "SelectStatement", "", /*isRoot=*/true);

    // Work out which top-level sections exist, so the last one gets a corner.
    struct Section { const char* name; bool present; };
    const Section sections[] = {
        {"SelectList", true},
        {"From",       stmt.fromTable.has_value()},
        {"Joins",      !stmt.joins.empty()},
        {"Where",      stmt.whereClause != nullptr},
        {"GroupBy",    !stmt.groupBy.empty()},
        {"OrderBy",    !stmt.orderBy.empty()},
        {"Limit",      stmt.limit.has_value()},
    };
    int lastPresent = -1;
    for (int i = 0; i < 7; ++i) if (sections[i].present) lastPresent = i;

    auto isLastSection = [&](int i) { return i == lastPresent; };

    // --- SelectList ---
    {
        const bool last = isLastSection(0);
        tp.node("", last, "SelectList", "");
        const std::string cp = TreePrinter::childPrefix("", last);
        if (stmt.selectAll) {
            tp.node(cp, true, "Star(*)", "");
        } else {
            for (size_t i = 0; i < stmt.selectList.size(); ++i) {
                const bool lastItem = (i + 1 == stmt.selectList.size());
                const auto& item = stmt.selectList[i];
                std::string label = "SelectItem";
                if (item.alias.has_value()) label += "(alias=" + *item.alias + ")";
                tp.node(cp, lastItem, label, "");
                const std::string icp = TreePrinter::childPrefix(cp, lastItem);
                printExpr(tp, *item.expression, icp, true);
            }
        }
    }

    // --- From ---
    if (stmt.fromTable.has_value()) {
        const bool last = isLastSection(1);
        tp.node("", last, "From", "");
        const std::string cp = TreePrinter::childPrefix("", last);
        std::string label = "Table(" + stmt.fromTable->tableName;
        if (stmt.fromTable->alias.has_value()) label += " AS " + *stmt.fromTable->alias;
        label += ")";
        tp.node(cp, true, label, "");
    }

    // --- Joins ---
    if (!stmt.joins.empty()) {
        const bool last = isLastSection(2);
        tp.node("", last, "Joins", "");
        const std::string cp = TreePrinter::childPrefix("", last);
        for (size_t i = 0; i < stmt.joins.size(); ++i) {
            const bool lastJoin = (i + 1 == stmt.joins.size());
            const auto& j = stmt.joins[i];
            std::string label = std::string("Join(") + toString(j.type) + ")";
            tp.node(cp, lastJoin, label, "");
            const std::string jcp = TreePrinter::childPrefix(cp, lastJoin);

            std::string tl = "Table(" + j.table.tableName;
            if (j.table.alias.has_value()) tl += " AS " + *j.table.alias;
            tl += ")";
            tp.node(jcp, false, tl, "");

            tp.node(jcp, true, "On", "");
            const std::string ocp = TreePrinter::childPrefix(jcp, true);
            if (j.onCondition) printExpr(tp, *j.onCondition, ocp, true);
        }
    }

    // --- Where ---
    if (stmt.whereClause) {
        const bool last = isLastSection(3);
        tp.node("", last, "Where", "");
        printExpr(tp, *stmt.whereClause, TreePrinter::childPrefix("", last), true);
    }

    // --- GroupBy ---
    if (!stmt.groupBy.empty()) {
        const bool last = isLastSection(4);
        tp.node("", last, "GroupBy", "");
        const std::string cp = TreePrinter::childPrefix("", last);
        for (size_t i = 0; i < stmt.groupBy.size(); ++i) {
            printExpr(tp, *stmt.groupBy[i], cp, i + 1 == stmt.groupBy.size());
        }
    }

    // --- OrderBy ---
    if (!stmt.orderBy.empty()) {
        const bool last = isLastSection(5);
        tp.node("", last, "OrderBy", "");
        const std::string cp = TreePrinter::childPrefix("", last);
        for (size_t i = 0; i < stmt.orderBy.size(); ++i) {
            const bool lastItem = (i + 1 == stmt.orderBy.size());
            tp.node(cp, lastItem,
                    std::string("OrderByItem(") + toString(stmt.orderBy[i].direction) + ")", "");
            printExpr(tp, *stmt.orderBy[i].expression,
                      TreePrinter::childPrefix(cp, lastItem), true);
        }
    }

    // --- Limit ---
    if (stmt.limit.has_value()) {
        tp.node("", isLastSection(6), "Limit(" + std::to_string(*stmt.limit) + ")", "");
    }

    return tp.result();
}

}  // namespace qpe
