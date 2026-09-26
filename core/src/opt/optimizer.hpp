#pragma once
#include <memory>
#include <string>
#include <vector>

#include "../plan/plan_node.hpp"
#include "optimization_event.hpp"
#include "rule.hpp"

namespace qpe {

/// Everything the optimizer produced for one plan.
struct OptimizationResult {
    /// Deep copy of the input, IDs preserved — the "before" of the comparison.
    LogicalPlanPtr originalPlan;
    /// The rewritten plan. Node IDs that survived are the same as in the
    /// original, so the two trees can be matched node for node.
    LogicalPlanPtr optimizedPlan;

    /// Applied transformations in the order they happened, followed by notes on
    /// predicates that could not move (outcome Blocked), each describing the
    /// FINAL plan exactly once.
    std::vector<OptimizationEvent> events;

    int  passes = 0;
    bool reachedFixpoint = false;
    std::vector<std::string> rulesApplied;

    /// Structural problems found in the rewritten plan. Always expected empty;
    /// if not, the optimizer has a bug and `optimizedPlan` holds a copy of the
    /// original instead (`fellBack` is set). Returning a slower plan is
    /// acceptable; returning a wrong one is not.
    std::vector<std::string> validationErrors;
    bool fellBack = false;

    size_t count(EventOutcome o) const;
};

/// Applies rules to a fixpoint.
///
/// Each pass runs every rule once. The loop stops at the first pass in which no
/// rule reports a change, or after `maxPasses` (Architecture §2.2: a pair of
/// rules that undo each other would otherwise loop forever). With only
/// predicate pushdown registered, the second pass is always the confirming one.
class Optimizer {
public:
    /// The standard rule set for this milestone: PredicatePushdown.
    static Optimizer withDefaultRules();

    void addRule(std::unique_ptr<OptimizationRule> rule);
    void setMaxPasses(int n) { maxPasses_ = n; }

    OptimizationResult optimize(const LogicalPlan& plan) const;

private:
    std::vector<std::unique_ptr<OptimizationRule>> rules_;
    int maxPasses_ = 20;
};

}  // namespace qpe
