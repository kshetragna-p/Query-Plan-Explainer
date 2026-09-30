#pragma once
#include <string>

#include "../physical/physical_node.hpp"
#include "../physical/physical_planner.hpp"
#include "../stats/statistics.hpp"
#include "json_writer.hpp"

namespace qpe {

/// JSON for the Milestone 6 representations.
///
/// Same contract as the earlier serializers (Architecture Decision 14): free
/// functions, every enum as a stable string, nothing C++-specific on the wire.
///
/// Two things the format is careful about, because the UI will be read by someone
/// deciding whether to trust a number:
///   - Every estimate carries its `confidence`, so a defaulted figure can be
///     rendered differently from a measured one.
///   - Cost figures are emitted under a `costUnits` marker and never as
///     `milliseconds` or `time`. They are comparable within one plan and with
///     nothing else.
void serializeCardinality(JsonWriter& w, const CardinalityEstimate& e);
void serializeCostEstimate(JsonWriter& w, const CostEstimate& c);
void serializePhysicalNode(JsonWriter& w, const PhysicalNode& node);
void serializeStatistics(JsonWriter& w, const DatabaseStatistics& stats);

std::string physicalPlanToJson(const PhysicalNode& root, bool pretty = true);
std::string physicalPlanToJson(const PhysicalPlan& plan, bool pretty = true);

/// The whole physical-planning result: the plan plus the selection events.
std::string physicalPlanResultToJson(const PhysicalPlanner::Result& result,
                                     const StatisticsCatalog& stats, bool pretty = true);

}  // namespace qpe
