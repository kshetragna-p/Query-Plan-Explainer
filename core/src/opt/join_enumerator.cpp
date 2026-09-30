#include "join_enumerator.hpp"

#include <algorithm>
#include <sstream>
#include <utility>

#include "join_graph_extractor.hpp"
#include "predicate_utils.hpp"

namespace qpe {

uint32_t relationSetSize(RelationSet set) {
    uint32_t n = 0;
    while (set != 0) {
        set &= set - 1;
        n++;
    }
    return n;
}

uint32_t lowestRelation(RelationSet set) {
    for (uint32_t i = 0; i < kMaxRelations; ++i) {
        if (relationSetContains(set, i)) return i;
    }
    return kMaxRelations;
}

bool JoinEnumerator::isBetter(const JoinPlanCandidate& c, const JoinPlanCandidate& incumbent) {
    // 1. A Cartesian product is always worse than not having one.
    if (c.crossProducts != incumbent.crossProducts) {
        return c.crossProducts < incumbent.crossProducts;
    }
    // 2. Cost, when the estimator produced it for both.
    if (c.hasCost() && incumbent.hasCost() &&
        *c.estimates.totalCost != *incumbent.estimates.totalCost) {
        return *c.estimates.totalCost < *incumbent.estimates.totalCost;
    }
    // 3. Cardinality, likewise.
    if (c.estimates.estimatedRows.has_value() && incumbent.estimates.estimatedRows.has_value() &&
        *c.estimates.estimatedRows != *incumbent.estimates.estimatedRows) {
        return *c.estimates.estimatedRows < *incumbent.estimates.estimatedRows;
    }
    // 4. Structural preference: fewer relations on the right input, i.e. lean
    //    left-deep. With no cost information this is what decides, and it picks
    //    the conventional canonical shape.
    const auto rightSize = [](const JoinPlanCandidate& x) -> uint32_t {
        if (!x.plan || x.plan->op != LogicalOperatorType::LogicalJoin) return 0;
        return relationSetSize(x.plan->children[1]->relations);
    };
    if (rightSize(c) != rightSize(incumbent)) return rightSize(c) < rightSize(incumbent);
    // 5. Total order, so ties are never resolved by iteration order.
    return c.signature < incumbent.signature;
}

std::optional<JoinPlanCandidate> JoinEnumerator::leafCandidate(
    const JoinRelation& relation) const {
    if (!relation.subtree) return std::nullopt;
    JoinPlanCandidate c;
    c.plan       = relation.subtree->clone();
    c.relations  = relation.set();
    c.estimates  = estimator_.estimateSubtree(*c.plan);
    c.joinCount  = 0;
    c.signature  = joinTreeSignature(*c.plan);
    return c;
}

JoinPlanCandidate JoinEnumerator::buildJoin(
    const JoinPlanCandidate& left, const JoinPlanCandidate& right,
    const std::vector<const JoinCondition*>& conditions) const {
    JoinPlanCandidate c;
    c.relations     = left.relations | right.relations;
    c.crossProducts = left.crossProducts + right.crossProducts + (conditions.empty() ? 1 : 0);
    c.joinCount     = left.joinCount + right.joinCount + 1;

    auto join = std::make_unique<PlanNode>(LogicalOperatorType::LogicalJoin);
    join->joinType = JoinType::Inner;
    // Node IDs are assigned by the caller once the winning tree is known, so
    // enumeration never burns IDs on candidates it discards.
    join->id = 0;

    std::vector<BoundExprPtr> conjuncts;
    for (const JoinCondition* cond : conditions) conjuncts.push_back(cond->expression->clone());
    join->predicate = combineConjuncts(std::move(conjuncts));

    join->children.push_back(left.plan->clone());
    join->children.push_back(right.plan->clone());
    join->recomputeDerivedFields();

    c.appliedConditions = left.appliedConditions;
    c.appliedConditions.insert(c.appliedConditions.end(), right.appliedConditions.begin(),
                               right.appliedConditions.end());
    for (const JoinCondition* cond : conditions) {
        c.appliedConditions.push_back(boundExpressionToString(*cond->expression));
    }

    JoinCostInput costInput;
    costInput.leftRelations  = left.relations;
    costInput.rightRelations = right.relations;
    for (const JoinCondition* cond : conditions) costInput.conditions.push_back(cond->expression.get());
    costInput.crossProduct = conditions.empty();
    c.estimates = estimator_.estimateJoin(costInput, left.estimates, right.estimates);

    c.plan      = std::move(join);
    c.signature = joinTreeSignature(*c.plan);
    return c;
}

void JoinEnumerator::note(JoinEnumerationResult& result, const std::string& line) const {
    if (options_.collectTrace) result.trace.push_back(line);
}

JoinEnumerationResult JoinEnumerator::enumerate() {
    JoinEnumerationResult result;
    const uint32_t n = static_cast<uint32_t>(graph_.size());

    if (n > options_.maxRelations) {
        result.hitRelationCap = true;
        note(result, "Join region has " + std::to_string(n) + " relations, above the cap of " +
                         std::to_string(options_.maxRelations) +
                         "; keeping the original order rather than enumerating 3^" +
                         std::to_string(n) + " splits.");
        return result;
    }

    // A disconnected graph cannot be joined without a Cartesian product. Say so,
    // then allow cross products so we still return a valid plan.
    bool allowCross = options_.allowCrossProducts;
    if (!graph_.isConnected()) {
        allowCross = true;
        result.requiredCrossProduct = true;
        note(result,
             "The join graph is disconnected: at least one pair of relations has no "
             "join condition, so any complete plan must include a Cartesian product.");
    }

    note(result, graph_.render());
    note(result, "Enumerating subsets (DPsub: 2^" + std::to_string(n) + " subsets, up to 3^" +
                     std::to_string(n) + " splits)...");

    // Relations are re-indexed 0..n-1 for the DP so the bitmask stays dense even
    // when RelationIds are not (a region may not start at R0).
    std::vector<const JoinRelation*> order;
    for (const auto& r : graph_.relations()) order.push_back(&r);
    std::sort(order.begin(), order.end(),
              [](const JoinRelation* a, const JoinRelation* b) { return a->id < b->id; });

    std::map<uint32_t, JoinPlanCandidate> best;   // ordered map: deterministic iteration
    for (uint32_t i = 0; i < n; ++i) {
        auto leaf = leafCandidate(*order[i]);
        if (!leaf.has_value()) return result;
        note(result, "  Subset {" + order[i]->alias + "}: leaf " +
                         relationSetToString(leaf->relations));
        best.emplace(1u << i, std::move(*leaf));
        result.subsetsSolved++;
    }

    auto denseToRelationSet = [&](uint32_t dense) {
        RelationSet out = 0;
        for (uint32_t i = 0; i < n; ++i) {
            if ((dense & (1u << i)) != 0) out |= order[i]->set();
        }
        return out;
    };
    auto describeDense = [&](uint32_t dense) {
        std::ostringstream s;
        s << "{";
        bool first = true;
        for (uint32_t i = 0; i < n; ++i) {
            if ((dense & (1u << i)) == 0) continue;
            if (!first) s << ", ";
            s << order[i]->alias;
            first = false;
        }
        s << "}";
        return s.str();
    };

    const uint32_t full = (n == 32) ? 0xFFFFFFFFu : ((1u << n) - 1);

    // Subsets in increasing size, then increasing bitmask: deterministic, and a
    // subset's parts are always solved before the subset itself.
    std::vector<uint32_t> subsets;
    for (uint32_t s = 1; s <= full; ++s) subsets.push_back(s);
    std::stable_sort(subsets.begin(), subsets.end(), [](uint32_t a, uint32_t b) {
        return relationSetSize(a) < relationSetSize(b);
    });

    for (uint32_t s : subsets) {
        if (relationSetSize(s) < 2) continue;
        const uint32_t lowestBit = s & (~s + 1);   // keep symmetric splits out
        std::optional<JoinPlanCandidate> bestForSubset;

        // Standard subset-of-subset enumeration.
        for (uint32_t left = (s - 1) & s; left != 0; left = (left - 1) & s) {
            const uint32_t right = s & ~left;
            if (right == 0) continue;
            if ((left & lowestBit) == 0) continue;   // mirror image; already seen
            result.splitsExamined++;

            auto l = best.find(left);
            auto r = best.find(right);
            if (l == best.end() || r == best.end()) continue;

            const auto conditions =
                graph_.connectingConditions(denseToRelationSet(left), denseToRelationSet(right));
            if (conditions.empty() && !allowCross) {
                note(result, "    " + describeDense(left) + " x " + describeDense(right) +
                                 ": no connecting condition, skipped (would be a Cartesian "
                                 "product)");
                continue;
            }

            JoinPlanCandidate candidate = buildJoin(l->second, r->second, conditions);
            result.candidatesBuilt++;
            std::ostringstream line;
            line << "    candidate " << describeDense(left) << " |><| " << describeDense(right);
            if (conditions.empty()) {
                line << "   [CARTESIAN PRODUCT]";
            } else {
                line << "   on ";
                for (size_t i = 0; i < conditions.size(); ++i) {
                    if (i) line << " AND ";
                    line << boundExpressionToString(*conditions[i]->expression);
                }
            }
            if (candidate.estimates.estimatedRows.has_value()) {
                // Label the figures by what the estimator actually provides, rather
                // than hardcoding "nominal": with a real cost model these are
                // estimated rows and cost units, and calling them nominal would be
                // as misleading as the reverse was in Milestone 5.
                line << (estimator_.providesRealCosts() ? "   est. rows=" : "   nominal rows=")
                     << *candidate.estimates.estimatedRows
                     << " cost=" << candidate.estimates.totalCost.value_or(0.0);
            } else {
                line << "   cost unavailable";
            }
            note(result, line.str());

            if (!bestForSubset.has_value() || isBetter(candidate, *bestForSubset)) {
                bestForSubset = std::move(candidate);
            }
        }

        if (bestForSubset.has_value()) {
            note(result, "  Subset " + describeDense(s) + ": best is " + bestForSubset->signature);
            best.insert_or_assign(s, std::move(*bestForSubset));
            result.subsetsSolved++;
        }
    }

    auto it = best.find(full);
    if (it == best.end()) {
        note(result, "No complete plan covers all relations.");
        return result;
    }
    note(result, "Selected: " + it->second.signature);
    result.best = std::move(it->second);
    return result;
}

}  // namespace qpe
