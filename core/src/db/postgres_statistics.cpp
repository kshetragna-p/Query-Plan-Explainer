#include "postgres_statistics.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <sstream>

#include "../common/parse_number.hpp"

namespace qpe {

const char* toString(StatisticOrigin o) {
    switch (o) {
        case StatisticOrigin::PostgresCatalog: return "PostgreSQL catalog";
        case StatisticOrigin::Derived:         return "derived";
        case StatisticOrigin::Fallback:        return "fallback default";
    }
    return "unknown";
}

std::string quoteSqlLiteral(const std::string& value) {
    std::string out = "'";
    for (char c : value) {
        // Doubling the quote is the standard escape. A name containing a backslash is
        // safe because standard_conforming_strings is on by default in every modern
        // PostgreSQL, so backslash is not an escape character in a plain literal.
        if (c == '\'') out += '\'';
        out += c;
    }
    out += "'";
    return out;
}

namespace {

/// `IN ('a', 'b')`, or a guaranteed-false predicate for an empty list — never an
/// empty `IN ()`, which is a syntax error.
std::string inList(const std::vector<std::string>& values) {
    if (values.empty()) return "(NULL)";
    std::ostringstream s;
    s << "(";
    for (size_t i = 0; i < values.size(); ++i) {
        if (i) s << ", ";
        s << quoteSqlLiteral(values[i]);
    }
    s << ")";
    return s.str();
}

std::optional<double> toNumber(const Value& v) {
    if (v.isNull) return std::nullopt;
    // parseDouble rejects trailing junk: "12abc" is not a number, and silently
    // accepting the 12 would turn an upstream bug into a wrong cost estimate.
    return parseDouble(v.text);
}

std::string cell(const QueryResult& r, size_t row, const std::string& column) {
    const auto idx = r.columnIndex(column);
    if (!idx || row >= r.rows.size() || *idx >= r.rows[row].size()) return {};
    const Value& v = r.rows[row][*idx];
    return v.isNull ? std::string() : v.text;
}

std::optional<double> numberCell(const QueryResult& r, size_t row, const std::string& column) {
    const auto idx = r.columnIndex(column);
    if (!idx || row >= r.rows.size() || *idx >= r.rows[row].size()) return std::nullopt;
    return toNumber(r.rows[row][*idx]);
}

}  // namespace

// ------------------------------------------------------------- conversions ---

std::optional<double> PostgresStatisticsProvider::resolveDistinctValues(
    double nDistinct, std::optional<double> rowCount) {
    // PostgreSQL's convention, from the pg_stats documentation:
    //   > If greater than zero, the estimated number of distinct values. If less
    //   > than zero, the negative of the number of distinct values divided by the
    //   > number of rows.
    // So -1 means "every row is distinct" and -0.5 means "half as many distinct
    // values as rows". Zero means unknown.
    if (nDistinct > 0.0) return nDistinct;
    if (nDistinct == 0.0) return std::nullopt;   // unknown, not "no distinct values"

    // Negative: a fraction of the row count, so we need the row count.
    if (!rowCount.has_value() || *rowCount <= 0.0) return std::nullopt;
    const double ndv = -nDistinct * *rowCount;
    if (!std::isfinite(ndv) || ndv <= 0.0) return std::nullopt;
    return ndv;
}

std::vector<std::string> PostgresStatisticsProvider::parseArrayElements(
    const std::string& arrayLiteral) {
    std::vector<std::string> parts;
    if (arrayLiteral.size() < 2) return parts;
    if (arrayLiteral.front() != '{' || arrayLiteral.back() != '}') return parts;

    const std::string body = arrayLiteral.substr(1, arrayLiteral.size() - 2);
    if (body.empty()) return parts;

    std::string current;
    bool        inQuotes = false;
    for (size_t i = 0; i < body.size(); ++i) {
        const char c = body[i];
        if (c == '\\' && i + 1 < body.size()) {
            // Escaped character inside a quoted element.
            current += body[++i];
            continue;
        }
        if (c == '"') {
            inQuotes = !inQuotes;
            continue;   // drop the quotes; the caller wants the value
        }
        if (c == ',' && !inQuotes) {
            parts.push_back(current);
            current.clear();
            continue;
        }
        current += c;
    }
    parts.push_back(current);
    return parts;
}

std::optional<PostgresStatisticsProvider::Bounds>
PostgresStatisticsProvider::parseHistogramBounds(const std::string& arrayLiteral) {
    // histogram_bounds is ORDERED, so the endpoints are the extremes.
    const std::vector<std::string> parts = parseArrayElements(arrayLiteral);
    if (parts.size() < 2) return std::nullopt;

    const std::optional<double> lo = toNumber(Value::of(parts.front()));
    const std::optional<double> hi = toNumber(Value::of(parts.back()));
    // A non-numeric column (dates, text) cannot be placed on a numeric axis, so it is
    // refused rather than guessed — the same rule the statistics loader applies.
    if (!lo || !hi) return std::nullopt;
    // If the endpoints are not in order this is not the ordered array we think it is;
    // trusting it would produce a negative range width.
    if (*lo > *hi) return std::nullopt;

    Bounds b;
    b.minimum = *lo;
    b.maximum = *hi;
    return b;
}

std::optional<PostgresStatisticsProvider::Bounds>
PostgresStatisticsProvider::parseUnorderedBounds(const std::string& arrayLiteral) {
    // most_common_vals is ordered by FREQUENCY, so the endpoints mean nothing and the
    // bounds must be taken over every element.
    const std::vector<std::string> parts = parseArrayElements(arrayLiteral);
    if (parts.empty()) return std::nullopt;

    std::optional<double> lo;
    std::optional<double> hi;
    for (const std::string& part : parts) {
        const std::optional<double> v = toNumber(Value::of(part));
        // One non-numeric element makes the whole array non-numeric. Skipping it and
        // using the rest would silently narrow the range.
        if (!v) return std::nullopt;
        if (!lo || *v < *lo) lo = *v;
        if (!hi || *v > *hi) hi = *v;
    }
    if (!lo || !hi) return std::nullopt;

    Bounds b;
    b.minimum = *lo;
    b.maximum = *hi;
    return b;
}

// ----------------------------------------------------------------- queries ---

std::string PostgresStatisticsProvider::tableStatisticsQuery(
    const std::string& schema, const std::vector<std::string>& tables) {
    // reltuples is a float and is -1 when the table has never been analyzed;
    // relpages is 0 in the same situation. Both are returned raw and interpreted in
    // C++, so the "never analyzed" case is visible rather than smoothed over in SQL.
    std::ostringstream s;
    s << "SELECT c.relname AS table_name, "
      << "c.reltuples AS reltuples, "
      << "c.relpages  AS relpages "
      << "FROM pg_class c "
      << "JOIN pg_namespace n ON n.oid = c.relnamespace "
      << "WHERE n.nspname = " << quoteSqlLiteral(schema) << " "
      << "AND c.relkind IN ('r', 'p', 'm') "
      << "AND c.relname IN " << inList(tables) << " "
      << "ORDER BY c.relname";
    return s.str();
}

std::string PostgresStatisticsProvider::columnStatisticsQuery(
    const std::string& schema, const std::vector<std::string>& tables) {
    // pg_stats is a view over pg_statistic that exposes only rows the caller may
    // see, which is the right thing to read: it respects row-level security and
    // column privileges instead of bypassing them.
    //
    // histogram_bounds is anyarray; casting it to text is what lets us read the
    // endpoints without needing the column's own type.
    std::ostringstream s;
    s << "SELECT tablename AS table_name, "
      << "attname AS column_name, "
      << "n_distinct AS n_distinct, "
      << "null_frac  AS null_frac, "
      << "histogram_bounds::text AS histogram_bounds, "
      << "most_common_vals::text AS most_common_vals, "
      // The MCV list is only usable for bounds when it is COMPLETE, and the only way
      // to know that is to compare its length with n_distinct.
      << "array_length(most_common_vals, 1) AS mcv_count, "
      << "correlation AS correlation "
      << "FROM pg_stats "
      << "WHERE schemaname = " << quoteSqlLiteral(schema) << " "
      << "AND tablename IN " << inList(tables) << " "
      << "ORDER BY tablename, attname";
    return s.str();
}

// ------------------------------------------------------------------ import ---

DatabaseStatistics PostgresStatisticsProvider::import(const std::vector<std::string>& tables,
                                                      StatisticsImportReport* report) {
    DatabaseStatistics out;
    StatisticsImportReport local;

    if (!adapter_) {
        local.connectionFailed = true;
        local.failureMessage   = "No database adapter was supplied.";
        local.anyFallback      = true;
        if (report) *report = local;
        return out;
    }

    // --- pg_class: row and page counts -------------------------------------
    std::map<std::string, StatisticsImportReport::TableReport> reports;
    for (const std::string& t : tables) {
        StatisticsImportReport::TableReport r;
        r.table = t;
        reports[t] = r;
    }

    DbOutcome<QueryResult> tableRows =
        adapter_->executeInternal(tableStatisticsQuery(schema_, tables));
    if (!tableRows.ok()) {
        local.connectionFailed =
            (tableRows.error.status == DatabaseStatus::ConnectionFailed);
        local.failureMessage = tableRows.error.message;
        local.anyFallback    = true;
        for (auto& [name, r] : reports) local.tables.push_back(r);
        if (report) *report = local;
        // Deliberately returns an EMPTY statistics set rather than a partial one.
        // Milestone 6's estimator handles no-statistics correctly and marks every
        // estimate as defaulted, which is the honest outcome; inventing figures here
        // would present a fallback as real data.
        return out;
    }

    for (size_t row = 0; row < tableRows->rows.size(); ++row) {
        const std::string name = cell(*tableRows, row, "table_name");
        if (name.empty()) continue;

        TableStatistics t;
        auto&           r = reports[name];
        r.table           = name;
        r.foundInCatalog  = true;

        const std::optional<double> reltuples = numberCell(*tableRows, row, "reltuples");
        if (reltuples.has_value() && *reltuples >= 0.0) {
            t.rowCount     = *reltuples;
            r.rowCountOrigin = StatisticOrigin::PostgresCatalog;
        } else {
            // -1 means "never analyzed". Leaving rowCount absent is what triggers
            // Milestone 6's documented default AND marks the estimate as defaulted.
            r.neverAnalyzed  = reltuples.has_value() && *reltuples < 0.0;
            r.rowCountOrigin = StatisticOrigin::Fallback;
            local.anyFallback = true;
        }

        const std::optional<double> relpages = numberCell(*tableRows, row, "relpages");
        if (relpages.has_value() && *relpages > 0.0) {
            t.pageCount       = *relpages;
            r.pageCountOrigin = StatisticOrigin::PostgresCatalog;
        } else {
            r.pageCountOrigin = StatisticOrigin::Fallback;
            local.anyFallback = true;
        }

        out.tables[name] = std::move(t);
    }

    for (const std::string& t : tables) {
        if (!reports[t].foundInCatalog) {
            reports[t].table = t;
            local.anyFallback = true;
        }
    }

    // --- pg_stats: column statistics ---------------------------------------
    DbOutcome<QueryResult> columnRows =
        adapter_->executeInternal(columnStatisticsQuery(schema_, tables));
    if (columnRows.ok()) {
        for (size_t row = 0; row < columnRows->rows.size(); ++row) {
            const std::string table  = cell(*columnRows, row, "table_name");
            const std::string column = cell(*columnRows, row, "column_name");
            if (table.empty() || column.empty()) continue;

            auto tableIt = out.tables.find(table);
            if (tableIt == out.tables.end()) {
                // pg_stats has a row for a table pg_class did not return. Should not
                // happen, but creating the table entry is cheaper than dropping the
                // statistic.
                tableIt = out.tables.emplace(table, TableStatistics{}).first;
            }

            ColumnStatistics c;
            bool             gotSomething = false;

            if (const std::optional<double> nd = numberCell(*columnRows, row, "n_distinct")) {
                // The signed convention. See the header.
                if (const std::optional<double> ndv =
                        resolveDistinctValues(*nd, tableIt->second.rowCount)) {
                    c.distinctValues = *ndv;
                    gotSomething     = true;
                }
            }

            if (const std::optional<double> nf = numberCell(*columnRows, row, "null_frac")) {
                if (*nf >= 0.0 && *nf <= 1.0) {
                    c.nullFraction = *nf;
                    gotSomething   = true;
                }
            }

            // Bounds: prefer the histogram; fall back to a COMPLETE MCV list.
            //
            // PostgreSQL omits the histogram entirely for a column whose distinct
            // values all fit in the MCV list — which is every low-cardinality column,
            // and so most columns a range predicate is written against. Without this
            // second source, `users.age` (70 distinct values, no histogram) would have
            // no range at all and every `age > n` estimate would fall back to the
            // default 1/3.
            bool boundsFound = false;
            const std::string hist = cell(*columnRows, row, "histogram_bounds");
            if (!hist.empty()) {
                if (const std::optional<Bounds> b = parseHistogramBounds(hist)) {
                    c.minimumValue = b->minimum;
                    c.maximumValue = b->maximum;
                    gotSomething   = true;
                    boundsFound    = true;
                }
            }
            if (!boundsFound) {
                const std::string mcv      = cell(*columnRows, row, "most_common_vals");
                const auto        mcvCount = numberCell(*columnRows, row, "mcv_count");
                const auto        nDistinct = numberCell(*columnRows, row, "n_distinct");
                // Complete only when the list holds at least as many entries as there
                // are distinct values. A negative n_distinct means "a fraction of the
                // rows", i.e. high cardinality, so the list cannot be complete.
                const bool complete = !mcv.empty() && mcvCount.has_value() &&
                                      nDistinct.has_value() && *nDistinct > 0.0 &&
                                      *mcvCount >= *nDistinct;
                if (complete) {
                    if (const std::optional<Bounds> b = parseUnorderedBounds(mcv)) {
                        c.minimumValue = b->minimum;
                        c.maximumValue = b->maximum;
                        gotSomething   = true;
                    }
                }
            }

            auto& r = reports[table];
            if (r.table.empty()) r.table = table;
            if (gotSomething) {
                tableIt->second.columns[column] = c;
                r.columnsWithStatistics.push_back(column);
            } else {
                r.columnsWithoutStatistics.push_back(column);
                local.anyFallback = true;
            }
        }
    } else {
        local.anyFallback = true;
        if (local.failureMessage.empty()) local.failureMessage = columnRows.error.message;
    }

    // Tables with no column statistics at all get noted, because that is the
    // never-ANALYZEd case and a user should be told rather than left wondering why
    // every estimate is marked defaulted.
    for (const std::string& t : tables) {
        auto& r = reports[t];
        if (r.columnsWithStatistics.empty()) local.anyFallback = true;
    }

    for (const std::string& t : tables) local.tables.push_back(reports[t]);
    if (report) *report = local;
    return out;
}

std::shared_ptr<InMemoryStatisticsCatalog> PostgresStatisticsProvider::importCatalog(
    const std::vector<std::string>& tables, StatisticsImportReport* report) {
    StatisticsImportReport local;
    DatabaseStatistics     stats = import(tables, &local);
    if (report) *report = local;

    // The label is how `--stats` tells the user where the numbers came from, so it
    // must say when anything fell back. Presenting a partially-defaulted set as
    // "PostgreSQL statistics" is exactly what the spec forbids.
    std::string label = "PostgreSQL " + schema_;
    if (local.connectionFailed) {
        label = "no statistics (PostgreSQL unreachable; using documented defaults)";
    } else if (local.anyFallback) {
        label += " (incomplete; some estimates use documented defaults)";
    }
    return std::make_shared<InMemoryStatisticsCatalog>(std::move(stats), label);
}

// ------------------------------------------------------------------ report ---

std::string StatisticsImportReport::render() const {
    std::ostringstream s;
    if (connectionFailed) {
        s << "Statistics import FAILED: " << failureMessage << "\n"
          << "Every estimate will use Milestone 6's documented defaults and be marked "
             "as defaulted.\n";
        return s.str();
    }

    s << "Statistics import:\n";
    for (const auto& t : tables) {
        s << "  " << t.table << ": ";
        if (!t.foundInCatalog) {
            s << "not found in pg_class — no statistics, defaults apply\n";
            continue;
        }
        s << "rows=" << toString(t.rowCountOrigin) << ", pages=" << toString(t.pageCountOrigin);
        if (t.neverAnalyzed) {
            s << "  (reltuples = -1: this table has never been ANALYZEd)";
        }
        s << "\n";
        s << "      columns with statistics:    " << t.columnsWithStatistics.size();
        if (!t.columnsWithStatistics.empty()) {
            s << "  [";
            for (size_t i = 0; i < t.columnsWithStatistics.size(); ++i) {
                if (i) s << ", ";
                s << t.columnsWithStatistics[i];
            }
            s << "]";
        }
        s << "\n";
        if (!t.columnsWithoutStatistics.empty()) {
            s << "      columns WITHOUT statistics: " << t.columnsWithoutStatistics.size()
              << "  [";
            for (size_t i = 0; i < t.columnsWithoutStatistics.size(); ++i) {
                if (i) s << ", ";
                s << t.columnsWithoutStatistics[i];
            }
            s << "]\n";
        }
    }
    if (anyFallback) {
        s << "\nSome statistics were unavailable. Those estimates use the documented "
             "defaults\nfrom Milestone 6 and are marked as defaulted — they are NOT "
             "PostgreSQL-derived.\nRun ANALYZE on the database to improve them.\n";
    } else {
        s << "\nEvery statistic came from PostgreSQL's catalog.\n";
    }
    return s.str();
}

}  // namespace qpe
