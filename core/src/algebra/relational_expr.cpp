#include "relational_expr.hpp"

#include <sstream>

namespace qpe {

namespace {

void renderInto(std::ostringstream& s, const RelationalExpr& e);

/// Comma-separated list of bound expressions.
std::string joinExprs(const std::vector<BoundExprPtr>& exprs) {
    std::ostringstream s;
    for (size_t i = 0; i < exprs.size(); ++i) {
        if (i) s << ", ";
        s << boundExpressionToString(*exprs[i]);
    }
    return s.str();
}

void renderInto(std::ostringstream& s, const RelationalExpr& e) {
    switch (e.op) {
        case RelationalOperator::TableScan:
            // A scan renders as the relation name; the alias is shown only when
            // the user wrote one, to keep the notation uncluttered.
            s << e.tableName;
            if (!e.alias.empty() && e.alias != e.tableName) s << " AS " << e.alias;
            break;

        case RelationalOperator::Selection:
            s << symbolOf(e.op) << "_{" << boundExpressionToString(*e.predicate) << "}(";
            renderInto(s, *e.operands[0]);
            s << ")";
            break;

        case RelationalOperator::Projection: {
            s << symbolOf(e.op) << "_{";
            for (size_t i = 0; i < e.projections.size(); ++i) {
                if (i) s << ", ";
                s << (i < e.projectionNames.size() && !e.projectionNames[i].empty()
                          ? e.projectionNames[i]
                          : boundExpressionToString(*e.projections[i]));
            }
            s << "}(";
            renderInto(s, *e.operands[0]);
            s << ")";
            break;
        }

        case RelationalOperator::Join:
            s << "(";
            renderInto(s, *e.operands[0]);
            s << " " << symbolOf(e.op);
            if (e.predicate) s << "_{" << boundExpressionToString(*e.predicate) << "}";
            s << " ";
            renderInto(s, *e.operands[1]);
            s << ")";
            break;

        case RelationalOperator::Aggregate:
            // γ_{grouping keys; aggregates}(R) — the standard notation.
            s << symbolOf(e.op) << "_{" << joinExprs(e.groupingKeys) << "; "
              << joinExprs(e.aggregates) << "}(";
            renderInto(s, *e.operands[0]);
            s << ")";
            break;

        case RelationalOperator::Sort:
            s << symbolOf(e.op) << "_{";
            for (size_t i = 0; i < e.sortKeys.size(); ++i) {
                if (i) s << ", ";
                s << boundExpressionToString(*e.sortKeys[i]);
                if (i < e.sortDirections.size()) s << " " << toString(e.sortDirections[i]);
            }
            s << "}(";
            renderInto(s, *e.operands[0]);
            s << ")";
            break;

        case RelationalOperator::Limit:
            s << "limit_{" << e.limitCount << "}(";
            renderInto(s, *e.operands[0]);
            s << ")";
            break;
    }
}

void renderTreeInto(std::ostringstream& s, const RelationalExpr& e,
                    const std::string& prefix, bool isLast, bool isRoot) {
    std::ostringstream label;
    switch (e.op) {
        case RelationalOperator::TableScan:
            label << e.tableName;
            if (!e.alias.empty() && e.alias != e.tableName) label << " AS " << e.alias;
            break;
        case RelationalOperator::Selection:
            label << symbolOf(e.op) << " [" << boundExpressionToString(*e.predicate) << "]";
            break;
        case RelationalOperator::Projection: {
            label << symbolOf(e.op) << " [";
            for (size_t i = 0; i < e.projections.size(); ++i) {
                if (i) label << ", ";
                label << (i < e.projectionNames.size() && !e.projectionNames[i].empty()
                              ? e.projectionNames[i]
                              : boundExpressionToString(*e.projections[i]));
            }
            label << "]";
            break;
        }
        case RelationalOperator::Join:
            label << symbolOf(e.op) << " [" << toString(e.joinType);
            if (e.predicate) label << ", " << boundExpressionToString(*e.predicate);
            label << "]";
            break;
        case RelationalOperator::Aggregate:
            label << symbolOf(e.op) << " [group: " << joinExprs(e.groupingKeys)
                  << "; agg: " << joinExprs(e.aggregates) << "]";
            break;
        case RelationalOperator::Sort: {
            label << symbolOf(e.op) << " [";
            for (size_t i = 0; i < e.sortKeys.size(); ++i) {
                if (i) label << ", ";
                label << boundExpressionToString(*e.sortKeys[i]);
                if (i < e.sortDirections.size()) label << " " << toString(e.sortDirections[i]);
            }
            label << "]";
            break;
        }
        case RelationalOperator::Limit:
            label << "limit [" << e.limitCount << "]";
            break;
    }

    if (isRoot) {
        s << label.str() << "\n";
    } else {
        s << prefix << (isLast ? "└── " : "├── ")
          << label.str() << "\n";
    }
    const std::string childPrefix =
        isRoot ? "" : prefix + (isLast ? "    " : "│   ");

    for (size_t i = 0; i < e.operands.size(); ++i) {
        renderTreeInto(s, *e.operands[i], childPrefix, i + 1 == e.operands.size(), false);
    }
}

}  // namespace

std::string renderRelationalAlgebra(const RelationalExpr& expr) {
    std::ostringstream s;
    renderInto(s, expr);
    return s.str();
}

std::string renderRelationalAlgebraTree(const RelationalExpr& expr) {
    std::ostringstream s;
    renderTreeInto(s, expr, "", true, true);
    return s.str();
}

}  // namespace qpe
