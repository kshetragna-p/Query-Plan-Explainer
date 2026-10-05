#include "postgres_catalog.hpp"

#include <algorithm>
#include <cctype>
#include <sstream>

#include "postgres_statistics.hpp"   // quoteSqlLiteral

namespace qpe {

DataType PostgresCatalogProvider::mapPostgresType(const std::string& typeName) {
    // Lowercase for comparison; information_schema already reports lowercase, but a
    // caller passing `pg_type.typname` or a hand-written string should not be surprised.
    std::string t = typeName;
    std::transform(t.begin(), t.end(), t.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    // Integers.
    if (t == "smallint" || t == "integer" || t == "bigint" || t == "int2" || t == "int4" ||
        t == "int8" || t == "serial" || t == "bigserial" || t == "oid") {
        return DataType::Integer;
    }

    // Anything with a fractional part. `numeric` lands here rather than in Integer even
    // when its scale is zero: the cost model only cares that it is a number, and
    // treating a money column as an integer would be a lie about its domain.
    if (t == "real" || t == "double precision" || t == "numeric" || t == "decimal" ||
        t == "float4" || t == "float8" || t == "money") {
        return DataType::Float;
    }

    if (t == "boolean" || t == "bool") return DataType::Boolean;

    if (t == "text" || t == "character varying" || t == "varchar" || t == "character" ||
        t == "char" || t == "bpchar" || t == "name" || t == "uuid" || t == "citext") {
        return DataType::String;
    }

    // Dates and timestamps are deliberately NOT mapped to Integer or String.
    //
    // They are ordered, so a range predicate on one is meaningful — but our selectivity
    // model would need to place a date literal on a numeric axis to estimate it, and the
    // statistics loader already refuses non-numeric histogram bounds for exactly that
    // reason. Calling them String is the honest description of what this engine can do
    // with them: compare for equality, and nothing more. The sample catalog has always
    // modelled `created_at` as a string for the same reason.
    if (t.rfind("timestamp", 0) == 0 || t == "date" || t.rfind("time", 0) == 0 ||
        t == "interval") {
        return DataType::String;
    }

    // Arrays, JSON, ranges, geometry, enums, composites. Unknown rather than a guess: the
    // binder allows an Unknown column in a projection and refuses it in arithmetic, which
    // is the conservative behaviour.
    return DataType::Unknown;
}

std::string PostgresCatalogProvider::columnsQuery(const std::string& schema) {
    // information_schema rather than pg_attribute: it is the standard view, it already
    // excludes dropped columns and system columns, and it respects the caller's
    // privileges — a table the connecting role cannot see should not appear in the
    // catalog our binder uses, or the engine would plan queries the database will refuse.
    //
    // `table_type = 'BASE TABLE'` excludes views and foreign tables, which our engine has
    // no way to reason about.
    std::ostringstream s;
    s << "SELECT c.table_name, c.column_name, c.data_type, c.is_nullable, "
      << "       c.ordinal_position "
      << "FROM information_schema.columns c "
      << "JOIN information_schema.tables t "
      << "  ON t.table_schema = c.table_schema AND t.table_name = c.table_name "
      << "WHERE c.table_schema = " << quoteSqlLiteral(schema) << " "
      << "AND t.table_type = 'BASE TABLE' "
      // Column ORDER matters: our SchemaColumn carries a columnIndex, and `SELECT *`
      // expands in this order. Sorting by ordinal_position is what makes our expansion
      // match PostgreSQL's.
      << "ORDER BY c.table_name, c.ordinal_position";
    return s.str();
}

PostgresCatalogProvider::Result PostgresCatalogProvider::read() {
    Result out;

    if (!adapter_) {
        out.error = "No database adapter was supplied.";
        return out;
    }

    DbOutcome<QueryResult> rows = adapter_->executeInternal(columnsQuery(schema_));
    if (!rows.ok()) {
        out.error = rows.error.message;
        if (!rows.error.databaseMessage.empty()) {
            out.error += " (" + rows.error.databaseMessage + ")";
        }
        return out;
    }

    const auto tableIdx    = rows->columnIndex("table_name");
    const auto columnIdx   = rows->columnIndex("column_name");
    const auto typeIdx     = rows->columnIndex("data_type");
    const auto nullableIdx = rows->columnIndex("is_nullable");
    if (!tableIdx || !columnIdx || !typeIdx) {
        out.error = "information_schema.columns did not return the expected columns.";
        return out;
    }

    // Accumulate per table, in the order the rows arrive — which the query has already
    // sorted by (table_name, ordinal_position).
    std::string       currentTable;
    TableDefinition   current;

    auto flush = [&]() {
        if (currentTable.empty()) return;
        out.catalog.addTable(current);
        out.tables.push_back(currentTable);
        current = TableDefinition{};
    };

    for (const auto& row : rows->rows) {
        const std::string table = (*tableIdx < row.size() && !row[*tableIdx].isNull)
                                      ? row[*tableIdx].text
                                      : std::string();
        if (table.empty()) continue;

        if (table != currentTable) {
            flush();
            currentTable = table;
            current.name = table;
        }

        CatalogColumn column;
        column.name = (*columnIdx < row.size() && !row[*columnIdx].isNull)
                          ? row[*columnIdx].text
                          : std::string();
        if (column.name.empty()) continue;

        const std::string typeName =
            (*typeIdx < row.size() && !row[*typeIdx].isNull) ? row[*typeIdx].text : std::string();
        column.type = mapPostgresType(typeName);
        if (column.type == DataType::Unknown) {
            out.unmappedColumns.push_back(table + "." + column.name + " (" + typeName + ")");
        }

        // information_schema spells this 'YES' / 'NO'.
        column.nullable = true;
        if (nullableIdx && *nullableIdx < row.size() && !row[*nullableIdx].isNull) {
            column.nullable = (row[*nullableIdx].text != "NO");
        }

        current.columns.push_back(std::move(column));
    }
    flush();

    if (out.tables.empty()) {
        out.error = "No base tables found in schema '" + schema_ +
                    "'. Has the schema been loaded?";
        return out;
    }

    out.ok = true;
    return out;
}

}  // namespace qpe
