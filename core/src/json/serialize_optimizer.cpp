#include "serialize_optimizer.hpp"

#include "serialize_plan.hpp"

namespace qpe {

void serializeOptimizationEvent(JsonWriter& w, const OptimizationEvent& e) {
    w.beginObject();
    w.field("sequence",  e.sequence);
    w.field("pass",      e.pass);
    w.field("rule",      e.ruleName);
    w.field("outcome",   toString(e.outcome));
    w.key("predicate");
    if (e.predicate.empty()) w.nullValue(); else w.value(e.predicate);
    w.field("fromNode",  static_cast<int64_t>(e.fromNode));
    w.field("toNode",    static_cast<int64_t>(e.toNode));
    w.key("affectedNodes");
    w.beginArray();
    for (NodeId id : e.affectedNodes) w.value(static_cast<int64_t>(id));
    w.endArray();
    w.field("before", e.before);
    w.field("after",  e.after);
    w.field("reason", e.reason);
    w.key("costImpact");
    if (e.costImpact.has_value()) {
        w.beginObject();
        auto opt = [&](const char* k, const std::optional<double>& v) {
            w.key(k);
            if (v) w.value(*v); else w.nullValue();
        };
        opt("rowsBefore", e.costImpact->rowsBefore);
        opt("rowsAfter",  e.costImpact->rowsAfter);
        opt("costBefore", e.costImpact->costBefore);
        opt("costAfter",  e.costImpact->costAfter);
        w.endObject();
    } else {
        w.nullValue();
    }
    w.endObject();
}

void serializeOptimizationResult(JsonWriter& w, const OptimizationResult& r) {
    w.beginObject();
    w.key("originalPlan");  serializePlanNode(w, r.originalPlan->root());
    w.key("optimizedPlan"); serializePlanNode(w, r.optimizedPlan->root());

    w.key("events");
    w.beginArray();
    for (const auto& e : r.events) serializeOptimizationEvent(w, e);
    w.endArray();

    w.key("summary");
    w.beginObject();
    w.field("passes",          r.passes);
    w.field("reachedFixpoint", r.reachedFixpoint);
    w.key("rulesApplied");
    w.beginArray();
    for (const auto& n : r.rulesApplied) w.value(n);
    w.endArray();
    w.field("pushed",         static_cast<int64_t>(r.count(EventOutcome::Pushed)));
    w.field("mergedIntoJoin", static_cast<int64_t>(r.count(EventOutcome::MergedIntoJoin)));
    w.field("filtersMerged",  static_cast<int64_t>(r.count(EventOutcome::FiltersMerged)));
    w.field("columnsPruned",  static_cast<int64_t>(r.count(EventOutcome::ColumnsPruned)));
    w.field("joinsReordered", static_cast<int64_t>(r.count(EventOutcome::JoinReordered)));
    w.field("blocked",        static_cast<int64_t>(r.count(EventOutcome::Blocked)));
    w.field("fellBack",       r.fellBack);
    // The reasons, not just the fact. `fellBack: true` with no explanation tells a
    // consumer something is wrong but not what, and this is the one field that only
    // ever appears when the optimizer has a bug — so it is the field most worth having.
    w.key("validationErrors");
    w.beginArray();
    for (const auto& e : r.validationErrors) w.value(e);
    w.endArray();
    w.field("costEstimator",  r.costEstimatorName);
    // Explicit, so a consumer can never present placeholder units as real costs.
    w.field("costEstimatesAreReal", r.costEstimatesAreReal);
    w.endObject();

    w.key("trace");
    w.beginArray();
    for (const auto& line : r.trace) w.value(line);
    w.endArray();
    w.endObject();
}

std::string optimizationResultToJson(const OptimizationResult& r, bool pretty) {
    JsonWriter w(pretty);
    serializeOptimizationResult(w, r);
    return w.str();
}

}  // namespace qpe
