#pragma once
#include <string>

#include "../algebra/relational_expr.hpp"
#include "../binder/bound_expression.hpp"
#include "../catalog/schema.hpp"
#include "../plan/plan_node.hpp"
#include "json_writer.hpp"

namespace qpe {

/// JSON serialization for the Milestone 3 representations.
///
/// Free functions over the data, exactly as Milestone 2 did for the AST: no
/// plan or expression type has a `toJson()` method, and no plan header includes
/// a JSON header. The wire format is a *stable interface* the frontend will
/// consume (Architecture Decision 14) and changing it touches only this file.
///
/// Notably, nothing C++-specific crosses the boundary: no pointers, no memory
/// layout, no enum integer values — every enum is emitted as a stable string.
void serializeBoundExpression(JsonWriter& w, const BoundExpression& e);
void serializeSchema(JsonWriter& w, const Schema& schema);
void serializeRelationalExpr(JsonWriter& w, const RelationalExpr& e);
void serializePlanNode(JsonWriter& w, const PlanNode& node);

std::string relationalAlgebraToJson(const RelationalExpr& e, bool pretty = true);
std::string logicalPlanToJson(const PlanNode& root, bool pretty = true);
std::string logicalPlanToJson(const LogicalPlan& plan, bool pretty = true);

}  // namespace qpe
