#pragma once
// A deliberately naive, TEST-ONLY executor for logical plans.
//
// It exists for one purpose: to prove that an optimized plan returns exactly
// the same rows as the original. Structural tests show a filter moved where we
// intended; only execution shows the move preserved the query's meaning.
//
// Scope, stated honestly:
//   - No NULLs (generated data never contains them), so no three-valued logic.
//   - Nested-loop joins, whole-table materialization, no performance concern.
//   - Aggregates: COUNT, SUM, MIN, MAX, AVG over non-empty groups.
// This is NOT part of the engine and never will be: core/ still does not
// execute queries (PostgreSQL does, from Milestone 7).

#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "plan/plan_node.hpp"

namespace qpe::test {

using Value = std::variant<int64_t, double, bool, std::string>;

/// table name -> rows, each row in catalog column order
using Database = std::map<std::string, std::vector<std::vector<Value>>>;

struct EvalRow {
    std::map<std::pair<RelationId, uint32_t>, Value> columns;  ///< base columns
    std::map<std::string, Value> aggregates;                   ///< by rendered form
    std::vector<Value> output;                                 ///< set by Project
};

std::vector<EvalRow> evaluatePlan(const PlanNode& root, const Database& db);

/// The query result: each row's projected output, in order.
std::vector<std::vector<Value>> queryResult(const PlanNode& root, const Database& db);

std::string valueToString(const Value& v);
std::string rowsToString(const std::vector<std::vector<Value>>& rows);

}  // namespace qpe::test
