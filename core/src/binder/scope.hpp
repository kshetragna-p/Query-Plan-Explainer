#pragma once
#include <string>
#include <vector>

#include "../catalog/schema.hpp"

namespace qpe {

/// One bound table reference: a FROM or JOIN entry.
struct BoundRelation {
    RelationId             id = 0;
    std::string            tableName;   ///< as defined in the catalog
    std::string            alias;       ///< alias if written, else tableName
    const TableDefinition* definition = nullptr;

    /// True when the user wrote an explicit alias.
    bool hasExplicitAlias = false;
};

/// Name resolution environment for one query block.
///
/// Holds the relations visible to expressions in this query and answers
/// "what does `u.name` / `name` refer to?".
///
/// Resolution rules implemented here:
///   - A *qualified* reference `q.c` matches the relation whose alias is `q`.
///     When an explicit alias exists, the underlying table name is NOT also
///     usable — `SELECT users.name FROM users u` is an error, matching
///     PostgreSQL. Allowing both would make `orders o1 JOIN orders o2` let
///     `orders.id` mean either relation, which is exactly the ambiguity an
///     alias exists to remove.
///   - An *unqualified* reference `c` matches across all visible relations;
///     zero matches is "unknown column", two or more is "ambiguous column".
class Scope {
public:
    /// Result of a lookup. Exactly one of the three states holds.
    enum class Status { Resolved, NotFound, Ambiguous };

    struct Resolution {
        Status      status = Status::NotFound;
        RelationId  relation = 0;
        uint32_t    columnIndex = 0;
        DataType    type = DataType::Unknown;
        bool        nullable = true;
        std::string columnName;
        std::string qualifier;
        /// For an ambiguous match: the qualifiers it could have meant, so the
        /// error can say "did you mean u.id or o.id?".
        std::vector<std::string> candidates;
    };

    /// Register a relation. Returns false if the alias is already taken, which
    /// is a duplicate-alias error (`FROM users u JOIN orders u`).
    bool addRelation(BoundRelation relation);

    Resolution resolveQualified(const std::string& qualifier,
                                const std::string& column) const;
    Resolution resolveUnqualified(const std::string& column) const;

    /// True if any relation uses this alias.
    bool hasQualifier(const std::string& qualifier) const;

    const std::vector<BoundRelation>& relations() const { return relations_; }

    /// Every column of every relation, in FROM order — what `SELECT *` expands to.
    std::vector<SchemaColumn> allColumns() const;

private:
    std::vector<BoundRelation> relations_;
};

}  // namespace qpe
