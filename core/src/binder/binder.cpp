#include "binder.hpp"

#include <functional>
#include <sstream>
#include <utility>

namespace qpe {

namespace {

/// Is this operator a comparison (as opposed to arithmetic or logical)?
bool isComparison(BinaryOperator op) {
    switch (op) {
        case BinaryOperator::Equal:
        case BinaryOperator::NotEqual:
        case BinaryOperator::Less:
        case BinaryOperator::Greater:
        case BinaryOperator::LessEqual:
        case BinaryOperator::GreaterEqual:
            return true;
        default:
            return false;
    }
}

bool isLogical(BinaryOperator op) {
    return op == BinaryOperator::And || op == BinaryOperator::Or;
}

DataType literalType(LiteralKind k) {
    switch (k) {
        case LiteralKind::Integer: return DataType::Integer;
        case LiteralKind::Float:   return DataType::Float;
        case LiteralKind::String:  return DataType::String;
        case LiteralKind::Boolean: return DataType::Boolean;
        case LiteralKind::Null:    return DataType::Unknown;
    }
    return DataType::Unknown;
}

/// Two types are comparable if they are the same, both numeric, or either is
/// Unknown (NULL literals, and expressions we could not type). We are
/// deliberately permissive: this is a planner, not a type checker, and
/// rejecting a query the user could run in PostgreSQL would be worse than
/// letting it through.
bool comparable(DataType a, DataType b) {
    if (a == DataType::Unknown || b == DataType::Unknown) return true;
    if (a == b) return true;
    return isNumeric(a) && isNumeric(b);
}

}  // namespace

Binder::Binder(const Catalog& catalog, std::string source)
    : catalog_(catalog), source_(std::move(source)) {}

void Binder::error(const std::string& message, const SourceLocation& loc,
                   const std::string& hint) {
    Diagnostic d;
    d.stage    = DiagnosticStage::Binder;
    d.message  = message;
    d.location = loc;
    d.hint     = hint;
    errors_.push_back(std::move(d));
}

// ------------------------------------------------------------------- FROM ---

bool Binder::bindFromClause(const SelectStatement& stmt, BoundQuery& query) {
    if (!stmt.fromTable.has_value()) {
        error("Query has no FROM clause", stmt.location);
        return false;
    }

    auto bindTable = [&](const TableRef& ref, RelationId& outId) -> bool {
        const TableDefinition* def = catalog_.findTable(ref.tableName);
        if (def == nullptr) {
            error("Unknown table '" + ref.tableName + "'", ref.location,
                  "Check the table name, or add it to the catalog.");
            return false;
        }
        if (nextRelationId_ >= kMaxRelations) {
            error("Too many relations in one query (limit " +
                      std::to_string(kMaxRelations) + ")", ref.location);
            return false;
        }

        BoundRelation rel;
        rel.id               = nextRelationId_++;
        rel.tableName        = ref.tableName;
        rel.alias            = ref.effectiveName();  // alias if given, else table name
        rel.definition       = def;
        rel.hasExplicitAlias = ref.alias.has_value();

        outId = rel.id;
        if (!query.scope.addRelation(std::move(rel))) {
            error("Duplicate table alias '" + ref.effectiveName() + "'", ref.location,
                  "Give each table a distinct alias.");
            return false;
        }
        return true;
    };

    if (!bindTable(*stmt.fromTable, query.baseRelation)) return false;

    // Joins are bound in order. Each right-hand table joins the scope before its
    // ON condition is bound, so the condition can reference both sides.
    for (const auto& join : stmt.joins) {
        BoundJoin bj;
        bj.type = join.type;
        if (!bindTable(join.table, bj.relation)) return false;

        if (join.onCondition) {
            bj.condition = bindExpression(*join.onCondition);
            if (!bj.condition) return false;
            if (bj.condition->type != DataType::Boolean &&
                bj.condition->type != DataType::Unknown) {
                error("JOIN condition must be a boolean expression, but has type " +
                          std::string(toString(bj.condition->type)),
                      join.onCondition->location);
                return false;
            }
        }
        query.joins.push_back(std::move(bj));
    }
    return true;
}

// ------------------------------------------------------------ expressions ---

BoundExprPtr Binder::bindExpression(const Expression& expr) {
    switch (expr.kind) {
        case ExprKind::Literal:      return bindLiteral(expr);
        case ExprKind::ColumnRef:    return bindColumnRef(expr);
        case ExprKind::BinaryOp:     return bindBinaryOp(expr);
        case ExprKind::UnaryOp:      return bindUnaryOp(expr);
        case ExprKind::FunctionCall: return bindFunctionCall(expr);
        case ExprKind::Star:
            // A bare `*` outside the select list (e.g. `WHERE *`) is nonsense.
            // `SELECT *` is expanded before we get here, and `COUNT(*)` is
            // handled inside bindFunctionCall.
            error("'*' is not valid in this position", expr.location);
            return nullptr;
    }
    return nullptr;
}

BoundExprPtr Binder::bindLiteral(const Expression& expr) {
    auto b = std::make_unique<BoundExpression>(BoundExprKind::Literal);
    b->location    = expr.location;
    b->literalKind = expr.literalKind;
    b->literalText = expr.literalText;
    b->intValue    = expr.intValue;
    b->floatValue  = expr.floatValue;
    b->boolValue   = expr.boolValue;
    b->type        = literalType(expr.literalKind);
    b->relations   = 0;   // a literal references no relation
    return b;
}

BoundExprPtr Binder::bindColumnRef(const Expression& expr) {
    Scope::Resolution res;

    if (expr.qualifier.has_value()) {
        const std::string& q = *expr.qualifier;
        if (!scope_->hasQualifier(q)) {
            // Distinguish "no such table in this query" from "that table has no
            // such column" — the two mistakes need different advice.
            std::ostringstream hint;
            hint << "Known table names in this query: ";
            bool first = true;
            for (const auto& r : scope_->relations()) {
                if (!first) hint << ", ";
                hint << r.alias;
                first = false;
            }
            hint << ".";
            error("Unknown table or alias '" + q + "'", expr.location, hint.str());
            return nullptr;
        }
        res = scope_->resolveQualified(q, expr.columnName);
        if (res.status == Scope::Status::NotFound) {
            error("Column '" + expr.columnName + "' does not exist in '" + q + "'",
                  expr.location);
            return nullptr;
        }
    } else {
        res = scope_->resolveUnqualified(expr.columnName);
        if (res.status == Scope::Status::NotFound) {
            error("Unknown column '" + expr.columnName + "'", expr.location,
                  "Check the spelling, or qualify it with a table name.");
            return nullptr;
        }
        if (res.status == Scope::Status::Ambiguous) {
            std::ostringstream hint;
            hint << "It could mean ";
            for (size_t i = 0; i < res.candidates.size(); ++i) {
                if (i) hint << " or ";
                hint << res.candidates[i];
            }
            hint << ". Qualify it explicitly.";
            error("Ambiguous column reference '" + expr.columnName + "'",
                  expr.location, hint.str());
            return nullptr;
        }
    }

    auto b = std::make_unique<BoundExpression>(BoundExprKind::ColumnRef);
    b->location    = expr.location;
    b->relation    = res.relation;
    b->columnIndex = res.columnIndex;
    b->columnName  = res.columnName;
    b->qualifier   = res.qualifier;
    b->type        = res.type;
    // The whole point: a column reference contributes exactly its own relation
    // to the set. Everything above is a union of these.
    b->relations   = relationSetOf(res.relation);
    return b;
}

BoundExprPtr Binder::bindBinaryOp(const Expression& expr) {
    auto lhs = bindExpression(*expr.left);
    if (!lhs) return nullptr;
    auto rhs = bindExpression(*expr.right);
    if (!rhs) return nullptr;

    const DataType lt = lhs->type;
    const DataType rt = rhs->type;
    DataType result = DataType::Unknown;

    if (isComparison(expr.binaryOp)) {
        if (!comparable(lt, rt)) {
            error(std::string("Cannot compare ") + toString(lt) + " with " + toString(rt),
                  expr.location,
                  "The operands of a comparison must have compatible types.");
            return nullptr;
        }
        result = DataType::Boolean;
    } else if (isLogical(expr.binaryOp)) {
        auto requireBool = [&](const BoundExpression& e) {
            if (e.type != DataType::Boolean && e.type != DataType::Unknown) {
                error(std::string("Operand of ") + symbolOf(expr.binaryOp) +
                          " must be BOOLEAN, but has type " + toString(e.type),
                      e.location);
                return false;
            }
            return true;
        };
        if (!requireBool(*lhs) || !requireBool(*rhs)) return nullptr;
        result = DataType::Boolean;
    } else {
        // Arithmetic.
        result = arithmeticResultType(lt, rt);
        if (result == DataType::Unknown && lt != DataType::Unknown &&
            rt != DataType::Unknown) {
            error(std::string("Cannot apply '") + symbolOf(expr.binaryOp) + "' to " +
                      toString(lt) + " and " + toString(rt),
                  expr.location, "Arithmetic requires numeric operands.");
            return nullptr;
        }
    }

    auto b = std::make_unique<BoundExpression>(BoundExprKind::BinaryOp);
    b->location  = expr.location;
    b->binaryOp  = expr.binaryOp;
    b->type      = result;
    // RelationSet is a bottom-up union. This single line is what Milestone 4's
    // pushdown-validity test rests on.
    b->relations = lhs->relations | rhs->relations;
    b->left      = std::move(lhs);
    b->right     = std::move(rhs);
    return b;
}

BoundExprPtr Binder::bindUnaryOp(const Expression& expr) {
    auto operand = bindExpression(*expr.left);
    if (!operand) return nullptr;

    DataType result = DataType::Unknown;
    switch (expr.unaryOp) {
        case UnaryOperator::Not:
            if (operand->type != DataType::Boolean && operand->type != DataType::Unknown) {
                error(std::string("NOT requires a BOOLEAN operand, but found ") +
                          toString(operand->type),
                      expr.location);
                return nullptr;
            }
            result = DataType::Boolean;
            break;
        case UnaryOperator::Negate:
        case UnaryOperator::Plus:
            if (!isNumeric(operand->type) && operand->type != DataType::Unknown) {
                error(std::string("Unary '") + symbolOf(expr.unaryOp) +
                          "' requires a numeric operand, but found " +
                          toString(operand->type),
                      expr.location);
                return nullptr;
            }
            result = operand->type;
            break;
    }

    auto b = std::make_unique<BoundExpression>(BoundExprKind::UnaryOp);
    b->location  = expr.location;
    b->unaryOp   = expr.unaryOp;
    b->type      = result;
    b->relations = operand->relations;
    b->left      = std::move(operand);
    return b;
}

BoundExprPtr Binder::bindFunctionCall(const Expression& expr) {
    const auto agg = lookupAggregate(expr.functionName);

    if (agg.has_value()) {
        auto b = std::make_unique<BoundExpression>(BoundExprKind::Aggregate);
        b->location  = expr.location;
        b->aggregate = *agg;
        b->functionName = expr.functionName;

        if (expr.starArgument) {
            // COUNT(*) is the only aggregate that takes a star.
            if (*agg != AggregateFunction::Count) {
                error(std::string(toString(*agg)) + "(*) is not valid", expr.location,
                      "Only COUNT supports '*'. Name a column instead.");
                return nullptr;
            }
            b->countStar = true;
            b->type      = DataType::Integer;
            b->relations = 0;  // COUNT(*) counts rows; it reads no column
            return b;
        }

        if (expr.arguments.size() != 1) {
            error(std::string(toString(*agg)) + " expects exactly one argument, got " +
                      std::to_string(expr.arguments.size()),
                  expr.location);
            return nullptr;
        }

        auto arg = bindExpression(*expr.arguments[0]);
        if (!arg) return nullptr;

        if (arg->containsAggregate()) {
            error("Aggregate functions cannot be nested", expr.location);
            return nullptr;
        }

        switch (*agg) {
            case AggregateFunction::Count:
                b->type = DataType::Integer;
                break;
            case AggregateFunction::Sum:
            case AggregateFunction::Avg:
                if (!isNumeric(arg->type) && arg->type != DataType::Unknown) {
                    error(std::string(toString(*agg)) + " requires a numeric argument, "
                          "but found " + toString(arg->type), expr.location);
                    return nullptr;
                }
                // AVG of integers is a float; SUM preserves the input type.
                b->type = (*agg == AggregateFunction::Avg) ? DataType::Float : arg->type;
                break;
            case AggregateFunction::Min:
            case AggregateFunction::Max:
                b->type = arg->type;   // MIN/MAX preserve the input type
                break;
        }

        b->relations = arg->relations;
        b->arguments.push_back(std::move(arg));
        return b;
    }

    // Non-aggregate scalar function. We do not have a function catalog yet, so
    // we accept any name and leave the result type Unknown. This is a
    // deliberate gap, documented in the milestone report: adding a signature
    // table is a Milestone 6 concern, when the cost model starts caring.
    if (expr.starArgument) {
        error("'" + expr.functionName + "(*)' is not valid", expr.location,
              "Only COUNT supports '*'.");
        return nullptr;
    }

    auto b = std::make_unique<BoundExpression>(BoundExprKind::FunctionCall);
    b->location     = expr.location;
    b->functionName = expr.functionName;
    b->type         = DataType::Unknown;
    for (const auto& a : expr.arguments) {
        auto bound = bindExpression(*a);
        if (!bound) return nullptr;
        b->relations |= bound->relations;
        b->arguments.push_back(std::move(bound));
    }
    return b;
}

// ------------------------------------------------------------ select list ---

bool Binder::bindSelectList(const SelectStatement& stmt, BoundQuery& query) {
    if (stmt.selectAll) {
        // Expand `*` here, once, so nothing downstream ever sees a star.
        for (const auto& col : scope_->allColumns()) {
            auto b = std::make_unique<BoundExpression>(BoundExprKind::ColumnRef);
            b->relation    = col.relation;
            b->columnIndex = col.columnIndex;
            b->columnName  = col.name;
            b->qualifier   = col.qualifier;
            b->type        = col.type;
            b->relations   = relationSetOf(col.relation);

            BoundSelectItem item;
            item.outputName = col.displayName();
            item.expression = std::move(b);
            query.selectList.push_back(std::move(item));
        }
        return true;
    }

    for (const auto& astItem : stmt.selectList) {
        auto bound = bindExpression(*astItem.expression);
        if (!bound) return false;

        BoundSelectItem item;
        item.alias = astItem.alias;
        item.outputName = astItem.alias.has_value()
                              ? *astItem.alias
                              : boundExpressionToString(*bound);
        // A plain column reference displays as `u.name`, not `(u.name)`.
        if (!astItem.alias.has_value() && bound->kind == BoundExprKind::ColumnRef) {
            item.outputName = bound->qualifier.empty()
                                  ? bound->columnName
                                  : bound->qualifier + "." + bound->columnName;
        }
        collectAggregates(*bound, query);
        item.expression = std::move(bound);
        query.selectList.push_back(std::move(item));
    }
    return true;
}

void Binder::collectAggregates(const BoundExpression& e, BoundQuery& query) {
    if (e.kind == BoundExprKind::Aggregate) {
        const std::string key = boundExpressionToString(e);
        for (const auto& existing : query.aggregates) {
            if (boundExpressionToString(*existing) == key) return;  // already have it
        }
        query.aggregates.push_back(e.clone());
        return;
    }
    if (e.left)  collectAggregates(*e.left, query);
    if (e.right) collectAggregates(*e.right, query);
    for (const auto& a : e.arguments) collectAggregates(*a, query);
}

bool Binder::bindGroupBy(const SelectStatement& stmt, BoundQuery& query) {
    for (const auto& g : stmt.groupBy) {
        auto bound = bindExpression(*g);
        if (!bound) return false;
        if (bound->containsAggregate()) {
            error("Aggregate functions are not allowed in GROUP BY", g->location,
                  "Group by a column, then use the aggregate in the SELECT list.");
            return false;
        }
        query.groupBy.push_back(std::move(bound));
    }
    return true;
}

bool Binder::bindOrderBy(const SelectStatement& stmt, BoundQuery& query) {
    for (const auto& o : stmt.orderBy) {
        auto bound = bindExpression(*o.expression);
        if (!bound) return false;
        collectAggregates(*bound, query);
        BoundOrderByItem item;
        item.direction  = o.direction;
        item.expression = std::move(bound);
        query.orderBy.push_back(std::move(item));
    }
    return true;
}

bool Binder::validateAggregation(BoundQuery& query, const SelectStatement& stmt) {
    query.hasAggregation = !query.groupBy.empty() || !query.aggregates.empty();
    if (!query.hasAggregation) return true;

    // With aggregation, every select expression must be either an aggregate or
    // built only from grouping keys. `SELECT name, COUNT(*) FROM users` without
    // `GROUP BY name` is the error this catches.
    auto isGroupingKey = [&](const BoundExpression& e) {
        const std::string key = boundExpressionToString(e);
        for (const auto& g : query.groupBy) {
            if (boundExpressionToString(*g) == key) return true;
        }
        return false;
    };

    // Recursive check: an expression is valid if it is an aggregate, a grouping
    // key, a literal, or built entirely from valid sub-expressions.
    std::function<bool(const BoundExpression&, const BoundExpression*&)> check =
        [&](const BoundExpression& e, const BoundExpression*& offender) -> bool {
        if (e.kind == BoundExprKind::Aggregate) return true;
        if (isGroupingKey(e)) return true;
        if (e.kind == BoundExprKind::Literal) return true;
        if (e.kind == BoundExprKind::ColumnRef) {
            offender = &e;
            return false;   // a bare column that is not a grouping key
        }
        if (e.left  && !check(*e.left,  offender)) return false;
        if (e.right && !check(*e.right, offender)) return false;
        for (const auto& a : e.arguments) {
            if (!check(*a, offender)) return false;
        }
        return true;
    };

    // ORDER BY runs after aggregation, so it is subject to the same rule as the
    // select list (Milestone 4 fix: previously only the select list was checked,
    // so `... GROUP BY user_id ORDER BY amount` produced an invalid plan).
    std::vector<const BoundExpression*> toCheck;
    for (const auto& item : query.selectList) toCheck.push_back(item.expression.get());
    for (const auto& item : query.orderBy)    toCheck.push_back(item.expression.get());

    for (size_t i = 0; i < toCheck.size(); ++i) {
        const BoundExpression* offender = nullptr;
        if (!check(*toCheck[i], offender) && offender != nullptr) {
            const std::string display = offender->qualifier.empty()
                                            ? offender->columnName
                                            : offender->qualifier + "." + offender->columnName;
            error("Column '" + display +
                      "' must appear in the GROUP BY clause or be used in an "
                      "aggregate function",
                  offender->location,
                  "Add it to GROUP BY, or wrap it in an aggregate such as MIN().");
            return false;
        }
    }
    (void)stmt;
    return true;
}

// ------------------------------------------------------------------- bind ---

Result<BoundQueryPtr> Binder::bind(const SelectStatement& stmt) {
    auto query = std::make_unique<BoundQuery>();
    scope_ = &query->scope;

    const bool okFrom = bindFromClause(stmt, *query);
    if (okFrom) {
        // Order matters only for error quality, not semantics: binding the
        // select list first gives better messages for the common case.
        bool ok = bindSelectList(stmt, *query);
        if (ok && stmt.whereClause) {
            query->whereClause = bindExpression(*stmt.whereClause);
            if (!query->whereClause) {
                ok = false;
            } else if (query->whereClause->type != DataType::Boolean &&
                       query->whereClause->type != DataType::Unknown) {
                error("WHERE clause must be a boolean expression, but has type " +
                          std::string(toString(query->whereClause->type)),
                      stmt.whereClause->location);
                ok = false;
            } else if (query->whereClause->containsAggregate()) {
                // The textbook rule: aggregates are computed after WHERE, so a
                // WHERE cannot reference one. That is what HAVING is for.
                error("Aggregate functions are not allowed in WHERE",
                      stmt.whereClause->location,
                      "Use HAVING to filter on an aggregate (not yet supported).");
                ok = false;
            }
        }
        if (ok) ok = bindGroupBy(stmt, *query);
        if (ok) ok = bindOrderBy(stmt, *query);
        if (ok) ok = validateAggregation(*query, stmt);
    }

    query->limit = stmt.limit;
    scope_ = nullptr;

    if (!errors_.empty()) {
        return Result<BoundQueryPtr>::failure(errors_);
    }
    return Result<BoundQueryPtr>::success(std::move(query));
}

}  // namespace qpe
