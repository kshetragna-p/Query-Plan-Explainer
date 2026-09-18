#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "types.hpp"

namespace qpe {

/// Identifies one entry in the FROM/JOIN list.
///
/// One per *table reference*, not per table. `orders o1 JOIN orders o2` yields
/// R0 and R1 even though both name the same table — which is exactly why
/// self-joins work (Architecture Decision 5 / Milestone 3 test list).
using RelationId = uint32_t;

/// Bitset over RelationIds: relation i occupies bit i.
///
/// Architecture Decision 5. Milestone 4 uses this to answer
/// "can this predicate be pushed below this join?" in one expression:
///     (predicateRelations & ~subtreeRelations) == 0
/// We compute and cache it here so the optimizer never has to.
using RelationSet = uint64_t;

/// Maximum relations per query — the width of RelationSet.
inline constexpr uint32_t kMaxRelations = 64;

inline RelationSet relationSetOf(RelationId id) {
    return (id < kMaxRelations) ? (RelationSet{1} << id) : RelationSet{0};
}
inline bool relationSetContains(RelationSet set, RelationId id) {
    return (set & relationSetOf(id)) != 0;
}
/// True when `subset` ⊆ `superset`. The pushdown-validity primitive.
inline bool relationSetSubsetOf(RelationSet subset, RelationSet superset) {
    return (subset & ~superset) == 0;
}
std::string relationSetToString(RelationSet set);

// ---------------------------------------------------------------------------

/// A column as the catalog knows it: the definition on a base table.
struct CatalogColumn {
    std::string name;
    DataType    type     = DataType::Unknown;
    bool        nullable = true;
};

/// A base table's definition.
struct TableDefinition {
    std::string                name;
    std::vector<CatalogColumn> columns;

    /// Index of `columnName`, or nullopt. Case-sensitive: we preserve the
    /// spelling the user wrote (case-folding is a policy decision we have
    /// deliberately not made, and SQL engines disagree about it).
    std::optional<uint32_t> indexOf(const std::string& columnName) const;
};

/// A column in a *plan node's output*, as opposed to a catalog definition.
///
/// This is the distinction that matters: `CatalogColumn` says "table `users`
/// has a column `name` of type TEXT". `SchemaColumn` says "this operator emits
/// a column that came from relation R0, is called `name`, is displayed as
/// `u.name`, and has type TEXT".
///
/// Carrying `relation` and `columnIndex` (not just a string) is what makes
/// Milestone 4's projection pruning able to ask "is this exact column still
/// needed?" without string matching — which breaks on self-joins where both
/// sides have identically-named columns.
struct SchemaColumn {
    RelationId  relation     = 0;
    uint32_t    columnIndex  = 0;         ///< index within that relation's table
    std::string name;                     ///< column name as defined
    std::string qualifier;                ///< alias or table name, for display
    DataType    type         = DataType::Unknown;
    bool        nullable     = true;
    /// Set when the column is a computed expression (e.g. `age + 1`,
    /// `COUNT(*)`) rather than a direct base-table column. Such a column has
    /// no meaningful relation/columnIndex.
    bool        derived      = false;
    /// Output name if the user wrote `AS something`.
    std::optional<std::string> outputAlias;

    /// How this column is displayed: the alias if given, else `qualifier.name`,
    /// else `name`.
    std::string displayName() const;
};

/// The ordered list of columns an operator emits.
///
/// Order matters — it is the column order of the result — so this is a vector,
/// not a set.
class Schema {
public:
    Schema() = default;
    explicit Schema(std::vector<SchemaColumn> columns) : columns_(std::move(columns)) {}

    const std::vector<SchemaColumn>& columns() const { return columns_; }
    size_t size() const { return columns_.size(); }
    bool   empty() const { return columns_.empty(); }
    const SchemaColumn& operator[](size_t i) const { return columns_[i]; }

    void add(SchemaColumn c) { columns_.push_back(std::move(c)); }

    /// Concatenate two schemas, as a join's output does.
    static Schema concat(const Schema& left, const Schema& right);

    /// Comma-separated display names, for plan labels and tests.
    std::string toString() const;

private:
    std::vector<SchemaColumn> columns_;
};

/// The set of tables a query may reference.
///
/// Architecture Decision 1: the engine is pure — the catalog is *given* to it,
/// never fetched. In Milestone 7 this will be populated from JSON supplied by
/// the caller; for now callers build it directly.
class Catalog {
public:
    void addTable(TableDefinition table);

    /// nullptr when the table is unknown.
    const TableDefinition* findTable(const std::string& name) const;

    /// A small fixture matching the architecture document's worked example,
    /// so tests and the CLI share one definition of `users` and `orders`.
    static Catalog sampleCatalog();

private:
    std::vector<TableDefinition> tables_;
    std::unordered_map<std::string, size_t> byName_;
};

}  // namespace qpe
