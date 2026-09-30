#pragma once
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "../plan/plan_node.hpp"
#include "optimization_event.hpp"

namespace qpe {

/// What a rule may read and write besides the plan itself.
struct RuleContext {
    /// ID allocator. Rules mint IDs here ONLY for genuinely new nodes; a node
    /// that moves keeps its ID (Architecture Decision 6).
    NodeId* nextNodeId = nullptr;

    /// "orders AS o" for each RelationId, so explanations can name relations.
    std::map<RelationId, std::string> relationNames;

    /// Rules append; the driver assigns sequence numbers and decides which
    /// events survive (Architecture §3.6: rules are unaware of global ordering).
    std::vector<OptimizationEvent> events;

    /// Engine-side explain facility: when `collectTrace` is set, a rule may append
    /// step-by-step detail here (the join enumerator uses it to show every subset
    /// and candidate it considered). Off by default so normal optimization stays
    /// allocation-light; the UI turns it on when a user asks "why this plan?".
    bool                     collectTrace = false;
    std::vector<std::string> trace;

    NodeId mintNodeId() { return (*nextNodeId)++; }
};

struct RuleResult {
    PlanNodePtr root;
    bool        changed = false;   ///< drives the fixpoint loop
};

/// A plan-to-plan rewrite.
///
/// Rules are an interface (virtual dispatch) while expressions are a tagged
/// union (Architecture Decision 8). That is deliberate: expressions are a
/// *closed* set pattern-matched in hot loops, so a switch is the right tool;
/// rules are an *open* set that grows every milestone and is invoked a handful
/// of times per query, so an interface is the right tool.
class OptimizationRule {
public:
    virtual ~OptimizationRule() = default;
    virtual const char* name() const = 0;

    /// Takes ownership of the tree and returns the (possibly new) root.
    /// Must be idempotent: applied to its own output it reports changed=false.
    virtual RuleResult apply(PlanNodePtr root, RuleContext& ctx) const = 0;
};

}  // namespace qpe
