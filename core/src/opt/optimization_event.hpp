#pragma once
#include <optional>
#include <string>
#include <vector>

#include "../plan/plan_node.hpp"

namespace qpe {

/// What happened to a predicate. The UI groups the timeline by this.
enum class EventOutcome {
    Pushed,          ///< moved below one or more operators
    MergedIntoJoin,  ///< referenced both inputs; became part of the join condition
    FiltersMerged,   ///< two adjacent filters combined into one
    ColumnsPruned,   ///< a narrowing projection was inserted
    JoinReordered,   ///< a join region's order was chosen by enumeration
    PhysicalOperatorSelected,  ///< one algorithm chosen from several costed candidates
    Blocked,         ///< could not move further; `reason` says why
};

const char* toString(EventOutcome o);

/// The estimated effect of a transformation, in cost units.
///
/// Populated from Milestone 6 onward, and only where a real comparison exists:
/// physical operator selection has two costed candidates, so `costBefore` holds
/// the alternative that was rejected and `costAfter` the one selected. These are
/// ESTIMATES produced by this project's own cost model. They are not
/// measurements, they are not milliseconds, and they are not comparable with any
/// other system's cost figures.
struct CostDelta {
    std::optional<double> rowsBefore, rowsAfter, costBefore, costAfter;
};

/// One explained transformation — the "explainer" payload (Architecture §3.6).
///
/// Every field is generated from the structural facts of the rewrite. The rule
/// knows the predicate, which relations it references, and which operators it
/// crossed; `reason` is composed from exactly those facts, never hand-written
/// per query (Architecture Decision 10).
struct OptimizationEvent {
    int          sequence = 0;       ///< assigned by the driver, not the rule
    int          pass     = 0;       ///< which fixpoint pass produced it
    std::string  ruleName;
    EventOutcome outcome  = EventOutcome::Pushed;

    std::string  predicate;          ///< rendered conjunct; empty for ColumnsPruned

    /// Node identity contract, so a UI knows which tree to look in:
    ///   Pushed / MergedIntoJoin / FiltersMerged
    ///       fromNode — the filter or join it came from, in the ORIGINAL plan
    ///       toNode   — the node it now sits above or inside, in the OPTIMIZED plan
    ///   ColumnsPruned
    ///       fromNode — the node whose output was narrowed, in the OPTIMIZED plan
    ///                  (it may be a node an earlier rule created)
    ///       toNode   — the inserted projection, in the OPTIMIZED plan
    /// `affectedNodes` always lists every node the event touches, newest first.
    NodeId       fromNode = 0;
    NodeId       toNode   = 0;
    std::vector<NodeId> affectedNodes;

    std::string  before;             ///< where it was evaluated
    std::string  after;              ///< where it is evaluated now
    std::string  reason;             ///< why the move is valid (or impossible)

    std::optional<CostDelta> costImpact;   ///< set where a real cost comparison exists
};

}  // namespace qpe
