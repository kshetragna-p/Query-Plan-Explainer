#include "optimizer.hpp"

#include <algorithm>
#include <utility>

#include "../plan/plan_validator.hpp"
#include "rules/predicate_pushdown.hpp"
#include "rules/join_reordering.hpp"
#include "rules/projection_pruning.hpp"

namespace qpe {

size_t OptimizationResult::count(EventOutcome o) const {
    return static_cast<size_t>(std::count_if(events.begin(), events.end(),
                                             [o](const OptimizationEvent& e) {
                                                 return e.outcome == o;
                                             }));
}

Optimizer Optimizer::withDefaultRules() {
    // The placeholder estimator, clearly labelled as such. Milestone 6 replaces
    // it via the overload below.
    return withDefaultRules(std::make_shared<NominalCostEstimator>());
}

Optimizer Optimizer::withDefaultRules(std::shared_ptr<CostEstimator> estimator) {
    Optimizer o;
    o.estimator_ = std::move(estimator);
    // Order matters: pushdown first, then pruning. Moving filters does not
    // change WHICH columns the plan needs (the requirement is a union over all
    // ancestors), but it does change where they are needed, and running pushdown
    // on the simpler tree keeps it simple. See ProjectionPruning's header for why
    // the two rules cannot fight each other.
    o.addRule(std::make_unique<PredicatePushdown>());
    o.addRule(std::make_unique<ProjectionPruning>());
    // Cost-based, so last (Architecture Decision 12). It reads the estimator by
    // reference; the optimizer owns it.
    o.addRule(std::make_unique<JoinReordering>(*o.estimator_));
    return o;
}

void Optimizer::addRule(std::unique_ptr<OptimizationRule> rule) {
    rules_.push_back(std::move(rule));
}

namespace {
void collectRelationNames(const PlanNode& n, std::map<RelationId, std::string>& out) {
    if (n.op == LogicalOperatorType::LogicalScan) {
        out[n.relation] = (n.alias.empty() || n.alias == n.tableName)
                              ? n.tableName
                              : n.tableName + " AS " + n.alias;
    }
    for (const auto& c : n.children) collectRelationNames(*c, out);
}
}  // namespace

OptimizationResult Optimizer::optimize(const LogicalPlan& plan) const {
    OptimizationResult result;
    result.originalPlan = plan.clone();
    if (estimator_) {
        result.costEstimatorName    = estimator_->name();
        result.costEstimatesAreReal = estimator_->providesRealCosts();
    }

    PlanNodePtr working = plan.root().clone();
    NodeId      nextId  = plan.nextNodeId();

    std::map<RelationId, std::string> names;
    collectRelationNames(plan.root(), names);

    std::vector<OptimizationEvent> applied;
    std::vector<OptimizationEvent> finalNotes;

    for (int pass = 1; pass <= maxPasses_; ++pass) {
        bool anyChanged = false;
        std::vector<OptimizationEvent> passEvents;
        // The trace describes one enumeration run. Every pass re-derives it, so
        // only the last pass's copy is kept — it is the one that describes the
        // plan actually returned, exactly as with the Blocked notes below.
        result.trace.clear();

        for (const auto& rule : rules_) {
            RuleContext ctx;
            ctx.nextNodeId    = &nextId;
            ctx.relationNames = names;
            ctx.collectTrace  = collectTrace_;

            RuleResult r = rule->apply(std::move(working), ctx);
            working = std::move(r.root);

            if (r.changed) {
                anyChanged = true;
                if (std::find(result.rulesApplied.begin(), result.rulesApplied.end(),
                              rule->name()) == result.rulesApplied.end()) {
                    result.rulesApplied.push_back(rule->name());
                }
            }
            for (auto& line : ctx.trace) result.trace.push_back(std::move(line));
            for (auto& e : ctx.events) {
                e.pass = pass;
                if (e.ruleName.empty()) e.ruleName = rule->name();
                passEvents.push_back(std::move(e));
            }
        }
        result.passes = pass;

        if (!anyChanged) {
            // Stable. "Blocked" notes are re-derived every pass; keeping only the
            // stable pass's copies means each describes the final plan once.
            for (auto& e : passEvents) {
                if (e.outcome == EventOutcome::Blocked) finalNotes.push_back(std::move(e));
            }
            result.reachedFixpoint = true;
            break;
        }
        for (auto& e : passEvents) {
            if (e.outcome != EventOutcome::Blocked) applied.push_back(std::move(e));
        }
    }

    // The driver, not the rules, owns ordering (Architecture §3.6).
    for (auto& e : applied)    result.events.push_back(std::move(e));
    for (auto& e : finalNotes) result.events.push_back(std::move(e));
    for (size_t i = 0; i < result.events.size(); ++i) {
        result.events[i].sequence = static_cast<int>(i + 1);
    }

    auto optimized = std::make_unique<LogicalPlan>(std::move(working), nextId);
    result.validationErrors = validatePlan(*optimized);
    if (!result.validationErrors.empty()) {
        result.fellBack      = true;
        result.optimizedPlan = plan.clone();
    } else {
        result.optimizedPlan = std::move(optimized);
    }
    return result;
}

}  // namespace qpe
