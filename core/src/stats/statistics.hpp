#pragma once
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "../catalog/types.hpp"

namespace qpe {

/// What we know about one column.
///
/// **Every field is optional, and that is the whole point.** A statistic that
/// was never supplied must be distinguishable from a statistic that happens to
/// be zero: `nullFraction == 0` means "this column has no NULLs", while
/// `nullFraction == nullopt` means "nobody told us". The estimator branches on
/// that difference, and the confidence it reports depends on it.
///
/// Min/max are held as `double` and are only meaningful for numeric columns.
/// For strings and booleans we deliberately do not record them: a lexicographic
/// range estimate needs a string-to-fraction mapping that this project has no
/// honest way to build, so rather than fabricate one the estimator falls back to
/// a documented default and says so.
struct ColumnStatistics {
    /// Number of distinct non-null values (NDV). The single most important
    /// statistic in the whole model: equality selectivity and join cardinality
    /// both reduce to it.
    std::optional<double> distinctValues;

    /// Fraction of rows where the column is NULL, in [0, 1].
    std::optional<double> nullFraction;

    /// Numeric range. Both must be present for a range estimate to be attempted,
    /// and `minimumValue <= maximumValue` is validated on load.
    std::optional<double> minimumValue;
    std::optional<double> maximumValue;

    bool hasRange() const {
        return minimumValue.has_value() && maximumValue.has_value();
    }
    bool anyKnown() const {
        return distinctValues || nullFraction || minimumValue || maximumValue;
    }
};

/// What we know about one table.
struct TableStatistics {
    /// Rows in the table. Absent means unknown, not empty.
    std::optional<double> rowCount;

    /// Storage pages. Optional because a caller may know row counts without
    /// knowing physical layout; the cost model derives an estimate from
    /// `rowCount` and a configured rows-per-page when this is absent.
    std::optional<double> pageCount;

    /// Keyed by column name as the catalog spells it.
    std::map<std::string, ColumnStatistics> columns;

    const ColumnStatistics* column(const std::string& name) const {
        auto it = columns.find(name);
        return it == columns.end() ? nullptr : &it->second;
    }
};

/// Statistics for a whole database: table name -> table statistics.
struct DatabaseStatistics {
    std::map<std::string, TableStatistics> tables;

    const TableStatistics* table(const std::string& name) const {
        auto it = tables.find(name);
        return it == tables.end() ? nullptr : &it->second;
    }
};

/// Read-only access to statistics, behind an interface.
///
/// The optimizer, the cardinality estimator and the cost model all depend on
/// this and never on where the numbers came from. Today there is one
/// implementation reading a supplied `DatabaseStatistics`; Milestone 7 adds one
/// backed by `pg_class` / `pg_stats` without anything above it changing.
///
/// Deliberately *not* merged into `Catalog`. A catalog says what exists and what
/// type it has — it is required for a query to be *valid*. Statistics say how big
/// things are — they are required only for a plan to be *costed*. Conflating them
/// would make a missing row count look like a missing table.
class StatisticsCatalog {
public:
    virtual ~StatisticsCatalog() = default;

    /// Short identifier, surfaced in output so a reader knows which statistics
    /// produced an estimate.
    virtual const char* name() const = 0;

    /// nullptr when the table has no statistics.
    virtual const TableStatistics* tableStatistics(const std::string& table) const = 0;

    /// nullptr when the table or the column has no statistics.
    const ColumnStatistics* columnStatistics(const std::string& table,
                                             const std::string& column) const;

    /// Convenience used throughout the estimator.
    std::optional<double> rowCount(const std::string& table) const;
    std::optional<double> distinctValues(const std::string& table,
                                         const std::string& column) const;
};

/// A statistics catalog over an in-memory `DatabaseStatistics`.
class InMemoryStatisticsCatalog final : public StatisticsCatalog {
public:
    InMemoryStatisticsCatalog() = default;
    explicit InMemoryStatisticsCatalog(DatabaseStatistics stats, std::string label = "supplied")
        : stats_(std::move(stats)), label_(std::move(label)) {}

    const char* name() const override { return label_.c_str(); }
    const TableStatistics* tableStatistics(const std::string& table) const override {
        return stats_.table(table);
    }

    DatabaseStatistics&       mutableStatistics()       { return stats_; }
    const DatabaseStatistics& statistics() const        { return stats_; }

    /// Statistics for the sample catalog, sized so that the differences between
    /// join orders and between join algorithms are visible rather than marginal.
    /// These are invented figures for a fixture database — they are *inputs* to
    /// the model, not results produced by it.
    static InMemoryStatisticsCatalog sampleStatistics();

private:
    DatabaseStatistics stats_;
    std::string        label_ = "supplied";
};

/// An empty statistics catalog: nothing is known about anything.
///
/// Not a degenerate case to be tolerated but a case to be *tested*: every
/// estimate the model produces from it must be marked as defaulted, and the
/// optimizer must still produce a valid plan. Missing statistics are the normal
/// state of a real database that has never been ANALYZEd.
class EmptyStatisticsCatalog final : public StatisticsCatalog {
public:
    const char* name() const override { return "no statistics"; }
    const TableStatistics* tableStatistics(const std::string&) const override {
        return nullptr;
    }
};

/// Render statistics as a readable table, for `--stats` and for tests.
std::string renderStatistics(const StatisticsCatalog& stats,
                             const std::vector<std::string>& tables);

}  // namespace qpe
