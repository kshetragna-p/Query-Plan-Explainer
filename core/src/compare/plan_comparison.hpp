#pragma once
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "../db/postgres_plan.hpp"
#include "../physical/physical_node.hpp"

namespace qpe {

/// A quantity, together with **whose** quantity it is and in what units.
///
/// This type exists to make one specific mistake impossible to write by accident.
/// Our cost model produces numbers in *our* cost units; PostgreSQL produces numbers
/// in *PostgreSQL's* cost units. The two have no conversion between them, so
/// `ourCost / postgresCost` is a number with no meaning, and printing it as a
/// "speedup" would be the single most misleading thing this project could do.
///
/// There is deliberately **no arithmetic operator** on this struct. You cannot
/// subtract one `Measurement` from another, and you cannot divide them. Comparing
/// them requires reading `units` and deciding, at the call site, that the comparison
/// is meaningful — which for costs it is not, and for row counts it is.
struct Measurement {
    enum class Source {
        OurEstimate,        ///< our cost model, in our cost units
        PostgresEstimate,   ///< PostgreSQL's planner, in PostgreSQL's cost units
        PostgresActual,     ///< measured by PostgreSQL during execution
    };

    enum class Unit {
        Rows,               ///< comparable across sources: a row is a row
        OurCostUnits,       ///< comparable only with other OurCostUnits
        PostgresCostUnits,  ///< comparable only with other PostgresCostUnits
        Milliseconds,       ///< a real measurement of time
    };

    Source source;
    Unit   unit;
    double value = 0.0;

    /// True when two measurements may legitimately be compared with each other.
    /// Rows and milliseconds are commensurable across sources; cost units are not
    /// commensurable with anything but themselves.
    static bool comparable(const Measurement& a, const Measurement& b);

    std::string describe() const;
};

const char* toString(Measurement::Source s);
const char* toString(Measurement::Unit u);

/// One operator, lined up across the two planners where that is possible.
struct OperatorComparison {
    /// Our operator, e.g. "PhysicalHashJoin". Empty when PostgreSQL produced a node
    /// we have no counterpart for.
    std::string ourOperator;
    /// PostgreSQL's node type, e.g. "Hash Join". Empty when we produced a node
    /// PostgreSQL did not.
    std::string postgresOperator;

    /// The relation, where the node is a scan — the only reliable anchor for pairing
    /// nodes between two different planners.
    std::string relation;

    std::optional<Measurement> ourEstimatedRows;
    std::optional<Measurement> postgresEstimatedRows;
    std::optional<Measurement> postgresActualRows;

    std::optional<Measurement> ourEstimatedCost;
    std::optional<Measurement> postgresEstimatedCost;
    std::optional<Measurement> postgresActualTime;

    /// True when both planners chose the same *kind* of operator. Computed by a
    /// documented name mapping, not by string equality, and nullopt when there is
    /// nothing to compare.
    std::optional<bool> sameOperatorKind;

    /// Row-estimate accuracy, as a ratio of estimated to actual. Only ever populated
    /// when an actual row count exists — rows are commensurable, so this ratio is
    /// meaningful in a way a cost ratio is not.
    std::optional<double> ourRowEstimateRatio;
    std::optional<double> postgresRowEstimateRatio;
};

/// The result of comparing our plan with PostgreSQL's.
///
/// Every field is optional and populated **only when it genuinely exists**. An
/// absent PostgreSQL plan means the database was not reachable or was not asked;
/// absent actuals mean `EXPLAIN ANALYZE` was not run. Nothing is filled in with a
/// zero or a placeholder, because a zero here would be read as a measurement.
struct PlanComparison {
    std::string sql;

    /// Our optimized physical plan. Owned, so the comparison can outlive the planner.
    PhysicalNodePtr ourPlan;
    /// PostgreSQL's plan, in PostgreSQL's own vocabulary.
    PostgresPlanNodePtr postgresPlan;

    std::optional<Measurement> ourEstimatedCost;
    std::optional<Measurement> postgresEstimatedCost;
    std::optional<Measurement> ourEstimatedRows;
    std::optional<Measurement> postgresEstimatedRows;
    std::optional<Measurement> actualRows;
    std::optional<Measurement> actualExecutionTime;
    std::optional<Measurement> postgresPlanningTime;

    /// True when PostgreSQL actually executed the query (EXPLAIN ANALYZE).
    bool postgresExecuted = false;

    /// Whether our estimates rested on any defaulted statistic. Carried here so a
    /// reader of the comparison is not misled into treating a defaulted estimate as
    /// a considered one.
    bool ourEstimatesUsedDefaults = false;
    /// What the statistics were labelled, e.g. "PostgreSQL public" or "sample
    /// statistics".
    std::string ourStatisticsSource;

    std::vector<OperatorComparison> operators;

    /// Populated when the database could not be reached or refused the query, so the
    /// comparison object can carry its own explanation rather than needing a
    /// separate error channel.
    std::string postgresUnavailableReason;

    size_t ourNodeCount() const;
    size_t postgresNodeCount() const;

    /// Side-by-side trees.
    std::string renderSideBySide() const;
    /// Per-operator estimated-vs-actual table.
    std::string renderOperatorTable() const;
    /// The full report, including the units disclaimer.
    std::string render() const;

    /// The disclaimer that must accompany any presentation of these numbers. One
    /// place, so the CLI, the JSON and the future UI cannot drift apart.
    static const char* unitsDisclaimer();
};

/// Builds a `PlanComparison`.
///
/// Knows nothing about how either plan was obtained: it takes the two trees and
/// lines them up. That keeps it testable without a database and keeps the optimizer
/// out of PostgreSQL's way.
class PlanComparer {
public:
    /// Pair our operator name with PostgreSQL's node type where they mean the same
    /// thing. Deliberately conservative — an unmapped pair reports `nullopt` rather
    /// than guessing, because a false "these agree" is worse than an honest "unknown".
    static std::optional<bool> sameOperatorKind(const std::string& ourOperator,
                                                const std::string& postgresNodeType);

    /// Compare, pairing scan nodes by relation name.
    ///
    /// Why only scans: two independent planners may produce different tree shapes,
    /// different numbers of nodes, and operators the other has no concept of
    /// (`Gather Merge`, `Memoize`). A scan of `users` is the one node both are
    /// guaranteed to have and that can be identified unambiguously. Pretending to
    /// pair joins positionally would produce confident nonsense the moment the
    /// shapes diverged — which is exactly when a comparison is most interesting.
    static PlanComparison compare(std::string sql, const PhysicalNode& ourPlan,
                                  const PostgresPlan* postgresPlan);

    /// A comparison with no PostgreSQL side, carrying the reason.
    static PlanComparison ourPlanOnly(std::string sql, const PhysicalNode& ourPlan,
                                      std::string unavailableReason);
};

}  // namespace qpe
