#pragma once
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "../common/result.hpp"

namespace qpe {

class PostgresPlanNode;
using PostgresPlanNodePtr = std::unique_ptr<PostgresPlanNode>;

/// A node in a plan **PostgreSQL** produced.
///
/// ### Why this is a separate type from our `PlanNode` / `PhysicalNode`
///
/// The spec says to keep PostgreSQL's plan model separate unless there is a clean
/// reason to merge, and there is not. Three reasons, in increasing importance:
///
/// 1. **It is a different vocabulary.** PostgreSQL has `Bitmap Heap Scan`,
///    `Gather Merge`, `Memoize`, `Incremental Sort`, `Subquery Scan`, CTE scans and
///    parallel workers. We have eight operators. Forcing its tree into ours would
///    mean either inventing operators we do not implement or discarding nodes, and
///    both make the comparison a lie.
/// 2. **It carries different facts.** Its costs are in PostgreSQL's units, its
///    `Plan Rows` come from its estimator, and `Actual Rows` is a measurement that
///    our tree has no equivalent of. Putting them in the same struct invites code
///    that adds a measured number to an estimated one.
/// 3. **It is untrusted input.** This is parsed from JSON a server sent us. Our plan
///    types are built by our own planner and are assumed well-formed; this one must
///    tolerate missing fields, unknown node types and future PostgreSQL versions.
///    Every field here is optional for that reason.
///
/// So the comparison layer holds *both* trees side by side and compares them
/// explicitly, field by field, with no implicit conversion anywhere.
class PostgresPlanNode {
public:
    /// `Node Type`, verbatim — e.g. "Hash Join", "Seq Scan", "Gather Merge".
    /// Deliberately not mapped onto an enum: an unknown node type from a newer
    /// server must survive the round trip, and an enum would force it to
    /// `Unknown` and lose the name.
    std::string nodeType;

    /// `Parent Relationship`: "Outer", "Inner", "Member", "SubPlan", "InitPlan".
    std::string parentRelationship;
    /// `Join Type` for join nodes: "Inner", "Left", "Semi", ...
    std::string joinType;
    /// `Strategy` for aggregates and sorts: "Hashed", "Plain", "Sorted".
    std::string strategy;

    std::string relationName;
    std::string alias;
    std::string indexName;

    /// Condition text as PostgreSQL rendered it. Kept as a string on purpose: it is
    /// PostgreSQL's own expression printer's output, not something we can bind.
    std::string filter;
    std::string joinFilter;
    std::string hashCondition;
    std::string indexCondition;
    std::string recheckCondition;

    /// Estimator output. **PostgreSQL's** cost units, which are not our cost units
    /// and not comparable with them.
    std::optional<double> startupCost;
    std::optional<double> totalCost;
    std::optional<double> planRows;
    std::optional<double> planWidth;

    /// Measurements, present only under EXPLAIN ANALYZE.
    std::optional<double> actualStartupTimeMs;
    std::optional<double> actualTotalTimeMs;
    std::optional<double> actualRows;
    std::optional<double> actualLoops;

    /// Parallelism, which our engine has no concept of at all.
    std::optional<int>  workersPlanned;
    std::optional<int>  workersLaunched;
    std::optional<bool> parallelAware;

    /// Sort keys / group keys, verbatim.
    std::vector<std::string> sortKeys;
    std::vector<std::string> groupKeys;

    /// Buffer counts, when EXPLAIN (BUFFERS) was requested.
    std::optional<double> sharedHitBlocks;
    std::optional<double> sharedReadBlocks;

    std::vector<PostgresPlanNodePtr> children;

    /// `actualRows` is per *loop* in PostgreSQL's output. Total rows produced is
    /// rows x loops, and confusing the two is the single most common mistake when
    /// reading EXPLAIN ANALYZE on a nested loop's inner side.
    std::optional<double> totalActualRows() const;

    /// One-line label, e.g. `Hash Join` or `Seq Scan on users u`.
    std::string label() const;

    PostgresPlanNodePtr clone() const;
};

/// A whole plan as PostgreSQL reported it.
struct PostgresPlan {
    PostgresPlanNodePtr root;

    /// Present under EXPLAIN ANALYZE.
    std::optional<double> planningTimeMs;
    std::optional<double> executionTimeMs;

    /// True when this came from EXPLAIN ANALYZE, i.e. **the query was executed**.
    bool analyzed = false;

    /// The raw JSON the server returned, kept so nothing is silently lost and so a
    /// developer can see exactly what was parsed from what.
    std::string rawJson;

    size_t nodeCount() const;

    /// Render as a tree, in the shape our own plan printer uses, so the two can be
    /// put side by side.
    std::string render(bool withEstimates = true, bool withActuals = true) const;
};

/// Parse the output of `EXPLAIN (FORMAT JSON) ...`.
///
/// PostgreSQL returns a one-row, one-column result whose value is a JSON array with
/// a single object holding a `"Plan"` key. Every field is optional, because which
/// ones appear depends on the node type, the options requested and the server
/// version — and an integration that breaks on a new PostgreSQL release because a
/// field moved is not much of an integration.
Result<PostgresPlan> parseExplainJson(const std::string& json);

}  // namespace qpe
