#pragma once
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "../stats/statistics.hpp"
#include "database.hpp"

namespace qpe {

/// Where a single statistic came from.
///
/// The spec is explicit: do not present fallback estimates as PostgreSQL-derived.
/// That has to be tracked per *statistic*, not per table — a table can have a real
/// `reltuples` and no column statistics at all, which is exactly what happens before
/// anyone runs `ANALYZE`.
enum class StatisticOrigin {
    PostgresCatalog,   ///< read from pg_class / pg_stats
    Derived,           ///< computed from something PostgreSQL gave us
    Fallback,          ///< PostgreSQL had nothing; Milestone 6's default applies
};

const char* toString(StatisticOrigin o);

/// What the import managed to obtain, and what it had to fall back on.
///
/// Returned alongside the statistics rather than logged, so a caller can show it and
/// a test can assert on it. "It worked" is not a useful answer when half the columns
/// were missing.
struct StatisticsImportReport {
    struct TableReport {
        std::string     table;
        bool            foundInCatalog = false;
        StatisticOrigin rowCountOrigin = StatisticOrigin::Fallback;
        StatisticOrigin pageCountOrigin = StatisticOrigin::Fallback;
        /// Columns that got at least one statistic from pg_stats.
        std::vector<std::string> columnsWithStatistics;
        /// Columns the catalog knows about that pg_stats had nothing for.
        std::vector<std::string> columnsWithoutStatistics;
        /// True when `reltuples` was -1, PostgreSQL's marker for "never analyzed".
        bool neverAnalyzed = false;
    };

    std::vector<TableReport> tables;
    /// True when anything at all had to fall back.
    bool anyFallback = false;
    /// True when the import could not reach the database.
    bool connectionFailed = false;
    std::string          failureMessage;

    /// Human-readable summary, for the CLI and for test diagnostics.
    std::string render() const;
};

/// Reads PostgreSQL's own metadata into our `DatabaseStatistics`.
///
/// ```
///     pg_class    (reltuples, relpages)
///     pg_stats    (n_distinct, null_frac, histogram_bounds)
///     information_schema.columns
///                        │
///                        ▼
///            PostgresStatisticsProvider
///                        │
///                        ▼
///              DatabaseStatistics  ──▶  InMemoryStatisticsCatalog
///                        │
///                        ▼
///        CardinalityEstimator / CostModel   (Milestone 6, unchanged)
/// ```
///
/// ### The conversions that actually matter
///
/// **`reltuples` is not a row count.** It is the planner's estimate as of the last
/// `ANALYZE` or `VACUUM`, it is a float, and it is **-1** when the table has never
/// been analyzed. Treating -1 as a row count would give every unanalyzed table a
/// negative cardinality — so -1 becomes "unknown", and the fallback applies.
///
/// **`n_distinct` is signed, and the sign is semantic.** PostgreSQL stores a
/// *negative* value to mean "a fraction of the table's rows" rather than an absolute
/// count: `-1` means every value is distinct (a unique column), `-0.5` means about
/// half are. Loading it without converting would hand the cost model a negative NDV,
/// and `1/NDV` would then produce a negative selectivity. The conversion is
/// `ndv = -n_distinct x rowCount`, and it needs the row count — which is why the row
/// count is read first.
///
/// **Min and max need TWO sources, because `histogram_bounds` is often absent.**
/// PostgreSQL builds a histogram only for the values a most-common-values list does
/// not already cover. When a column has few enough distinct values to fit entirely
/// in the MCV list, `histogram_bounds` is **NULL** — and those low-cardinality
/// columns are precisely the ones range predicates get written against. Measured on
/// the sample database: `users.age` (70 distinct), `users.city` (30),
/// `orders.status` (4) and `products.category` (8) all have no histogram at all.
///
/// So the provider reads both:
///
///  * `histogram_bounds` is an **ordered** array, so its first and last elements are
///    the observed extremes.
///  * `most_common_vals` is ordered by **frequency**, not by value — so the endpoints
///    are meaningless and the minimum and maximum have to be taken over the whole
///    array. It is used only when the list is *complete*
///    (`array_length(most_common_vals) >= n_distinct`), because then it holds every
///    distinct value and the bounds it gives are exact. An incomplete list says
///    nothing about the tails, so it is ignored.
///
/// Anything non-numeric is skipped rather than guessed, exactly as the statistics
/// loader does for a string range.
class PostgresStatisticsProvider {
public:
    /// `schema` is the PostgreSQL schema to read from.
    explicit PostgresStatisticsProvider(DatabaseAdapterPtr adapter, std::string schema = "public")
        : adapter_(std::move(adapter)), schema_(std::move(schema)) {}

    /// Import statistics for the named tables.
    ///
    /// Never fails outright: a table PostgreSQL knows nothing about simply gets no
    /// statistics, and the estimator's documented defaults take over. The report says
    /// what happened.
    DatabaseStatistics import(const std::vector<std::string>& tables,
                              StatisticsImportReport* report = nullptr);

    /// Convenience: import, then wrap in a catalog labelled with its provenance, so
    /// `--stats` output says where the numbers came from.
    std::shared_ptr<InMemoryStatisticsCatalog> importCatalog(
        const std::vector<std::string>& tables, StatisticsImportReport* report = nullptr);

    /// Exposed for testing: PostgreSQL's signed `n_distinct` to an absolute NDV.
    /// Returns nullopt when it cannot be resolved (zero, or negative with no row
    /// count to scale by).
    static std::optional<double> resolveDistinctValues(double nDistinct,
                                                       std::optional<double> rowCount);

    struct Bounds {
        double minimum = 0.0;
        double maximum = 0.0;
    };

    /// Exposed for testing: first and last element of an **ordered** PostgreSQL array
    /// literal such as `{1,17,33,99}`. nullopt when it is not numeric or not ordered.
    static std::optional<Bounds> parseHistogramBounds(const std::string& arrayLiteral);

    /// Exposed for testing: minimum and maximum over an **unordered** array literal,
    /// for `most_common_vals`, which is ordered by frequency. nullopt when any element
    /// is non-numeric.
    static std::optional<Bounds> parseUnorderedBounds(const std::string& arrayLiteral);

    /// Split a PostgreSQL array literal `{a,b,"c,d"}` into its elements, respecting
    /// quoting. Exposed because it is the part most likely to be subtly wrong.
    static std::vector<std::string> parseArrayElements(const std::string& arrayLiteral);

    /// The SQL this provider runs. Exposed so tests can register fake responses for
    /// exactly these queries, and so a reader can see there is no string
    /// interpolation of user input anywhere near them.
    static std::string tableStatisticsQuery(const std::string& schema,
                                            const std::vector<std::string>& tables);
    static std::string columnStatisticsQuery(const std::string& schema,
                                             const std::vector<std::string>& tables);

private:
    DatabaseAdapterPtr adapter_;
    std::string        schema_;
};

/// Quote a string as a PostgreSQL literal: wrap in single quotes and double any
/// internal quote.
///
/// The catalog queries need table names in an `IN (...)` list, and a table name is
/// the one piece of caller-supplied text that reaches them. Parameterised queries
/// would be better still, and the README says so — but a list of names cannot be a
/// single parameter, so this exists and is unit-tested against the obvious attacks.
std::string quoteSqlLiteral(const std::string& value);

}  // namespace qpe
