#pragma once
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "../cost/cost_estimator.hpp"
#include "join_graph.hpp"

namespace qpe {

/// One plan for one subset of the relations.
struct JoinPlanCandidate {
    PlanNodePtr   plan;             ///< the (sub)tree
    RelationSet   relations = 0;    ///< what it covers
    PlanEstimates estimates;        ///< from the CostEstimator; may be all nullopt
    int           crossProducts = 0;///< how many joins in it have no condition
    int           joinCount = 0;
    /// Every conjunct applied anywhere inside, rendered. Used to prove
    /// reordering preserves conditions.
    std::vector<std::string> appliedConditions;
    std::string   signature;        ///< id-independent canonical form

    bool hasCost() const { return estimates.totalCost.has_value(); }
};

/// Result of enumerating one join region.
struct JoinEnumerationResult {
    std::optional<JoinPlanCandidate> best;
    /// Subsets solved, split combinations examined, candidates built.
    size_t subsetsSolved = 0;
    size_t splitsExamined = 0;
    size_t candidatesBuilt = 0;
    bool   hitRelationCap = false;
    bool   requiredCrossProduct = false;
    /// Human-readable enumeration trace, filled only when requested. This is the
    /// engine-side explain facility the UI will consume later.
    std::vector<std::string> trace;
};

/// Bottom-up dynamic programming over relation subsets (the DPsub formulation).
///
/// ### The recurrence
///
///     bestPlan[{Rᵢ}] = the leaf subtree for relation Rᵢ
///     bestPlan[S]    = min over splits L ⊎ R = S, both non-empty, of
///                          Join(bestPlan[L], bestPlan[R])
///                      subject to some condition connecting L and R
///
/// Optimal substructure holds because the cost of joining L and R depends on
/// those inputs only through their *results* (cardinality and cost), not their
/// internal shape — so the best plan for S can be assembled from the best plans
/// of its parts. That is System R's assumption. It stops being strictly true once
/// physical properties matter: a locally worse plan that happens to produce sorted
/// output can win globally, which is why real optimizers track "interesting
/// orders". We have no physical properties yet, so the recurrence is sound here.
///
/// ### Shape
///
/// L and R are arbitrary subsets, so this enumerates general binary (**bushy**)
/// trees, not just left-deep ones. Left-deep-only would be O(n·2ⁿ) instead of
/// O(3ⁿ) and is what a hash-join pipeline often prefers, but bushy trees are
/// genuinely better on star and snowflake shapes and the DP is no harder to get
/// right, so the extra enumeration is worth it at our sizes.
///
/// ### Avoiding duplicate work
///
/// Each subset is solved once and reused — that is the point of the DP versus
/// O(n!) naive enumeration. Within a subset, only splits whose L contains the
/// subset's lowest-numbered relation are considered: since A ⋈ B ≡ B ⋈ A at the
/// logical level, (L,R) and (R,L) are the same candidate, so fixing which side
/// holds the lowest relation halves the work without losing any distinct tree.
/// Which input becomes the physical build side is a later milestone's choice.
///
/// ### Complexity
///
/// 2ⁿ table entries; Σₖ C(n,k)·2ᵏ = 3ⁿ split enumerations. n=10 → 59,049
/// (instant); n=12 → 531,441; n=15 → 14.3M; n=20 → 3.5 billion. Beyond
/// `maxRelations` we stop and keep the original order rather than hang —
/// PostgreSQL switches to a genetic algorithm at `geqo_threshold` (default 12)
/// for the same reason.
class JoinEnumerator {
public:
    struct Options {
        /// Above this many relations, do not enumerate. 12 matches PostgreSQL's
        /// default `geqo_threshold`, and 3¹² = 531k splits is still fast.
        uint32_t maxRelations = 12;
        bool     collectTrace = false;
        /// Allow candidates with no connecting condition. Off first: a Cartesian
        /// product should never be chosen just because it is structurally
        /// possible. Turned on automatically when the graph is disconnected and
        /// there is no other way to join everything.
        bool     allowCrossProducts = false;
    };

    JoinEnumerator(const JoinGraph& graph, const CostEstimator& estimator, Options options)
        : graph_(graph), estimator_(estimator), options_(options) {}

    JoinEnumerationResult enumerate();

    /// Ordering used to pick between candidates. Public so tests can pin the
    /// tie-breaking rules down directly.
    ///
    /// In order: fewer cross products; lower total cost (when both known); lower
    /// cardinality (when both known); fewer relations on the right input (a
    /// left-deep preference, the conventional canonical form); then
    /// lexicographically smaller signature. The last rule is a total order, so
    /// two runs can never disagree.
    static bool isBetter(const JoinPlanCandidate& candidate, const JoinPlanCandidate& incumbent);

private:
    std::optional<JoinPlanCandidate> leafCandidate(const JoinRelation& relation) const;
    JoinPlanCandidate buildJoin(const JoinPlanCandidate& left, const JoinPlanCandidate& right,
                                const std::vector<const JoinCondition*>& conditions) const;
    void note(JoinEnumerationResult& result, const std::string& line) const;

    const JoinGraph&     graph_;
    const CostEstimator& estimator_;
    Options              options_;
};

/// Number of relations in a set.
uint32_t relationSetSize(RelationSet set);
/// Lowest relation id present, or kMaxRelations when empty.
uint32_t lowestRelation(RelationSet set);

}  // namespace qpe
