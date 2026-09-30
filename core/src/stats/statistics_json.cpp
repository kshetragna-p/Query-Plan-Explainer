#include "statistics_json.hpp"

#include <optional>

#include "../json/json_value.hpp"
#include "../json/json_writer.hpp"

namespace qpe {

namespace {

Diagnostic statsError(const std::string& message, const std::string& hint = {}) {
    Diagnostic d;
    d.stage   = DiagnosticStage::Statistics;
    d.message = message;
    d.hint    = hint;
    return d;
}

/// Read a number that must be non-negative if present.
bool readNonNegative(const JsonValue& obj, const std::string& field,
                     std::optional<double>& out, const std::string& context,
                     Diagnostics& errors) {
    const JsonValue* m = obj.member(field);
    if (!m || m->isNull()) return true;   // absent stays absent
    if (!m->isNumber()) {
        errors.push_back(statsError(context + ": '" + field + "' must be a number."));
        return false;
    }
    if (m->numberValue < 0.0) {
        errors.push_back(statsError(context + ": '" + field + "' must not be negative (got " +
                                    std::to_string(m->numberValue) + ")."));
        return false;
    }
    out = m->numberValue;
    return true;
}

/// `min`/`max`, accepting either spelling.
const JsonValue* rangeMember(const JsonValue& obj, const std::string& shortName,
                             const std::string& longName) {
    if (const JsonValue* m = obj.member(shortName)) return m;
    return obj.member(longName);
}

bool readColumn(const JsonValue& obj, ColumnStatistics& out, const std::string& context,
                Diagnostics& errors) {
    bool ok = true;
    ok &= readNonNegative(obj, "distinctValues", out.distinctValues, context, errors);

    if (const JsonValue* nf = obj.member("nullFraction"); nf && !nf->isNull()) {
        if (!nf->isNumber()) {
            errors.push_back(statsError(context + ": 'nullFraction' must be a number."));
            ok = false;
        } else if (nf->numberValue < 0.0 || nf->numberValue > 1.0) {
            errors.push_back(statsError(context + ": 'nullFraction' must be in [0, 1] (got " +
                                        std::to_string(nf->numberValue) + ")."));
            ok = false;
        } else {
            out.nullFraction = nf->numberValue;
        }
    }

    const JsonValue* lo = rangeMember(obj, "min", "minimumValue");
    const JsonValue* hi = rangeMember(obj, "max", "maximumValue");
    const bool hasLo = lo && !lo->isNull();
    const bool hasHi = hi && !hi->isNull();
    if (hasLo != hasHi) {
        errors.push_back(statsError(
            context + ": 'min' and 'max' must be supplied together.",
            "A one-sided bound cannot support a range estimate, so it is rejected rather "
            "than half-used."));
        return false;
    }
    if (hasLo) {
        if (!lo->isNumber() || !hi->isNumber()) {
            errors.push_back(statsError(
                context + ": 'min' and 'max' must be numbers.",
                "Only numeric ranges are modelled; a string range would need a "
                "string-to-fraction mapping this project does not have."));
            return false;
        }
        if (lo->numberValue > hi->numberValue) {
            errors.push_back(statsError(context + ": 'min' (" + std::to_string(lo->numberValue) +
                                        ") is greater than 'max' (" +
                                        std::to_string(hi->numberValue) + ")."));
            return false;
        }
        out.minimumValue = lo->numberValue;
        out.maximumValue = hi->numberValue;
    }
    return ok;
}

}  // namespace

Result<DatabaseStatistics> parseStatisticsJson(const std::string& text) {
    Result<JsonValuePtr> doc = parseJson(text);
    if (!doc.ok()) return Result<DatabaseStatistics>::failure(doc.errors());

    const JsonValue& root = **doc;
    if (!root.isObject()) {
        return Result<DatabaseStatistics>::failure(
            statsError("The statistics document must be a JSON object."));
    }

    const JsonValue* tables = root.member("tables");
    if (!tables) {
        return Result<DatabaseStatistics>::failure(statsError(
            "The statistics document has no 'tables' member.",
            "Expected shape: { \"tables\": { \"<table>\": { \"rowCount\": N, "
            "\"columns\": { ... } } } }"));
    }
    if (!tables->isObject()) {
        return Result<DatabaseStatistics>::failure(
            statsError("'tables' must be an object keyed by table name."));
    }

    DatabaseStatistics out;
    Diagnostics        errors;

    for (const auto& [tableName, tableNode] : tables->objectMembers) {
        if (!tableNode->isObject()) {
            errors.push_back(statsError("Table '" + tableName + "': entry must be an object."));
            continue;
        }
        const std::string ctx = "Table '" + tableName + "'";
        TableStatistics   t;
        readNonNegative(*tableNode, "rowCount", t.rowCount, ctx, errors);
        readNonNegative(*tableNode, "pageCount", t.pageCount, ctx, errors);

        if (const JsonValue* cols = tableNode->member("columns")) {
            if (!cols->isObject()) {
                errors.push_back(
                    statsError(ctx + ": 'columns' must be an object keyed by column name."));
            } else {
                for (const auto& [colName, colNode] : cols->objectMembers) {
                    if (!colNode->isObject()) {
                        errors.push_back(statsError(ctx + ", column '" + colName +
                                                    "': entry must be an object."));
                        continue;
                    }
                    ColumnStatistics c;
                    readColumn(*colNode, c, ctx + ", column '" + colName + "'", errors);
                    t.columns[colName] = c;
                }
            }
        }
        out.tables[tableName] = std::move(t);
    }

    if (!errors.empty()) return Result<DatabaseStatistics>::failure(std::move(errors));
    return Result<DatabaseStatistics>::success(std::move(out));
}

std::string writeStatisticsJson(const DatabaseStatistics& stats, bool pretty) {
    JsonWriter w(pretty);
    w.beginObject();
    w.key("tables");
    w.beginObject();
    for (const auto& [tableName, t] : stats.tables) {
        w.key(tableName);
        w.beginObject();
        if (t.rowCount) w.field("rowCount", *t.rowCount);
        if (t.pageCount) w.field("pageCount", *t.pageCount);
        if (!t.columns.empty()) {
            w.key("columns");
            w.beginObject();
            for (const auto& [colName, c] : t.columns) {
                w.key(colName);
                w.beginObject();
                if (c.distinctValues) w.field("distinctValues", *c.distinctValues);
                if (c.nullFraction) w.field("nullFraction", *c.nullFraction);
                if (c.minimumValue) w.field("min", *c.minimumValue);
                if (c.maximumValue) w.field("max", *c.maximumValue);
                w.endObject();
            }
            w.endObject();
        }
        w.endObject();
    }
    w.endObject();
    w.endObject();
    return w.str();
}

}  // namespace qpe
