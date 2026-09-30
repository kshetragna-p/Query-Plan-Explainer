#pragma once
#include <string>
#include <vector>

#include "../binder/bound_expression.hpp"
#include "../catalog/schema.hpp"
#include "../plan/plan_node.hpp"

namespace qpe {

/// What the join enumerator needs to know about one candidate join in order to
/// estimate it. Passed by the enumerator, filled by the estimator.
struct JoinCostInput {
    RelationSet leftRelations  = 0;
    RelationSet rightRelations = 0;
    /// The conjuncts this join will evaluate. Empty means a cross product.
    std::vector<const BoundExpression*> conditions;
    /// True when no condition connects the two inputs — the join is a Cartesian
    /// product. Estimators are expected to treat this as expensive.
    bool crossProduct = false;
};

/// Cost and cardinality estimation, behind an interface.
///
/// The join-order enumerator depends ONLY on this. Milestone 6 implements the
/// real estimator (statistics, selectivity, page-based scan costs, per-operator
/// physical costs) and plugs it in without the enumerator changing.
///
/// Estimates are returned as `PlanEstimates`, the same optional-valued struct
/// plan nodes already carry, so a real estimator's numbers land directly in the
/// nodes and in the existing JSON contract with no shape change. An estimator
/// that cannot produce a number returns `std::nullopt` for it — "unknown" is a
/// first-class answer, distinct from zero.
class CostEstimator {
public:
    virtual ~CostEstimator() = default;

    /// Short identifier, shown in optimization events so a reader always knows
    /// which estimator produced a decision.
    virtual const char* name() const = 0;

    /// True only for `StatisticsCostEstimator` (Milestone 6). The optimizer reports
    /// this alongside its decisions so no one mistakes nominal units for real
    /// costs.
    virtual bool providesRealCosts() const = 0;

    virtual PlanEstimates estimateScan(const PlanNode& scan) const = 0;
    virtual PlanEstimates estimateFilter(const PlanNode& filter,
                                        const PlanEstimates& input) const = 0;
    virtual PlanEstimates estimateProjection(const PlanNode& projection,
                                            const PlanEstimates& input) const = 0;
    virtual PlanEstimates estimateJoin(const JoinCostInput& join,
                                       const PlanEstimates& left,
                                       const PlanEstimates& right) const = 0;

    /// Added in Milestone 6. Milestone 5 only needed the four operators that can
    /// appear inside a join region; a full plan also has these three, and
    /// `estimateSubtree` used to pass their input straight through. They are pure
    /// virtual rather than defaulted so that a new estimator cannot silently
    /// inherit "a sort is free".
    virtual PlanEstimates estimateSort(const PlanNode& sort,
                                       const PlanEstimates& input) const = 0;
    virtual PlanEstimates estimateAggregate(const PlanNode& aggregate,
                                            const PlanEstimates& input) const = 0;
    virtual PlanEstimates estimateLimit(const PlanNode& limit,
                                        const PlanEstimates& input) const = 0;

    /// Walk a subtree bottom-up and estimate its result. Used for the leaves of
    /// the join graph, which after Milestone 4 are Project/Filter chains over a
    /// scan rather than bare scans.
    PlanEstimates estimateSubtree(const PlanNode& node) const;
};

/// An estimator that knows nothing.
///
/// Honest baseline: the catalog carries no statistics yet, so this returns no
/// numbers at all. With it, every candidate ties on cost and the enumerator
/// falls back to its structural tie-break rules. Useful for proving that the
/// enumeration itself is correct and deterministic without any invented values.
class UnavailableCostEstimator final : public CostEstimator {
public:
    const char* name() const override { return "UnavailableCostEstimator"; }
    bool providesRealCosts() const override { return false; }

    PlanEstimates estimateScan(const PlanNode&) const override { return {}; }
    PlanEstimates estimateFilter(const PlanNode&, const PlanEstimates&) const override { return {}; }
    PlanEstimates estimateProjection(const PlanNode&, const PlanEstimates&) const override { return {}; }
    PlanEstimates estimateJoin(const JoinCostInput&, const PlanEstimates&,
                               const PlanEstimates&) const override { return {}; }
    PlanEstimates estimateSort(const PlanNode&, const PlanEstimates&) const override { return {}; }
    PlanEstimates estimateAggregate(const PlanNode&, const PlanEstimates&) const override { return {}; }
    PlanEstimates estimateLimit(const PlanNode&, const PlanEstimates&) const override { return {}; }
};

/// ### TEMPORARY — REPLACE IN MILESTONE 6 ###
///
/// A structural placeholder, NOT a cost model. It exists so the enumerator has
/// something to rank candidates with before real statistics exist, and its
/// numbers are **nominal units with no relationship to rows, pages or time**.
///
/// What it assumes, all of it arbitrary and deliberately crude:
///   - every base relation has the same nominal size (`kNominalRelationRows`)
///   - a filter reduces its input by a fixed factor
///   - an equi-join of N nominal rows with M produces `N*M / reduction^k`, where
///     k is the number of conjuncts the join applies
///   - a cross product applies no reduction at all
///
/// The one thing it gets structurally right — and the only reason it is useful —
/// is that it prefers joining more tightly constrained relation pairs first and
/// strongly prefers any order over a Cartesian product. Nothing here should ever
/// be quoted as a cost saving.
class NominalCostEstimator final : public CostEstimator {
public:
    static constexpr double kNominalRelationRows = 1000.0;
    static constexpr double kFilterReduction     = 3.0;
    static constexpr double kEquiJoinReduction   = 100.0;
    static constexpr double kCpuPerRow          = 1.0;

    const char* name() const override { return "NominalCostEstimator (placeholder)"; }
    bool providesRealCosts() const override { return false; }

    PlanEstimates estimateScan(const PlanNode& scan) const override;
    PlanEstimates estimateFilter(const PlanNode& filter,
                                 const PlanEstimates& input) const override;
    PlanEstimates estimateProjection(const PlanNode& projection,
                                     const PlanEstimates& input) const override;
    PlanEstimates estimateJoin(const JoinCostInput& join, const PlanEstimates& left,
                               const PlanEstimates& right) const override;
    PlanEstimates estimateSort(const PlanNode& sort,
                               const PlanEstimates& input) const override;
    PlanEstimates estimateAggregate(const PlanNode& aggregate,
                                    const PlanEstimates& input) const override;
    PlanEstimates estimateLimit(const PlanNode& limit,
                                const PlanEstimates& input) const override;
};

}  // namespace qpe
