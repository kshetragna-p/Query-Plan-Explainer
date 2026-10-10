#include "serialize_postgres.hpp"

#include "serialize_physical.hpp"

namespace qpe {

// ------------------------------------------------------------------- primitives --

void serializeMeasurement(JsonWriter& w, const Measurement& m) {
    w.beginObject();
    w.field("value", m.value);
    w.field("unit", toString(m.unit));
    w.field("source", toString(m.source));
    // The rendered form, so a UI showing a figure in a tooltip does not have to
    // reimplement the number formatting and risk showing "171861.21999999" where the
    // CLI shows "171861.22".
    w.field("display", m.describe());
    // Whether this quantity may be compared with the *other* side's same-named
    // quantity. Rows: yes, a row is a row. Cost units: never.
    w.field("comparableAcrossSystems", m.unit == Measurement::Unit::Rows);
    w.endObject();
}

void serializeOptionalMeasurement(JsonWriter& w, const char* key,
                                  const std::optional<Measurement>& m) {
    w.key(key);
    if (m) {
        serializeMeasurement(w, *m);
    } else {
        w.nullValue();
    }
}

void serializeDatabaseError(JsonWriter& w, const DatabaseError& e,
                            bool includeDatabaseMessage) {
    w.beginObject();
    w.field("status", toString(e.status));
    w.field("message", e.message);
    w.field("sqlState", e.sqlState);
    w.field("hint", e.hint);
    // Deliberately conditional. See the header.
    w.key("databaseMessage");
    if (includeDatabaseMessage && !e.databaseMessage.empty()) {
        w.value(e.databaseMessage);
    } else {
        w.nullValue();
    }
    w.endObject();
}

void serializePolicyVerdict(JsonWriter& w, const PolicyVerdict& v) {
    w.beginObject();
    w.field("allowed", v.allowed);
    w.field("kind", toString(v.kind));
    w.field("executesQuery", v.executesQuery);
    w.field("rule", v.rule);
    w.field("message", v.message);
    w.endObject();
}

// ------------------------------------------------------------------ query result --

void serializeQueryResult(JsonWriter& w, const QueryResult& result) {
    w.beginObject();

    w.key("columns");
    w.beginArray();
    for (const auto& c : result.columns) {
        w.beginObject();
        w.field("name", c.name);
        // Empty rather than null when the adapter could not resolve it: the field is
        // always present, and "" reads as "unknown type name" without a second shape.
        w.field("typeName", c.typeName);
        w.endObject();
    }
    w.endArray();

    w.key("rows");
    w.beginArray();
    for (const auto& row : result.rows) {
        w.beginArray();
        for (const auto& value : row) {
            if (value.isNull) {
                w.nullValue();
            } else {
                w.value(value.text);
            }
        }
        w.endArray();
    }
    w.endArray();

    w.field("rowCount", static_cast<int64_t>(result.rowCount()));
    w.field("columnCount", static_cast<int64_t>(result.columnCount()));

    w.key("affectedRows");
    if (result.affectedRows) {
        w.value(*result.affectedRows);
    } else {
        w.nullValue();
    }

    w.key("roundTripMs");
    if (result.roundTripMs) {
        w.value(*result.roundTripMs);
    } else {
        w.nullValue();
    }
    // Named so it cannot be mistaken for the server's execution time, which only
    // EXPLAIN ANALYZE reports.
    w.field("roundTripNote",
            "Measured by the client around the call. This is NOT the server's "
            "execution time; EXPLAIN ANALYZE reports that.");

    w.endObject();
}

// -------------------------------------------------------------- PostgreSQL plan --

namespace {

/// Writes a string field only when it is non-empty.
///
/// PostgreSQL omits what does not apply, and the parsed node represents that as an
/// empty string. Emitting `"indexName": ""` for every sequential scan would invite a
/// frontend to render an empty label; omitting the key makes "absent" unambiguous.
void stringIfSet(JsonWriter& w, const char* key, const std::string& value) {
    if (!value.empty()) w.field(key, value);
}

void optionalDouble(JsonWriter& w, const char* key, const std::optional<double>& value) {
    w.key(key);
    if (value) {
        w.value(*value);
    } else {
        w.nullValue();
    }
}

void optionalInt(JsonWriter& w, const char* key, const std::optional<int>& value) {
    w.key(key);
    if (value) {
        w.value(static_cast<int64_t>(*value));
    } else {
        w.nullValue();
    }
}

void optionalBool(JsonWriter& w, const char* key, const std::optional<bool>& value) {
    w.key(key);
    if (value) {
        w.value(*value);
    } else {
        w.nullValue();
    }
}

}  // namespace

void serializePostgresPlanNode(JsonWriter& w, const PostgresPlanNode& node) {
    w.beginObject();
    w.field("nodeType", node.nodeType);
    w.field("label", node.label());

    stringIfSet(w, "parentRelationship", node.parentRelationship);
    stringIfSet(w, "joinType", node.joinType);
    stringIfSet(w, "strategy", node.strategy);
    stringIfSet(w, "relationName", node.relationName);
    stringIfSet(w, "alias", node.alias);
    stringIfSet(w, "indexName", node.indexName);
    stringIfSet(w, "filter", node.filter);
    stringIfSet(w, "joinFilter", node.joinFilter);
    stringIfSet(w, "hashCondition", node.hashCondition);
    stringIfSet(w, "indexCondition", node.indexCondition);
    stringIfSet(w, "recheckCondition", node.recheckCondition);

    // Estimates. PostgreSQL's cost units, and the key names say so.
    optionalDouble(w, "startupCost", node.startupCost);
    optionalDouble(w, "totalCost", node.totalCost);
    optionalDouble(w, "planRows", node.planRows);
    optionalDouble(w, "planWidth", node.planWidth);

    // Measurements, present only after EXPLAIN ANALYZE.
    optionalDouble(w, "actualStartupTimeMs", node.actualStartupTimeMs);
    optionalDouble(w, "actualTotalTimeMs", node.actualTotalTimeMs);
    optionalDouble(w, "actualRowsPerLoop", node.actualRows);
    optionalDouble(w, "actualLoops", node.actualLoops);
    // The product, computed here rather than in the frontend because getting it wrong
    // is a confident wrong answer: PostgreSQL reports rows PER LOOP, so a nested-loop
    // inner side that ran 50,000 times returning one row each reports 1.
    optionalDouble(w, "actualRowsTotal", node.totalActualRows());

    optionalInt(w, "workersPlanned", node.workersPlanned);
    optionalInt(w, "workersLaunched", node.workersLaunched);
    optionalBool(w, "parallelAware", node.parallelAware);

    optionalDouble(w, "sharedHitBlocks", node.sharedHitBlocks);
    optionalDouble(w, "sharedReadBlocks", node.sharedReadBlocks);

    if (!node.sortKeys.empty()) {
        w.key("sortKeys");
        w.beginArray();
        for (const auto& k : node.sortKeys) w.value(k);
        w.endArray();
    }
    if (!node.groupKeys.empty()) {
        w.key("groupKeys");
        w.beginArray();
        for (const auto& k : node.groupKeys) w.value(k);
        w.endArray();
    }

    w.key("children");
    w.beginArray();
    for (const auto& child : node.children) {
        if (child) serializePostgresPlanNode(w, *child);
    }
    w.endArray();

    w.endObject();
}

void serializePostgresPlan(JsonWriter& w, const PostgresPlan& plan) {
    w.beginObject();
    w.key("root");
    if (plan.root) {
        serializePostgresPlanNode(w, *plan.root);
    } else {
        w.nullValue();
    }
    optionalDouble(w, "planningTimeMs", plan.planningTimeMs);
    optionalDouble(w, "executionTimeMs", plan.executionTimeMs);
    // The single most important flag in this document: did running this cost the
    // database real work?
    w.field("analyzed", plan.analyzed);
    w.field("nodeCount", static_cast<int64_t>(plan.nodeCount()));
    w.field("costUnits",
            "PostgreSQL cost units. Not comparable with this engine's cost units.");
    w.endObject();
}

std::string postgresPlanToJson(const PostgresPlan& plan, bool pretty,
                               bool includeRawJson) {
    JsonWriter w(pretty);
    w.beginObject();
    w.key("plan");
    serializePostgresPlan(w, plan);
    if (includeRawJson) {
        w.field("rawExplainJson", plan.rawJson);
    }
    w.endObject();
    return w.str();
}

// --------------------------------------------------------------------- statistics --

void serializeStatisticsImportReport(JsonWriter& w, const StatisticsImportReport& report) {
    w.beginObject();

    w.key("tables");
    w.beginArray();
    for (const auto& t : report.tables) {
        w.beginObject();
        w.field("table", t.table);
        w.field("foundInCatalog", t.foundInCatalog);
        w.field("rowCountOrigin", toString(t.rowCountOrigin));
        w.field("pageCountOrigin", toString(t.pageCountOrigin));
        // `reltuples == -1`. A table in this state is not an empty table, and a UI
        // showing it as one would mislead about every estimate derived from it.
        w.field("neverAnalyzed", t.neverAnalyzed);
        w.key("columnsWithStatistics");
        w.beginArray();
        for (const auto& c : t.columnsWithStatistics) w.value(c);
        w.endArray();
        w.key("columnsWithoutStatistics");
        w.beginArray();
        for (const auto& c : t.columnsWithoutStatistics) w.value(c);
        w.endArray();
        w.endObject();
    }
    w.endArray();

    w.field("anyFallback", report.anyFallback);
    w.field("connectionFailed", report.connectionFailed);
    w.field("failureMessage", report.failureMessage);
    // The claim the whole import rests on, as a boolean a UI can key a badge off
    // rather than a sentence it would have to parse.
    w.field("everyStatisticFromPostgres", !report.anyFallback && !report.connectionFailed);
    w.endObject();
}

// --------------------------------------------------------------------- comparison --

void serializeOperatorComparison(JsonWriter& w, const OperatorComparison& c) {
    w.beginObject();
    w.field("relation", c.relation);
    w.field("ourOperator", c.ourOperator);
    w.field("postgresOperator", c.postgresOperator);

    w.key("sameOperatorKind");
    if (c.sameOperatorKind) {
        w.value(*c.sameOperatorKind);
    } else {
        w.nullValue();
    }

    serializeOptionalMeasurement(w, "ourEstimatedRows", c.ourEstimatedRows);
    serializeOptionalMeasurement(w, "postgresEstimatedRows", c.postgresEstimatedRows);
    serializeOptionalMeasurement(w, "postgresActualRows", c.postgresActualRows);
    serializeOptionalMeasurement(w, "ourEstimatedCost", c.ourEstimatedCost);
    serializeOptionalMeasurement(w, "postgresEstimatedCost", c.postgresEstimatedCost);
    serializeOptionalMeasurement(w, "postgresActualTime", c.postgresActualTime);

    // These two ratios ARE emitted, and the reason is the unit: both are
    // estimated-rows divided by actual-rows, a dimensionless number comparing a
    // prediction with a measurement of the same quantity. 1.0 is a perfect estimate.
    // There is deliberately no third ratio between the two cost figures.
    w.key("ourRowEstimateRatio");
    if (c.ourRowEstimateRatio) {
        w.value(*c.ourRowEstimateRatio);
    } else {
        w.nullValue();
    }
    w.key("postgresRowEstimateRatio");
    if (c.postgresRowEstimateRatio) {
        w.value(*c.postgresRowEstimateRatio);
    } else {
        w.nullValue();
    }

    w.endObject();
}

void serializePlanComparison(JsonWriter& w, const PlanComparison& comparison) {
    w.beginObject();
    w.field("sql", comparison.sql);

    // Our plan, in exactly the shape the analysis path already emits, so a frontend
    // renders both with one component.
    w.key("ourPlan");
    if (comparison.ourPlan) {
        serializePhysicalNode(w, *comparison.ourPlan);
    } else {
        w.nullValue();
    }

    w.key("postgresPlan");
    if (comparison.postgresPlan) {
        serializePostgresPlanNode(w, *comparison.postgresPlan);
    } else {
        w.nullValue();
    }

    w.field("ourNodeCount", static_cast<int64_t>(comparison.ourNodeCount()));
    w.field("postgresNodeCount", static_cast<int64_t>(comparison.postgresNodeCount()));

    w.key("measurements");
    w.beginObject();
    serializeOptionalMeasurement(w, "ourEstimatedCost", comparison.ourEstimatedCost);
    serializeOptionalMeasurement(w, "postgresEstimatedCost", comparison.postgresEstimatedCost);
    serializeOptionalMeasurement(w, "ourEstimatedRows", comparison.ourEstimatedRows);
    serializeOptionalMeasurement(w, "postgresEstimatedRows", comparison.postgresEstimatedRows);
    serializeOptionalMeasurement(w, "actualRows", comparison.actualRows);
    serializeOptionalMeasurement(w, "actualExecutionTime", comparison.actualExecutionTime);
    serializeOptionalMeasurement(w, "postgresPlanningTime", comparison.postgresPlanningTime);
    w.endObject();

    w.key("operators");
    w.beginArray();
    for (const auto& op : comparison.operators) serializeOperatorComparison(w, op);
    w.endArray();

    w.field("postgresExecuted", comparison.postgresExecuted);
    w.field("ourEstimatesUsedDefaults", comparison.ourEstimatesUsedDefaults);
    w.field("ourStatisticsSource", comparison.ourStatisticsSource);
    w.field("postgresUnavailableReason", comparison.postgresUnavailableReason);
    w.field("postgresAvailable", comparison.postgresPlan != nullptr);

    // Shipped with the data rather than written into the frontend, so the caveat
    // cannot be dropped by a UI rewrite.
    w.field("unitsDisclaimer", PlanComparison::unitsDisclaimer());
    w.endObject();
}

std::string planComparisonToJson(const PlanComparison& comparison, bool pretty) {
    JsonWriter w(pretty);
    serializePlanComparison(w, comparison);
    return w.str();
}

}  // namespace qpe
