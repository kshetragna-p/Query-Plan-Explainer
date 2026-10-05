#pragma once
#include <string>
#include <vector>

#include "../catalog/schema.hpp"
#include "database.hpp"

namespace qpe {

/// Reads the real table and column definitions out of PostgreSQL.
///
/// ### Why this exists, and the bug it fixes
///
/// Up to Milestone 6 the engine bound every query against `Catalog::sampleCatalog()` — a
/// hardcoded fixture. That was fine while nothing else had an opinion about the schema.
/// Milestone 7 introduced a real database, and the two promptly disagreed: the fixture
/// gives `orders` a `product_id` column, while the SQL schema models the
/// orders-to-products relationship properly through `order_items`. So
///
///     SELECT ... FROM users u JOIN orders o ON u.id = o.user_id
///                             JOIN products p ON p.id = o.product_id
///
/// bound successfully in our engine and was then rejected by PostgreSQL with "column
/// o.product_id does not exist". A comparison between the two planners is only meaningful
/// for queries both accept, and a hardcoded catalog makes that set impossible to know.
///
/// Reading the schema from `information_schema` removes the question. Our binder and
/// PostgreSQL's parser then agree by construction, for any schema, including one the
/// developer changed five minutes ago.
///
/// ### What it does not do
///
/// It does not replace `Catalog::sampleCatalog()`. That fixture is what several hundred
/// unit tests bind against, and it must stay stable and offline — a test suite that
/// needed a database to check the parser would be a worse test suite. The fixture is for
/// analysis without a database; this is for comparison against one.
class PostgresCatalogProvider {
public:
    explicit PostgresCatalogProvider(DatabaseAdapterPtr adapter, std::string schema = "public")
        : adapter_(std::move(adapter)), schema_(std::move(schema)) {}

    struct Result {
        Catalog       catalog;
        bool          ok = false;
        std::string   error;
        /// Tables found, in the order they were read.
        std::vector<std::string> tables;
        /// Columns whose PostgreSQL type has no counterpart in our four-type model. They
        /// are included as `Unknown` rather than dropped — a query that merely selects
        /// such a column should still plan, and only arithmetic on it is refused.
        std::vector<std::string> unmappedColumns;
    };

    /// Read every ordinary table in the schema.
    Result read();

    /// Map a PostgreSQL type name onto our closed four-type model.
    ///
    /// Deliberately a small, explicit table. PostgreSQL has dozens of types and our model
    /// has four, so most of the mapping is "this behaves like a number for costing
    /// purposes". An unrecognised type becomes `Unknown`, which the binder permits in a
    /// projection and refuses in arithmetic — the conservative choice.
    static DataType mapPostgresType(const std::string& typeName);

    /// The query it runs. Exposed so tests can register a canned response for exactly
    /// this, and so a reader can see there is no interpolation of user input in it.
    static std::string columnsQuery(const std::string& schema);

private:
    DatabaseAdapterPtr adapter_;
    std::string        schema_;
};

}  // namespace qpe
