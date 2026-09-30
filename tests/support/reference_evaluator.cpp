#include "reference_evaluator.hpp"

#include <algorithm>
#include <cstdlib>
#include <stdexcept>
#include <sstream>

namespace qpe::test {

namespace {

/// Throw rather than abort: GoogleTest turns an escaped exception into a clean
/// failure for that one test, while abort() takes the whole binary down and hides
/// every later result — which once made a mutation-testing run report a mutant as
/// surviving when it had in fact crashed the suite.
[[noreturn]] void unsupported(const std::string& what) {
    throw std::runtime_error("reference evaluator: unsupported " + what);
}

double asDouble(const Value& v) {
    if (auto i = std::get_if<int64_t>(&v)) return static_cast<double>(*i);
    if (auto d = std::get_if<double>(&v))  return *d;
    unsupported("non-numeric operand");
}

bool isNumber(const Value& v) {
    return std::holds_alternative<int64_t>(v) || std::holds_alternative<double>(v);
}

/// -1, 0, +1. Numbers compare across int/float, as SQL does.
int compare(const Value& a, const Value& b) {
    if (isNumber(a) && isNumber(b)) {
        const double x = asDouble(a), y = asDouble(b);
        return x < y ? -1 : (x > y ? 1 : 0);
    }
    if (auto sa = std::get_if<std::string>(&a)) {
        const auto& sb = std::get<std::string>(b);
        return *sa < sb ? -1 : (*sa > sb ? 1 : 0);
    }
    if (auto ba = std::get_if<bool>(&a)) {
        const bool bb = std::get<bool>(b);
        return (*ba == bb) ? 0 : (*ba ? 1 : -1);
    }
    unsupported("comparison");
}

Value evalExpr(const BoundExpression& e, const EvalRow& row);

Value arithmetic(BinaryOperator op, const Value& a, const Value& b) {
    const bool ints = std::holds_alternative<int64_t>(a) && std::holds_alternative<int64_t>(b);
    if (ints) {
        const int64_t x = std::get<int64_t>(a), y = std::get<int64_t>(b);
        switch (op) {
            case BinaryOperator::Add:      return x + y;
            case BinaryOperator::Subtract: return x - y;
            case BinaryOperator::Multiply: return x * y;
            default: unsupported("integer operator");
        }
    }
    const double x = asDouble(a), y = asDouble(b);
    switch (op) {
        case BinaryOperator::Add:      return x + y;
        case BinaryOperator::Subtract: return x - y;
        case BinaryOperator::Multiply: return x * y;
        default: unsupported("float operator");
    }
}

Value evalExpr(const BoundExpression& e, const EvalRow& row) {
    switch (e.kind) {
        case BoundExprKind::Literal:
            switch (e.literalKind) {
                case LiteralKind::Integer: return e.intValue;
                case LiteralKind::Float:   return e.floatValue;
                case LiteralKind::String:  return e.literalText;
                case LiteralKind::Boolean: return e.boolValue;
                case LiteralKind::Null:    unsupported("NULL literal");
            }
            break;
        case BoundExprKind::ColumnRef: {
            auto it = row.columns.find({e.relation, e.columnIndex});
            if (it == row.columns.end()) {
                unsupported("reference to column " + boundExpressionToString(e) +
                            " not present in row — plan is malformed");
            }
            return it->second;
        }
        case BoundExprKind::Aggregate: {
            auto it = row.aggregates.find(boundExpressionToString(e));
            if (it == row.aggregates.end()) unsupported("aggregate not computed below");
            return it->second;
        }
        case BoundExprKind::BinaryOp: {
            const Value l = evalExpr(*e.left, row);
            const Value r = evalExpr(*e.right, row);
            switch (e.binaryOp) {
                case BinaryOperator::And: return std::get<bool>(l) && std::get<bool>(r);
                case BinaryOperator::Or:  return std::get<bool>(l) || std::get<bool>(r);
                case BinaryOperator::Equal:        return compare(l, r) == 0;
                case BinaryOperator::NotEqual:     return compare(l, r) != 0;
                case BinaryOperator::Less:         return compare(l, r) < 0;
                case BinaryOperator::Greater:      return compare(l, r) > 0;
                case BinaryOperator::LessEqual:    return compare(l, r) <= 0;
                case BinaryOperator::GreaterEqual: return compare(l, r) >= 0;
                default: return arithmetic(e.binaryOp, l, r);
            }
        }
        case BoundExprKind::UnaryOp: {
            const Value v = evalExpr(*e.left, row);
            if (e.unaryOp == UnaryOperator::Not) return !std::get<bool>(v);
            if (e.unaryOp == UnaryOperator::Negate) {
                if (auto i = std::get_if<int64_t>(&v)) return -*i;
                return -asDouble(v);
            }
            return v;
        }
        case BoundExprKind::FunctionCall:
            unsupported("scalar function");
    }
    unsupported("expression");
}

bool truthy(const BoundExpression& pred, const EvalRow& row) {
    return std::get<bool>(evalExpr(pred, row));
}

std::vector<EvalRow> evalNode(const PlanNode& n, const Database& db) {
    switch (n.op) {
        case LogicalOperatorType::LogicalScan: {
            std::vector<EvalRow> out;
            for (const auto& tuple : db.at(n.tableName)) {
                EvalRow r;
                for (size_t i = 0; i < tuple.size(); ++i) {
                    r.columns[{n.relation, static_cast<uint32_t>(i)}] = tuple[i];
                }
                out.push_back(std::move(r));
            }
            return out;
        }
        case LogicalOperatorType::LogicalFilter: {
            std::vector<EvalRow> out;
            for (auto& r : evalNode(*n.children[0], db)) {
                if (truthy(*n.predicate, r)) out.push_back(std::move(r));
            }
            return out;
        }
        case LogicalOperatorType::LogicalJoin: {
            // Nested loop, left outer loop: preserves the relative order of rows,
            // which is why optimized and original results can be compared exactly.
            const auto left  = evalNode(*n.children[0], db);
            const auto right = evalNode(*n.children[1], db);
            std::vector<EvalRow> out;
            for (const auto& l : left) {
                for (const auto& r : right) {
                    EvalRow joined = l;
                    for (const auto& kv : r.columns) joined.columns.insert(kv);
                    if (!n.predicate || truthy(*n.predicate, joined)) {
                        out.push_back(std::move(joined));
                    }
                }
            }
            return out;
        }
        case LogicalOperatorType::LogicalProject: {
            auto rows = evalNode(*n.children[0], db);
            for (auto& r : rows) {
                r.output.clear();
                for (const auto& e : n.projections) r.output.push_back(evalExpr(*e, r));
                // A projection really DROPS the columns it does not emit. This is
                // what lets the differential test catch over-pruning: if a rule
                // removes a column something above still reads, evaluation of that
                // reference aborts instead of quietly succeeding.
                std::map<std::pair<RelationId, uint32_t>, Value> kept;
                for (const auto& c : n.outputSchema.columns()) {
                    if (c.derived) continue;
                    auto it = r.columns.find({c.relation, c.columnIndex});
                    if (it != r.columns.end()) kept.insert(*it);
                }
                r.columns = std::move(kept);
            }
            return rows;
        }
        case LogicalOperatorType::LogicalSort: {
            auto rows = evalNode(*n.children[0], db);
            std::stable_sort(rows.begin(), rows.end(), [&](const EvalRow& a, const EvalRow& b) {
                for (size_t i = 0; i < n.sortKeys.size(); ++i) {
                    int c = compare(evalExpr(*n.sortKeys[i], a), evalExpr(*n.sortKeys[i], b));
                    if (n.sortDirections[i] == SortDirection::Descending) c = -c;
                    if (c != 0) return c < 0;
                }
                return false;
            });
            return rows;
        }
        case LogicalOperatorType::LogicalLimit: {
            auto rows = evalNode(*n.children[0], db);
            if (static_cast<int64_t>(rows.size()) > n.limitCount) rows.resize(n.limitCount);
            return rows;
        }
        case LogicalOperatorType::LogicalAggregate: {
            const auto input = evalNode(*n.children[0], db);
            // Groups in first-seen order, so output order is deterministic.
            std::vector<std::vector<Value>> keys;
            std::vector<std::vector<const EvalRow*>> members;
            for (const auto& r : input) {
                std::vector<Value> k;
                for (const auto& g : n.groupingKeys) k.push_back(evalExpr(*g, r));
                size_t idx = keys.size();
                for (size_t i = 0; i < keys.size(); ++i) {
                    bool same = true;
                    for (size_t j = 0; j < k.size() && same; ++j) same = compare(keys[i][j], k[j]) == 0;
                    if (same) { idx = i; break; }
                }
                if (idx == keys.size()) { keys.push_back(k); members.emplace_back(); }
                members[idx].push_back(&r);
            }
            // No GROUP BY: exactly one group, even over empty input.
            if (n.groupingKeys.empty() && keys.empty()) { keys.emplace_back(); members.emplace_back(); }

            std::vector<EvalRow> out;
            for (size_t gi = 0; gi < keys.size(); ++gi) {
                EvalRow r;
                for (size_t j = 0; j < n.groupingKeys.size(); ++j) {
                    const auto& g = *n.groupingKeys[j];
                    if (g.kind == BoundExprKind::ColumnRef) {
                        r.columns[{g.relation, g.columnIndex}] = keys[gi][j];
                    }
                }
                for (const auto& a : n.aggregates) {
                    const auto& rows = members[gi];
                    Value v = int64_t{0};
                    if (a->aggregate == AggregateFunction::Count) {
                        v = static_cast<int64_t>(rows.size());
                    } else {
                        if (rows.empty()) unsupported("SUM/MIN/MAX/AVG of empty group (NULL)");
                        std::vector<Value> vals;
                        for (const auto* m : rows) vals.push_back(evalExpr(*a->arguments[0], *m));
                        switch (a->aggregate) {
                            case AggregateFunction::Sum: {
                                Value s = vals[0];
                                for (size_t i = 1; i < vals.size(); ++i) s = arithmetic(BinaryOperator::Add, s, vals[i]);
                                v = s; break;
                            }
                            case AggregateFunction::Min:
                                v = *std::min_element(vals.begin(), vals.end(), [](const Value& x, const Value& y) { return compare(x, y) < 0; });
                                break;
                            case AggregateFunction::Max:
                                v = *std::max_element(vals.begin(), vals.end(), [](const Value& x, const Value& y) { return compare(x, y) < 0; });
                                break;
                            case AggregateFunction::Avg: {
                                double s = 0;
                                for (const auto& x : vals) s += asDouble(x);
                                v = s / static_cast<double>(vals.size());
                                break;
                            }
                            case AggregateFunction::Count: break;
                        }
                    }
                    r.aggregates[boundExpressionToString(*a)] = v;
                }
                out.push_back(std::move(r));
            }
            return out;
        }
    }
    unsupported("operator");
}

}  // namespace

std::vector<EvalRow> evaluatePlan(const PlanNode& root, const Database& db) {
    return evalNode(root, db);
}

std::vector<std::vector<Value>> queryResult(const PlanNode& root, const Database& db) {
    std::vector<std::vector<Value>> out;
    for (auto& r : evalNode(root, db)) out.push_back(std::move(r.output));
    return out;
}

std::string valueToString(const Value& v) {
    if (auto i = std::get_if<int64_t>(&v)) return std::to_string(*i);
    if (auto d = std::get_if<double>(&v)) { std::ostringstream s; s << *d; return s.str(); }
    if (auto b = std::get_if<bool>(&v)) return *b ? "TRUE" : "FALSE";
    return "'" + std::get<std::string>(v) + "'";
}

std::string rowsToString(const std::vector<std::vector<Value>>& rows) {
    std::ostringstream s;
    for (const auto& r : rows) {
        s << "(";
        for (size_t i = 0; i < r.size(); ++i) s << (i ? ", " : "") << valueToString(r[i]);
        s << ")\n";
    }
    return s.str();
}

}  // namespace qpe::test
