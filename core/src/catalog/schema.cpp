#include "schema.hpp"

#include <sstream>
#include <utility>

namespace qpe {

std::string relationSetToString(RelationSet set) {
    std::ostringstream s;
    s << "{";
    bool first = true;
    for (uint32_t i = 0; i < kMaxRelations; ++i) {
        if (relationSetContains(set, i)) {
            if (!first) s << ",";
            s << "R" << i;
            first = false;
        }
    }
    s << "}";
    return s.str();
}

std::optional<uint32_t> TableDefinition::indexOf(const std::string& columnName) const {
    for (size_t i = 0; i < columns.size(); ++i) {
        if (columns[i].name == columnName) return static_cast<uint32_t>(i);
    }
    return std::nullopt;
}

std::string SchemaColumn::displayName() const {
    if (outputAlias.has_value()) return *outputAlias;
    if (!qualifier.empty()) return qualifier + "." + name;
    return name;
}

Schema Schema::concat(const Schema& left, const Schema& right) {
    std::vector<SchemaColumn> out;
    out.reserve(left.size() + right.size());
    for (const auto& c : left.columns())  out.push_back(c);
    for (const auto& c : right.columns()) out.push_back(c);
    return Schema(std::move(out));
}

std::string Schema::toString() const {
    std::ostringstream s;
    for (size_t i = 0; i < columns_.size(); ++i) {
        if (i) s << ", ";
        s << columns_[i].displayName();
    }
    return s.str();
}

void Catalog::addTable(TableDefinition table) {
    const std::string name = table.name;
    tables_.push_back(std::move(table));
    byName_[name] = tables_.size() - 1;
}

const TableDefinition* Catalog::findTable(const std::string& name) const {
    auto it = byName_.find(name);
    return (it == byName_.end()) ? nullptr : &tables_[it->second];
}

Catalog Catalog::sampleCatalog() {
    Catalog c;
    // These match the architecture document's Section 4 worked example, so the
    // CLI demo and the document tell the same story.
    c.addTable(TableDefinition{
        "users",
        {
            {"id",         DataType::Integer, false},
            {"name",       DataType::String,  false},
            {"email",      DataType::String,  true},
            {"age",        DataType::Integer, true},
            {"city",       DataType::String,  true},
            {"active",     DataType::Boolean, false},
            {"created_at", DataType::String,  true},
        }});
    // `product_id` is appended rather than inserted so every existing column
    // keeps its index: plans and tests identify columns by (relation, index).
    c.addTable(TableDefinition{
        "orders",
        {
            {"id",         DataType::Integer, false},
            {"user_id",    DataType::Integer, false},
            {"amount",     DataType::Float,   false},
            {"status",     DataType::String,  true},
            {"created_at", DataType::String,  true},
            {"product_id", DataType::Integer, false},
        }});
    // Added in Milestone 5 so three- and four-relation join graphs can be built
    // from the fixture (users -> orders -> products is a chain; adding accounts
    // makes a four-relation graph).
    c.addTable(TableDefinition{
        "products",
        {
            {"id",    DataType::Integer, false},
            {"name",  DataType::String,  false},
            {"price", DataType::Float,   false},
            // Appended in Milestone 7, to match db/schema.sql. APPENDED rather than
            // inserted, so every existing column index stays valid — several hundred
            // tests refer to columns by index.
            {"category", DataType::String, false},
        }});
    // Added in Milestone 7 so this fixture covers the same tables as db/schema.sql.
    //
    // Why it matters: the offline `qpe` tool binds against this catalog, while `qpe-pg`
    // reads the real schema from information_schema. Where the two disagree, a query
    // plans in one tool and fails to bind in the other — which is confusing for a
    // developer and makes the worked example awkward to demonstrate. They now agree on
    // every table the SQL schema defines.
    //
    // `accounts` below has no counterpart in db/schema.sql: it predates it and exists for
    // the ambiguity tests, so it is kept rather than removed.
    c.addTable(TableDefinition{
        "order_items",
        {
            {"order_id",   DataType::Integer, false},
            {"product_id", DataType::Integer, false},
            {"quantity",   DataType::Integer, false},
            {"unit_price", DataType::Float,   false},
        }});
    // A table sharing the column name `id` with the others, so ambiguity tests
    // have something realistic to work with.
    c.addTable(TableDefinition{
        "accounts",
        {
            {"id",      DataType::Integer, false},
            {"name",    DataType::String,  false},
            {"balance", DataType::Float,   false},
        }});
    return c;
}

}  // namespace qpe
