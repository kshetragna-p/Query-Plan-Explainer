#include "statistics.hpp"

#include <iomanip>
#include <sstream>

namespace qpe {

const ColumnStatistics* StatisticsCatalog::columnStatistics(const std::string& table,
                                                            const std::string& column) const {
    const TableStatistics* t = tableStatistics(table);
    return t ? t->column(column) : nullptr;
}

std::optional<double> StatisticsCatalog::rowCount(const std::string& table) const {
    const TableStatistics* t = tableStatistics(table);
    return t ? t->rowCount : std::nullopt;
}

std::optional<double> StatisticsCatalog::distinctValues(const std::string& table,
                                                        const std::string& column) const {
    const ColumnStatistics* c = columnStatistics(table, column);
    return c ? c->distinctValues : std::nullopt;
}

// ------------------------------------------------------------- the fixture ---

InMemoryStatisticsCatalog InMemoryStatisticsCatalog::sampleStatistics() {
    DatabaseStatistics db;

    auto col = [](std::optional<double> ndv, std::optional<double> nullFrac = std::nullopt,
                  std::optional<double> lo = std::nullopt,
                  std::optional<double> hi = std::nullopt) {
        ColumnStatistics c;
        c.distinctValues = ndv;
        c.nullFraction   = nullFrac;
        c.minimumValue   = lo;
        c.maximumValue   = hi;
        return c;
    };

    // users: a medium-sized dimension table.
    {
        TableStatistics t;
        t.rowCount  = 100000.0;
        t.pageCount = 1000.0;
        t.columns["id"]         = col(100000.0, 0.0, 1.0, 100000.0);
        t.columns["name"]       = col(85000.0, 0.0);
        t.columns["email"]      = col(100000.0, 0.02);
        t.columns["age"]        = col(73.0, 0.01, 18.0, 90.0);
        t.columns["city"]       = col(500.0, 0.05);
        t.columns["active"]     = col(2.0, 0.0);
        t.columns["created_at"] = col(3650.0, 0.0);
        db.tables["users"] = std::move(t);
    }

    // orders: the large fact table. Ten rows per user on average.
    {
        TableStatistics t;
        t.rowCount  = 1000000.0;
        t.pageCount = 12500.0;
        t.columns["id"]         = col(1000000.0, 0.0, 1.0, 1000000.0);
        t.columns["user_id"]    = col(80000.0, 0.0, 1.0, 100000.0);
        t.columns["amount"]     = col(50000.0, 0.0, 1.0, 5000.0);
        t.columns["status"]     = col(4.0, 0.0);
        t.columns["created_at"] = col(1460.0, 0.0);
        t.columns["product_id"] = col(2000.0, 0.03, 1.0, 2000.0);
        db.tables["orders"] = std::move(t);
    }

    // products: a small dimension table — small enough that a nested loop join
    // against it can win, which is the point of including it.
    {
        TableStatistics t;
        t.rowCount  = 2000.0;
        t.pageCount = 25.0;
        t.columns["id"]    = col(2000.0, 0.0, 1.0, 2000.0);
        t.columns["name"]  = col(2000.0, 0.0);
        t.columns["price"] = col(900.0, 0.0, 1.0, 2000.0);
        db.tables["products"] = std::move(t);
    }

    // accounts: deliberately has NO column statistics at all, only a row count.
    // That makes every query over it exercise the partially-defaulted path, so
    // the "missing statistics" behaviour is covered by ordinary use and not only
    // by tests that go looking for it.
    {
        TableStatistics t;
        t.rowCount = 50000.0;
        db.tables["accounts"] = std::move(t);
    }

    return InMemoryStatisticsCatalog(std::move(db), "sample statistics");
}

// ------------------------------------------------------------------ render ---

namespace {

std::string num(std::optional<double> v) {
    if (!v.has_value()) return "-";
    std::ostringstream s;
    if (*v == static_cast<double>(static_cast<long long>(*v)) && std::abs(*v) < 1e15) {
        s << static_cast<long long>(*v);
    } else {
        s << std::setprecision(6) << *v;
    }
    return s.str();
}

}  // namespace

std::string renderStatistics(const StatisticsCatalog& stats,
                             const std::vector<std::string>& tables) {
    std::ostringstream out;
    out << "Statistics source: " << stats.name() << "\n";
    for (const std::string& name : tables) {
        const TableStatistics* t = stats.tableStatistics(name);
        out << "\n" << name << ":\n";
        if (!t) {
            out << "  (no statistics)\n";
            continue;
        }
        out << "  rowCount  = " << num(t->rowCount) << "\n";
        out << "  pageCount = " << num(t->pageCount) << "\n";
        if (t->columns.empty()) {
            out << "  (no column statistics)\n";
            continue;
        }
        out << "  " << std::left << std::setw(14) << "column" << std::setw(12) << "NDV"
            << std::setw(12) << "nullFrac" << std::setw(12) << "min" << std::setw(12) << "max"
            << "\n";
        for (const auto& [colName, c] : t->columns) {
            out << "  " << std::left << std::setw(14) << colName << std::setw(12)
                << num(c.distinctValues) << std::setw(12) << num(c.nullFraction)
                << std::setw(12) << num(c.minimumValue) << std::setw(12)
                << num(c.maximumValue) << "\n";
        }
    }
    return out.str();
}

}  // namespace qpe
