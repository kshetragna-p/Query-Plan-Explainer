#include "serialize_plan.hpp"

namespace qpe {

namespace {

void writeLocation(JsonWriter& w, const SourceLocation& loc) {
    w.key("location");
    w.beginObject();
    w.field("line",   static_cast<int64_t>(loc.line));
    w.field("column", static_cast<int64_t>(loc.column));
    w.field("offset", static_cast<int64_t>(loc.offset));
    w.field("length", static_cast<int64_t>(loc.length));
    w.endObject();
}

/// RelationSet is emitted as an array of relation IDs rather than a raw 64-bit
/// integer: JSON numbers are doubles in JavaScript, so a bitmask above 2^53
/// would silently lose precision in the frontend. An array is also far easier
/// to read when debugging.
void writeRelationSet(JsonWriter& w, RelationSet set) {
    w.key("relations");
    w.beginArray();
    for (uint32_t i = 0; i < kMaxRelations; ++i) {
        if (relationSetContains(set, i)) w.value(static_cast<int64_t>(i));
    }
    w.endArray();
}

void writeExprList(JsonWriter& w, const char* key,
                   const std::vector<BoundExprPtr>& exprs) {
    w.key(key);
    w.beginArray();
    for (const auto& e : exprs) serializeBoundExpression(w, *e);
    w.endArray();
}

}  // namespace

void serializeBoundExpression(JsonWriter& w, const BoundExpression& e) {
    w.beginObject();
    w.field("type", toString(e.kind));
    w.field("dataType", toString(e.type));
    // A one-line rendering alongside the structure: the frontend uses it for
    // compact labels without having to re-implement expression printing in TS.
    w.field("display", boundExpressionToString(e));

    switch (e.kind) {
        case BoundExprKind::Literal:
            w.field("literalType", toString(e.literalKind));
            switch (e.literalKind) {
                case LiteralKind::Integer: w.field("value", e.intValue); break;
                case LiteralKind::Float:   w.field("value", e.floatValue); break;
                case LiteralKind::String:  w.field("value", e.literalText); break;
                case LiteralKind::Boolean: w.field("value", e.boolValue); break;
                case LiteralKind::Null:    w.key("value"); w.nullValue(); break;
            }
            break;

        case BoundExprKind::ColumnRef:
            // The resolved identity: relation id + column index. This is what
            // makes the reference unambiguous even in a self-join, where two
            // columns share both table name and column name.
            w.field("relation",    static_cast<int64_t>(e.relation));
            w.field("columnIndex", static_cast<int64_t>(e.columnIndex));
            w.field("column",      e.columnName);
            w.field("qualifier",   e.qualifier);
            break;

        case BoundExprKind::BinaryOp:
            w.field("operator", toString(e.binaryOp));
            w.field("symbol",   symbolOf(e.binaryOp));
            w.key("left");  serializeBoundExpression(w, *e.left);
            w.key("right"); serializeBoundExpression(w, *e.right);
            break;

        case BoundExprKind::UnaryOp:
            w.field("operator", toString(e.unaryOp));
            w.field("symbol",   symbolOf(e.unaryOp));
            w.key("operand"); serializeBoundExpression(w, *e.left);
            break;

        case BoundExprKind::FunctionCall:
            w.field("name", e.functionName);
            writeExprList(w, "arguments", e.arguments);
            break;

        case BoundExprKind::Aggregate:
            w.field("function",  toString(e.aggregate));
            w.field("countStar", e.countStar);
            writeExprList(w, "arguments", e.arguments);
            break;
    }

    writeRelationSet(w, e.relations);
    writeLocation(w, e.location);
    w.endObject();
}

void serializeSchema(JsonWriter& w, const Schema& schema) {
    w.beginArray();
    for (const auto& c : schema.columns()) {
        w.beginObject();
        w.field("name",        c.name);
        w.field("displayName", c.displayName());
        w.field("qualifier",   c.qualifier);
        w.field("type",        toString(c.type));
        w.field("nullable",    c.nullable);
        w.field("derived",     c.derived);
        if (!c.derived) {
            w.field("relation",    static_cast<int64_t>(c.relation));
            w.field("columnIndex", static_cast<int64_t>(c.columnIndex));
        }
        w.endObject();
    }
    w.endArray();
}

void serializeRelationalExpr(JsonWriter& w, const RelationalExpr& e) {
    w.beginObject();
    w.field("type",   toString(e.op));
    w.field("symbol", symbolOf(e.op));

    switch (e.op) {
        case RelationalOperator::TableScan:
            w.field("table",    e.tableName);
            w.field("alias",    e.alias);
            w.field("relation", static_cast<int64_t>(e.relation));
            break;
        case RelationalOperator::Selection:
            w.key("predicate"); serializeBoundExpression(w, *e.predicate);
            break;
        case RelationalOperator::Projection:
            writeExprList(w, "projections", e.projections);
            w.key("outputNames");
            w.beginArray();
            for (const auto& n : e.projectionNames) w.value(n);
            w.endArray();
            break;
        case RelationalOperator::Join:
            w.field("joinType", toString(e.joinType));
            w.key("condition");
            if (e.predicate) serializeBoundExpression(w, *e.predicate); else w.nullValue();
            break;
        case RelationalOperator::Aggregate:
            writeExprList(w, "groupingKeys", e.groupingKeys);
            writeExprList(w, "aggregates",   e.aggregates);
            break;
        case RelationalOperator::Sort: {
            w.key("sortKeys");
            w.beginArray();
            for (size_t i = 0; i < e.sortKeys.size(); ++i) {
                w.beginObject();
                w.key("expression"); serializeBoundExpression(w, *e.sortKeys[i]);
                w.field("direction", i < e.sortDirections.size()
                                         ? toString(e.sortDirections[i]) : "ASC");
                w.endObject();
            }
            w.endArray();
            break;
        }
        case RelationalOperator::Limit:
            w.field("count", e.limitCount);
            break;
    }

    w.key("children");
    w.beginArray();
    for (const auto& child : e.operands) serializeRelationalExpr(w, *child);
    w.endArray();
    w.endObject();
}

void serializePlanNode(JsonWriter& w, const PlanNode& node) {
    w.beginObject();
    w.field("type", toString(node.op));
    w.field("id",   static_cast<int64_t>(node.id));
    // The same node rendered as relational algebra, so the frontend can show
    // both views without a second traversal.
    w.field("algebraOperator", toString(toRelationalOperator(node.op)));
    w.field("label", node.label());

    switch (node.op) {
        case LogicalOperatorType::LogicalScan:
            w.field("table",    node.tableName);
            w.field("alias",    node.alias);
            w.field("relation", static_cast<int64_t>(node.relation));
            break;
        case LogicalOperatorType::LogicalFilter:
            w.key("predicate");
            if (node.predicate) serializeBoundExpression(w, *node.predicate);
            else w.nullValue();
            break;
        case LogicalOperatorType::LogicalProject:
            writeExprList(w, "projections", node.projections);
            w.key("outputNames");
            w.beginArray();
            for (const auto& n : node.projectionNames) w.value(n);
            w.endArray();
            break;
        case LogicalOperatorType::LogicalJoin:
            w.field("joinType", toString(node.joinType));
            w.key("condition");
            if (node.predicate) serializeBoundExpression(w, *node.predicate);
            else w.nullValue();
            break;
        case LogicalOperatorType::LogicalAggregate:
            writeExprList(w, "groupingKeys", node.groupingKeys);
            writeExprList(w, "aggregates",   node.aggregates);
            break;
        case LogicalOperatorType::LogicalSort: {
            w.key("sortKeys");
            w.beginArray();
            for (size_t i = 0; i < node.sortKeys.size(); ++i) {
                w.beginObject();
                w.key("expression"); serializeBoundExpression(w, *node.sortKeys[i]);
                w.field("direction", i < node.sortDirections.size()
                                         ? toString(node.sortDirections[i]) : "ASC");
                w.endObject();
            }
            w.endArray();
            break;
        }
        case LogicalOperatorType::LogicalLimit:
            w.field("count", node.limitCount);
            break;
    }

    w.key("outputSchema");
    serializeSchema(w, node.outputSchema);
    writeRelationSet(w, node.relations);

    // Estimates: always present as a key, null until Milestone 6 fills them in.
    // A stable shape means the frontend never has to test for key presence.
    w.key("estimates");
    w.beginObject();
    auto optField = [&](const char* k, const std::optional<double>& v) {
        w.key(k);
        if (v.has_value()) w.value(*v); else w.nullValue();
    };
    optField("rows",         node.estimates.estimatedRows);
    optField("startupCost",  node.estimates.startupCost);
    optField("totalCost",    node.estimates.totalCost);
    optField("actualRows",   node.estimates.actualRows);
    optField("actualTimeMs", node.estimates.actualTimeMs);
    w.endObject();

    w.key("children");
    w.beginArray();
    for (const auto& child : node.children) serializePlanNode(w, *child);
    w.endArray();
    w.endObject();
}

std::string relationalAlgebraToJson(const RelationalExpr& e, bool pretty) {
    JsonWriter w(pretty);
    serializeRelationalExpr(w, e);
    return w.str();
}

std::string logicalPlanToJson(const PlanNode& root, bool pretty) {
    JsonWriter w(pretty);
    serializePlanNode(w, root);
    return w.str();
}

std::string logicalPlanToJson(const LogicalPlan& plan, bool pretty) {
    return logicalPlanToJson(plan.root(), pretty);
}

}  // namespace qpe
