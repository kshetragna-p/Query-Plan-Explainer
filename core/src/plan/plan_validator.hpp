#pragma once
#include <string>
#include <vector>

#include "plan_node.hpp"

namespace qpe {

/// Structural well-formedness check for a logical plan.
///
/// Returns a list of human-readable problems; empty means the plan is valid.
/// Checks:
///   - every node ID is non-zero, unique, and below the plan's nextNodeId
///   - each node has the right number of children for its operator
///   - each node's cached RelationSet equals the union of its children's
///   - every expression a node evaluates is computable from its input schema
///     (Filter predicate, Join condition, Project list, Sort keys, Aggregate
///     inputs) — by (relation, columnIndex), never by name
///   - Filter and Join-condition predicates are boolean
///
/// The optimizer's tests run this on every plan before and after rewriting, so
/// "the rule moved a predicate somewhere its columns do not exist" is caught
/// structurally rather than by eyeballing output.
std::vector<std::string> validatePlan(const LogicalPlan& plan);
std::vector<std::string> validatePlan(const PlanNode& root, NodeId nextNodeId);

}  // namespace qpe
