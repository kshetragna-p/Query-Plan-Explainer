#include "serialize_ast.hpp"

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

}  // namespace

void serializeToken(JsonWriter& w, const Token& t) {
    w.beginObject();
    w.field("kind", toString(t.kind));
    w.field("text", t.text);
    if (t.keyword != Keyword::None) w.field("keyword", toString(t.keyword));
    if (t.symbol  != Symbol::None)  w.field("symbol",  toString(t.symbol));
    writeLocation(w, t.location);
    w.endObject();
}

void serializeTokens(JsonWriter& w, const std::vector<Token>& tokens) {
    w.beginArray();
    for (const auto& t : tokens) serializeToken(w, t);
    w.endArray();
}

void serializeExpression(JsonWriter& w, const Expression& e) {
    w.beginObject();
    w.field("type", toString(e.kind));

    switch (e.kind) {
        case ExprKind::Literal:
            w.field("literalType", toString(e.literalKind));
            switch (e.literalKind) {
                case LiteralKind::Integer: w.field("value", e.intValue); break;
                case LiteralKind::Float:   w.field("value", e.floatValue); break;
                case LiteralKind::String:  w.field("value", e.literalText); break;
                case LiteralKind::Boolean: w.field("value", e.boolValue); break;
                case LiteralKind::Null:    w.key("value"); w.nullValue(); break;
            }
            break;

        case ExprKind::ColumnRef:
            // `table` is null for an unqualified reference. The binder (M3)
            // consumes exactly these two fields.
            w.key("table");
            if (e.qualifier.has_value()) w.value(*e.qualifier); else w.nullValue();
            w.field("column", e.columnName);
            break;

        case ExprKind::BinaryOp:
            w.field("operator", toString(e.binaryOp));
            w.field("symbol",   symbolOf(e.binaryOp));
            w.key("left");  serializeExpression(w, *e.left);
            w.key("right"); serializeExpression(w, *e.right);
            break;

        case ExprKind::UnaryOp:
            w.field("operator", toString(e.unaryOp));
            w.field("symbol",   symbolOf(e.unaryOp));
            w.key("operand"); serializeExpression(w, *e.left);
            break;

        case ExprKind::FunctionCall:
            w.field("name", e.functionName);
            w.field("starArgument", e.starArgument);
            w.key("arguments");
            w.beginArray();
            for (const auto& a : e.arguments) serializeExpression(w, *a);
            w.endArray();
            break;

        case ExprKind::Star:
            break;
    }

    writeLocation(w, e.location);
    w.endObject();
}

void serializeSelectStatement(JsonWriter& w, const SelectStatement& stmt) {
    w.beginObject();
    w.field("type", "SelectStatement");

    w.field("selectAll", stmt.selectAll);
    w.key("select");
    w.beginArray();
    for (const auto& item : stmt.selectList) {
        w.beginObject();
        w.field("type", "SelectItem");
        w.key("expression"); serializeExpression(w, *item.expression);
        w.key("alias");
        if (item.alias.has_value()) w.value(*item.alias); else w.nullValue();
        w.endObject();
    }
    w.endArray();

    w.key("from");
    if (stmt.fromTable.has_value()) {
        w.beginObject();
        w.field("type", "Table");
        w.field("name", stmt.fromTable->tableName);
        w.key("alias");
        if (stmt.fromTable->alias.has_value()) w.value(*stmt.fromTable->alias);
        else w.nullValue();
        w.endObject();
    } else {
        w.nullValue();
    }

    w.key("joins");
    w.beginArray();
    for (const auto& j : stmt.joins) {
        w.beginObject();
        w.field("type", "Join");
        w.field("joinType", toString(j.type));
        w.key("table");
        w.beginObject();
        w.field("type", "Table");
        w.field("name", j.table.tableName);
        w.key("alias");
        if (j.table.alias.has_value()) w.value(*j.table.alias); else w.nullValue();
        w.endObject();
        w.key("on");
        if (j.onCondition) serializeExpression(w, *j.onCondition); else w.nullValue();
        w.endObject();
    }
    w.endArray();

    w.key("where");
    if (stmt.whereClause) serializeExpression(w, *stmt.whereClause); else w.nullValue();

    w.key("groupBy");
    w.beginArray();
    for (const auto& g : stmt.groupBy) serializeExpression(w, *g);
    w.endArray();

    w.key("orderBy");
    w.beginArray();
    for (const auto& o : stmt.orderBy) {
        w.beginObject();
        w.field("type", "OrderByItem");
        w.key("expression"); serializeExpression(w, *o.expression);
        w.field("direction", toString(o.direction));
        w.endObject();
    }
    w.endArray();

    w.key("limit");
    if (stmt.limit.has_value()) w.value(*stmt.limit); else w.nullValue();

    w.endObject();
}

void serializeDiagnostic(JsonWriter& w, const Diagnostic& d) {
    w.beginObject();
    w.field("stage",   toString(d.stage));
    w.field("message", d.message);
    if (!d.expected.empty()) w.field("expected", d.expected);
    if (!d.found.empty())    w.field("found",    d.found);
    if (!d.hint.empty())     w.field("hint",     d.hint);
    writeLocation(w, d.location);
    w.endObject();
}

void serializeDiagnostics(JsonWriter& w, const Diagnostics& diags) {
    w.beginArray();
    for (const auto& d : diags) serializeDiagnostic(w, d);
    w.endArray();
}

std::string tokensToJson(const std::vector<Token>& tokens, bool pretty) {
    JsonWriter w(pretty);
    serializeTokens(w, tokens);
    return w.str();
}

std::string astToJson(const SelectStatement& stmt, bool pretty) {
    JsonWriter w(pretty);
    serializeSelectStatement(w, stmt);
    return w.str();
}

}  // namespace qpe
