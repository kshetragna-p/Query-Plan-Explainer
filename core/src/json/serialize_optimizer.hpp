#pragma once
#include <string>

#include "../opt/optimizer.hpp"
#include "json_writer.hpp"

namespace qpe {

/// JSON for an optimization run: both plans, the event timeline, and a summary.
/// Same conventions as the other serializers: free functions, enums as strings,
/// optional values present as null.
void serializeOptimizationEvent(JsonWriter& w, const OptimizationEvent& e);
void serializeOptimizationResult(JsonWriter& w, const OptimizationResult& r);
std::string optimizationResultToJson(const OptimizationResult& r, bool pretty = true);

}  // namespace qpe
