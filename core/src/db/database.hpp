#pragma once
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace qpe {

/// How a database operation went.
///
/// Three outcomes, not two. "The query was rejected" and "the database is
/// unreachable" call for completely different responses — retry, versus fix the
/// SQL — and collapsing them into one boolean is how a UI ends up telling someone
/// their SQL is wrong when the server is simply down.
enum class DatabaseStatus {
    Ok,
    /// The server was reached and refused the statement: a syntax error, an unknown
    /// column, a permissions problem.
    QueryFailed,
    /// The server could not be reached, or the connection dropped.
    ConnectionFailed,
    /// Our own safety layer refused to send it. Never reached the server at all.
    RejectedByPolicy,
    /// Something went wrong inside the adapter itself.
    InternalError,
};

const char* toString(DatabaseStatus s);

/// A structured error.
///
/// `message` is ours; `databaseMessage` is whatever the server said, kept separate
/// so a caller can choose to show one, both or neither. Raw server text can leak
/// schema details and internal paths, so the boundary that decides what a user
/// sees needs the two apart rather than concatenated.
struct DatabaseError {
    DatabaseStatus status = DatabaseStatus::Ok;
    /// Our description, safe to display.
    std::string message;
    /// The server's own message, when there was one. May be empty.
    std::string databaseMessage;
    /// SQLSTATE, when the driver supplied one (e.g. "42601" for a syntax error).
    std::string sqlState;
    /// What the caller might do about it.
    std::string hint;

    bool ok() const { return status == DatabaseStatus::Ok; }
};

/// One value in a result row. Null is distinct from an empty string — the whole
/// reason this is not just `std::string`.
struct Value {
    bool        isNull = true;
    std::string text;

    static Value null() { return {}; }
    static Value of(std::string s) { return Value{false, std::move(s)}; }
};

/// A column in a result set, as the server described it.
struct ResultColumn {
    std::string name;
    /// The server's type name where the adapter can resolve it, else empty. We do
    /// not map it onto our own `DataType`: this is *result* metadata, not catalog
    /// metadata, and conflating the two would let a query result silently redefine
    /// what the planner believes about a column.
    std::string typeName;
};

/// A structured result set.
class QueryResult {
public:
    std::vector<ResultColumn>       columns;
    std::vector<std::vector<Value>> rows;
    /// Rows affected as the server reported it, for statements that report it.
    std::optional<int64_t>          affectedRows;
    /// Wall-clock time the adapter measured around the call, in milliseconds. This
    /// is *our* measurement of the round trip, not the server's execution time —
    /// `EXPLAIN ANALYZE` supplies that separately, and the two must not be confused.
    std::optional<double>           roundTripMs;

    size_t rowCount() const { return rows.size(); }
    size_t columnCount() const { return columns.size(); }

    /// Index of a column by name, or nullopt.
    std::optional<size_t> columnIndex(const std::string& name) const;

    /// Single-value accessor for the many one-row-one-column queries statistics
    /// import makes. nullopt when absent or NULL.
    std::optional<std::string> scalar() const;

    /// Render as a text table, for the CLI and for test diagnostics.
    std::string toTable(size_t maxRows = 20) const;
};

/// Either a result or an error.
template <typename T>
struct DbOutcome {
    DatabaseError    error;
    std::optional<T> value;

    bool ok() const { return error.ok() && value.has_value(); }
    const T& operator*() const { return *value; }
    T&       operator*() { return *value; }
    const T* operator->() const { return &*value; }
    T*       operator->() { return &*value; }

    static DbOutcome success(T v) {
        DbOutcome o;
        o.value = std::move(v);
        return o;
    }
    static DbOutcome failure(DatabaseError e) {
        DbOutcome o;
        o.error = std::move(e);
        return o;
    }
};

/// Where to connect, and as whom.
///
/// **Never** contains a literal default password. `fromEnvironment()` reads the
/// standard PostgreSQL environment variables, so credentials live in the
/// environment or a secrets manager — not in source, not in the repository, and not
/// in anything that could be bundled into a frontend.
struct ConnectionConfig {
    std::string host     = "localhost";
    int         port     = 5432;
    std::string database = "qpe";
    std::string user     = "qpe";
    std::string password;            ///< empty unless the environment supplies one
    /// Unix socket directory. When set, takes precedence over host/port — which is
    /// how the local development cluster is reached without opening a TCP port.
    std::string socketDirectory;
    int         connectTimeoutSeconds = 5;
    /// Applied as `SET statement_timeout` after connecting. A query-analysis tool
    /// must not be able to pin a server with a runaway query.
    int         statementTimeoutMs = 15000;

    /// Read PGHOST, PGPORT, PGDATABASE, PGUSER, PGPASSWORD, PGSOCKETDIR.
    static ConnectionConfig fromEnvironment();

    /// True when the environment named a database to talk to. Integration tests
    /// skip themselves rather than fail when this is false, so `ctest` is green on
    /// a machine with no server.
    static bool configuredInEnvironment();

    /// A description safe to log or display: host, port, database and user, and
    /// **never** the password.
    std::string describe() const;
};

/// A connection to a database, behind an interface.
///
/// `core/` must not depend on libpq — Architecture Decision 16 says the engine
/// depends on the standard library and nothing else, and this is the boundary that
/// keeps that true once a real driver exists. The optimizer, the cost model and the
/// planner never see this type at all; only the statistics provider and the
/// comparison layer do.
///
/// It also makes the whole integration testable with no server running: `FakeAdapter`
/// implements the same interface over canned responses, and every test that is about
/// *our* logic rather than about PostgreSQL uses it.
class DatabaseAdapter {
public:
    virtual ~DatabaseAdapter() = default;

    /// Identifier for output, e.g. "PostgreSQL 16.15" or "fake adapter".
    virtual std::string describe() const = 0;

    virtual bool isConnected() const = 0;

    /// Establish the connection. Idempotent.
    virtual DatabaseError connect() = 0;
    virtual void          disconnect() = 0;

    /// Run a read-only query.
    ///
    /// Implementations MUST apply the read-only policy before sending anything, so
    /// no caller can bypass it by reaching for a lower-level method.
    virtual DbOutcome<QueryResult> execute(const std::string& sql) = 0;

    /// Run a query that the policy would otherwise reject, for the adapter's own
    /// internal use (catalog queries, `SET statement_timeout`).
    ///
    /// Deliberately *protected in spirit*: it exists because the statistics
    /// provider must query `pg_stats`, which is a SELECT and so passes policy
    /// anyway — the distinction is that this path is documented as internal and is
    /// never reachable from a user-supplied string.
    virtual DbOutcome<QueryResult> executeInternal(const std::string& sql) = 0;
};

using DatabaseAdapterPtr = std::shared_ptr<DatabaseAdapter>;

}  // namespace qpe
