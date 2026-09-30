#pragma once
#include <memory>
#include <string>
#include <vector>

#include "../binder/bound_expression.hpp"
#include "../catalog/schema.hpp"
#include "../plan/plan_node.hpp"

namespace qpe {

/// One node of the join graph: a single-relation input to the join region.
///
/// It is NOT necessarily a bare scan. After Milestone 4 a relation's input is
/// typically `Project(Filter(Scan))` — pushdown put the filter there and pruning
/// put the projection on top. The whole chain is one graph node, so reordering
/// carries the pushed-down predicates and pruned projections along with it and
/// cannot undo either.
struct JoinRelation {
    RelationId  id = 0;
    std::string tableName;
    std::string alias;          ///< alias if written, else the table name
    /// The subtree producing this relation, owned by the graph (a clone: the
    /// original plan is never mutated during extraction).
    PlanNodePtr subtree;

    RelationSet set() const { return relationSetOf(id); }
    std::string label() const {
        return (alias.empty() || alias == tableName) ? tableName : tableName + " AS " + alias;
    }
};

/// One join conjunct, with the relations it touches.
///
/// Conditions are stored as expressions, not strings, and their reach comes from
/// the RelationSet the binder computed in Milestone 3 — never from matching table
/// names. A condition over three or more relations (a hyper-edge) is supported:
/// applicability is a set test, not a pair test.
struct JoinCondition {
    BoundExprPtr expression;
    RelationSet  relations = 0;

    /// Can this condition be evaluated by a join of `left` and `right`, and does
    /// it actually connect them? Both halves matter: a condition entirely inside
    /// one side is not a connector, and one reaching outside cannot be evaluated.
    bool connects(RelationSet left, RelationSet right) const {
        const RelationSet both = left | right;
        return relationSetSubsetOf(relations, both) &&
               !relationSetSubsetOf(relations, left) &&
               !relationSetSubsetOf(relations, right);
    }
};

/// A pair of relations that some condition connects. Derived from the
/// conditions; present for display, connectivity and tests.
struct JoinEdge {
    RelationId               a = 0;
    RelationId               b = 0;
    std::vector<std::string> conditions;   ///< rendered, for display
};

/// The relations and join conditions of one maximal inner-join region.
class JoinGraph {
public:
    void addRelation(JoinRelation relation);
    void addCondition(JoinCondition condition);

    const std::vector<JoinRelation>&  relations() const { return relations_; }
    const std::vector<JoinCondition>& conditions() const { return conditions_; }

    size_t      size() const { return relations_.size(); }
    RelationSet allRelations() const;

    /// Index of the relation with this id, or nullopt.
    const JoinRelation* find(RelationId id) const;

    /// Pairs connected by at least one condition, in deterministic (a,b) order.
    std::vector<JoinEdge> edges() const;

    /// Is every relation reachable from every other through the conditions?
    ///
    /// A disconnected graph means some join has no usable predicate, which can
    /// only be answered with a Cartesian product. We detect it and say so rather
    /// than inventing a join condition.
    bool isConnected() const;

    /// Relations reachable from `start` through conditions.
    RelationSet connectedComponentOf(RelationId start) const;

    /// Conditions that a join of `left` and `right` would evaluate.
    std::vector<const JoinCondition*> connectingConditions(RelationSet left,
                                                           RelationSet right) const;

    /// Human-readable rendering: relations, then edges. Deterministic.
    std::string render() const;

private:
    std::vector<JoinRelation>  relations_;
    std::vector<JoinCondition> conditions_;
};

/// Set of relation labels for a RelationSet, e.g. "{users AS u, orders AS o}".
std::string describeRelationSet(const JoinGraph& graph, RelationSet set);

}  // namespace qpe
