#pragma once
#include <memory>
#include <string>
#include <string>
#include <vector>

#include "../cost/cost_estimator.hpp"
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

    /// Step-by-step enumeration detail, populated only when trace collection is
    /// enabled. The engine-side explain facility (join subsets, candidates, the
    /// selected plan) that the UI will surface as "why this plan?".
    std::vector<std::string> trace;

    /// Which estimator ranked the cost-based decisions, and whether its numbers
    /// are real. Reported so nobody mistakes placeholder units for costs.
    std::string costEstimatorName;
    bool        costEstimatesAreReal = false;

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
    /// The standard rule set: PredicatePushdown, ProjectionPruning,
    /// JoinOrderOptimization. The returned optimizer owns a placeholder cost
    /// estimator; `withRules(estimator)` supplies a different one.
    static Optimizer withDefaultRules();

    /// Same rule set, ranked by a caller-supplied estimator. This is the seam
    /// Milestone 6 plugs the real cost model into.
    static Optimizer withDefaultRules(std::shared_ptr<CostEstimator> estimator);

    void addRule(std::unique_ptr<OptimizationRule> rule);

    /// Keep an estimator alive for the rules that hold a reference to it.
    ///
    /// Needed when assembling a rule set by hand rather than through
    /// `withDefaultRules`: `JoinReordering` takes its estimator by reference, so
    /// something has to own it for as long as the optimizer lives. The benchmark
    /// harness builds partial rule sets to attribute a cost change to one rule, and
    /// without this the estimator would be destroyed before `optimize` ran.
    void setCostEstimator(std::shared_ptr<CostEstimator> estimator) {
        estimator_ = std::move(estimator);
    }

    void setMaxPasses(int n) { maxPasses_ = n; }
    /// Turn on the engine-side enumeration trace.
    void setCollectTrace(bool on) { collectTrace_ = on; }

    OptimizationResult optimize(const LogicalPlan& plan) const;

private:
    std::vector<std::unique_ptr<OptimizationRule>> rules_;
    /// Kept alive for the rules that hold a reference to it.
    std::shared_ptr<CostEstimator> estimator_;
    int  maxPasses_    = 20;
    bool collectTrace_ = false;
};

}  // namespace qpe
