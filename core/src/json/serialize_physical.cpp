#include "serialize_physical.hpp"

#include "serialize_optimizer.hpp"
#include "serialize_plan.hpp"

namespace qpe {

void serializeCardinality(JsonWriter& w, const CardinalityEstimate& e) {
    w.beginObject();
    w.field("estimatedRows", e.rows);
    w.field("confidence", toString(e.confidence));
    w.key("derivation");
    if (e.derivation.empty()) w.nullValue(); else w.value(e.derivation);
    w.endObject();
}

void serializeCostEstimate(JsonWriter& w, const CostEstimate& c) {
    w.beginObject();
    w.field("startupCost", c.startup);
    w.field("totalCost", c.total);
    // Stated on every cost object rather than once at the top, so a consumer that
    // renders a single node cannot lose the caveat.
    w.field("units", "cost units (internal to this model; not time, not comparable "
                     "across systems)");
    w.endObject();
}

void serializePhysicalNode(JsonWriter& w, const PhysicalNode& node) {
    w.beginObject();
    w.field("type", toString(node.op));
    w.field("id", static_cast<int64_t>(node.id));
    w.field("logicalNodeId", static_cast<int64_t>(node.logicalId));
    w.field("logicalOperator", toString(logicalCounterpart(node.op)));
    w.field("label", node.label());

    switch (node.op) {
        case PhysicalOperatorType::PhysicalSeqScan:
            w.field("table", node.tableName);
            w.field("alias", node.alias);
            w.field("relation", static_cast<int64_t>(node.relation));
            w.key("pageCount");
            if (node.pageCount) w.value(*node.pageCount); else w.nullValue();
            break;
        case PhysicalOperatorType::PhysicalFilter:
            w.key("predicate");
            if (node.predicate) serializeBoundExpression(w, *node.predicate);
            else w.nullValue();
            break;
        case PhysicalOperatorType::PhysicalHashJoin:
            w.field("joinType", toString(node.joinType));
            w.field("buildSide", node.buildOnRight ? "right" : "left");
            w.key("condition");
            if (node.predicate) serializeBoundExpression(w, *node.predicate);
            else w.nullValue();
            break;
        case PhysicalOperatorType::PhysicalNestedLoopJoin:
            w.field("joinType", toString(node.joinType));
            w.field("outerSide", node.rightIsOuter ? "right" : "left");
            w.key("condition");
            if (node.predicate) serializeBoundExpression(w, *node.predicate);
            else w.nullValue();
            break;
        case PhysicalOperatorType::PhysicalProject:
            w.key("projections");
            w.beginArray();
            for (const auto& p : node.projections) serializeBoundExpression(w, *p);
            w.endArray();
            w.key("outputNames");
            w.beginArray();
            for (const auto& n : node.projectionNames) w.value(n);
            w.endArray();
            break;
        case PhysicalOperatorType::PhysicalAggregate:
            w.key("groupingKeys");
            w.beginArray();
            for (const auto& g : node.groupingKeys) serializeBoundExpression(w, *g);
            w.endArray();
            w.key("aggregates");
            w.beginArray();
            for (const auto& a : node.aggregates) serializeBoundExpression(w, *a);
            w.endArray();
            break;
        case PhysicalOperatorType::PhysicalSort:
            w.key("sortKeys");
            w.beginArray();
            for (size_t i = 0; i < node.sortKeys.size(); ++i) {
                w.beginObject();
                w.key("expression");
                serializeBoundExpression(w, *node.sortKeys[i]);
                w.field("direction", i < node.sortDirections.size()
                                         ? toString(node.sortDirections[i])
                                         : "ASC");
                w.endObject();
            }
            w.endArray();
            break;
        case PhysicalOperatorType::PhysicalLimit:
            w.field("limit", node.limitCount);
            break;
    }

    w.key("cardinality");
    serializeCardinality(w, node.cardinality);
    w.key("cost");
    serializeCostEstimate(w, node.cost);
    w.field("operatorOnlyCost", node.operatorOnlyCost());

    w.key("costBreakdown");
    w.beginArray();
    for (const auto& c : node.costComponents) {
        w.beginObject();
        w.field("label", c.label);
        w.field("value", c.value);
        w.field("formula", c.formula);
        w.endObject();
    }
    w.endArray();

    w.key("rejectedAlternatives");
    w.beginArray();
    for (const auto& r : node.rejected) {
        w.beginObject();
        w.field("type", toString(r.type));
        w.key("cost");
        serializeCostEstimate(w, r.cost);
        w.field("reason", r.reason);
        w.endObject();
    }
    w.endArray();

    w.key("outputSchema");
    serializeSchema(w, node.outputSchema);
    w.key("relations");
    w.beginArray();
    for (uint32_t i = 0; i < kMaxRelations; ++i) {
        if (relationSetContains(node.relations, i)) w.value(static_cast<int64_t>(i));
    }
    w.endArray();

    w.key("children");
    w.beginArray();
    for (const auto& c : node.children) serializePhysicalNode(w, *c);
    w.endArray();

    w.endObject();
}

void serializeStatistics(JsonWriter& w, const DatabaseStatistics& stats) {
    w.beginObject();
    w.key("tables");
    w.beginObject();
    for (const auto& [tableName, t] : stats.tables) {
        w.key(tableName);
        w.beginObject();
        auto opt = [&](const char* k, const std::optional<double>& v) {
            w.key(k);
            if (v) w.value(*v); else w.nullValue();
        };
        opt("rowCount", t.rowCount);
        opt("pageCount", t.pageCount);
        w.key("columns");
        w.beginObject();
        for (const auto& [colName, c] : t.columns) {
            w.key(colName);
            w.beginObject();
            opt("distinctValues", c.distinctValues);
            opt("nullFraction", c.nullFraction);
            opt("min", c.minimumValue);
            opt("max", c.maximumValue);
            w.endObject();
        }
        w.endObject();
        w.endObject();
    }
    w.endObject();
    w.endObject();
}

std::string physicalPlanToJson(const PhysicalNode& root, bool pretty) {
    JsonWriter w(pretty);
    serializePhysicalNode(w, root);
    return w.str();
}

std::string physicalPlanToJson(const PhysicalPlan& plan, bool pretty) {
    return physicalPlanToJson(plan.root(), pretty);
}

std::string physicalPlanResultToJson(const PhysicalPlanner::Result& result,
                                     const StatisticsCatalog& stats, bool pretty) {
    JsonWriter w(pretty);
    w.beginObject();
    w.field("statisticsSource", stats.name());
    w.field("anyDefaultedEstimate", result.anyDefaultedEstimate);
    w.key("physicalPlan");
    if (result.plan) serializePhysicalNode(w, result.plan->root()); else w.nullValue();
    w.key("operatorSelectionEvents");
    w.beginArray();
    for (const auto& e : result.events) serializeOptimizationEvent(w, e);
    w.endArray();
    w.endObject();
    return w.str();
}

}  // namespace qpe
