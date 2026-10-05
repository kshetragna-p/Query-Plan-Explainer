// The ONLY file in core/ that includes libpq.
//
// Everything above it depends on `DatabaseAdapter`; everything below it is
// PostgreSQL's problem. Built only when QPE_WITH_POSTGRES is defined, so the engine
// still builds on a machine with no PostgreSQL headers.

#include "postgres_adapter.hpp"

#include <chrono>
#include <sstream>

#include "../common/parse_number.hpp"
#include "sql_policy.hpp"

#ifdef QPE_WITH_POSTGRES
#include <libpq-fe.h>
#endif

namespace qpe {

bool postgresSupportCompiledIn() {
#ifdef QPE_WITH_POSTGRES
    return true;
#else
    return false;
#endif
}

#ifdef QPE_WITH_POSTGRES

struct PostgresAdapter::Impl {
    PGconn* conn = nullptr;

    ~Impl() {
        if (conn) PQfinish(conn);
    }
};

namespace {

double millisSince(const std::chrono::steady_clock::time_point& start) {
    const auto end = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::milli>(end - start).count();
}

/// Turn a libpq failure into our structured error.
///
/// The server's text goes in `databaseMessage`, never in `message`: it can name
/// schemas, columns and file paths, and the boundary that decides what a user sees
/// needs to choose rather than have the choice made here.
DatabaseError fromResult(PGconn* conn, PGresult* res) {
    DatabaseError e;
    e.status = DatabaseStatus::QueryFailed;
    e.message = "The database rejected the query.";
    if (res) {
        if (const char* sqlState = PQresultErrorField(res, PG_DIAG_SQLSTATE)) {
            e.sqlState = sqlState;
        }
        if (const char* primary = PQresultErrorField(res, PG_DIAG_MESSAGE_PRIMARY)) {
            e.databaseMessage = primary;
        } else if (const char* all = PQresultErrorMessage(res)) {
            e.databaseMessage = all;
        }
        if (const char* hint = PQresultErrorField(res, PG_DIAG_MESSAGE_HINT)) {
            e.hint = hint;
        }
    } else if (conn) {
        e.databaseMessage = PQerrorMessage(conn);
    }

    // A dropped connection reports as a failed query at the libpq level; the caller
    // needs the distinction, so recover it from the connection state.
    if (conn && PQstatus(conn) != CONNECTION_OK) {
        e.status  = DatabaseStatus::ConnectionFailed;
        e.message = "The database connection was lost.";
    }

    // Trim the trailing newline libpq adds, so the message composes cleanly.
    while (!e.databaseMessage.empty() &&
           (e.databaseMessage.back() == '\n' || e.databaseMessage.back() == '\r')) {
        e.databaseMessage.pop_back();
    }
    return e;
}

QueryResult toQueryResult(PGresult* res) {
    QueryResult out;
    const int cols = PQnfields(res);
    const int rows = PQntuples(res);

    out.columns.reserve(static_cast<size_t>(cols));
    for (int c = 0; c < cols; ++c) {
        ResultColumn col;
        col.name = PQfname(res, c) ? PQfname(res, c) : "";
        // The OID would need a catalog lookup to name; the type name is not needed
        // by anything we do, and inventing a mapping would be work for no caller.
        out.columns.push_back(std::move(col));
    }

    out.rows.reserve(static_cast<size_t>(rows));
    for (int r = 0; r < rows; ++r) {
        std::vector<Value> row;
        row.reserve(static_cast<size_t>(cols));
        for (int c = 0; c < cols; ++c) {
            if (PQgetisnull(res, r, c)) {
                row.push_back(Value::null());
            } else {
                row.push_back(Value::of(PQgetvalue(res, r, c)));
            }
        }
        out.rows.push_back(std::move(row));
    }

    if (const char* affected = PQcmdTuples(res); affected && *affected) {
        if (const auto rows = parseInt(affected)) out.affectedRows = *rows;
    }
    return out;
}

}  // namespace

PostgresAdapter::PostgresAdapter(ConnectionConfig config)
    : impl_(std::make_unique<Impl>()), config_(std::move(config)) {}

PostgresAdapter::~PostgresAdapter() = default;

std::shared_ptr<PostgresAdapter> PostgresAdapter::create(ConnectionConfig config) {
    return std::shared_ptr<PostgresAdapter>(new PostgresAdapter(std::move(config)));
}

std::string PostgresAdapter::describe() const {
    if (!serverVersion_.empty()) return "PostgreSQL " + serverVersion_;
    return "PostgreSQL (not connected): " + config_.describe();
}

bool PostgresAdapter::isConnected() const {
    return impl_->conn && PQstatus(impl_->conn) == CONNECTION_OK;
}

DatabaseError PostgresAdapter::connect() {
    if (isConnected()) return {};
    if (impl_->conn) {
        PQfinish(impl_->conn);
        impl_->conn = nullptr;
    }

    // Built as a keyword/value array rather than a connection string, so no value
    // ever has to be escaped and a password containing a quote or a space cannot
    // change the meaning of the connection parameters.
    std::vector<const char*> keys;
    std::vector<const char*> values;
    const std::string        portText = std::to_string(config_.port);
    const std::string        timeoutText = std::to_string(config_.connectTimeoutSeconds);

    if (!config_.socketDirectory.empty()) {
        keys.push_back("host");
        values.push_back(config_.socketDirectory.c_str());
    } else {
        keys.push_back("host");
        values.push_back(config_.host.c_str());
    }
    keys.push_back("port");
    values.push_back(portText.c_str());
    keys.push_back("dbname");
    values.push_back(config_.database.c_str());
    keys.push_back("user");
    values.push_back(config_.user.c_str());
    if (!config_.password.empty()) {
        keys.push_back("password");
        values.push_back(config_.password.c_str());
    }
    keys.push_back("connect_timeout");
    values.push_back(timeoutText.c_str());
    keys.push_back("application_name");
    values.push_back("qpe-query-plan-explainer");
    keys.push_back(nullptr);
    values.push_back(nullptr);

    impl_->conn = PQconnectdbParams(keys.data(), values.data(), 0);

    if (!impl_->conn || PQstatus(impl_->conn) != CONNECTION_OK) {
        DatabaseError e;
        e.status  = DatabaseStatus::ConnectionFailed;
        e.message = "Could not connect to PostgreSQL at " + config_.describe() + ".";
        if (impl_->conn) e.databaseMessage = PQerrorMessage(impl_->conn);
        while (!e.databaseMessage.empty() && e.databaseMessage.back() == '\n') {
            e.databaseMessage.pop_back();
        }
        e.hint = "Check that the server is running and that PGHOST/PGPORT/PGDATABASE/"
                 "PGUSER are set. Credentials come from the environment, never from "
                 "source.";
        return e;
    }

    // Belt and braces, layers two and three of the read-only story:
    //   - a statement timeout, so a query-analysis tool cannot pin the server;
    //   - a read-only default transaction, so even a statement that somehow passed
    //     the policy gate could not write.
    {
        std::ostringstream setup;
        setup << "SET statement_timeout = " << config_.statementTimeoutMs << "; "
              << "SET default_transaction_read_only = on; "
              << "SET idle_in_transaction_session_timeout = 30000";
        PGresult* res = PQexec(impl_->conn, setup.str().c_str());
        const bool ok = res && PQresultStatus(res) == PGRES_COMMAND_OK;
        if (res) PQclear(res);
        if (!ok) {
            DatabaseError e;
            e.status  = DatabaseStatus::InternalError;
            e.message = "Connected, but could not apply the read-only session settings.";
            e.hint    = "Refusing to proceed without them.";
            PQfinish(impl_->conn);
            impl_->conn = nullptr;
            return e;
        }
    }

    if (PGresult* res = PQexec(impl_->conn, "SELECT version()")) {
        if (PQresultStatus(res) == PGRES_TUPLES_OK && PQntuples(res) > 0) {
            const std::string full = PQgetvalue(res, 0, 0);
            // "PostgreSQL 16.15 (Ubuntu ...)" -> "16.15"
            const size_t space = full.find(' ');
            if (space != std::string::npos) {
                const size_t second = full.find(' ', space + 1);
                serverVersion_ = full.substr(space + 1, second == std::string::npos
                                                            ? std::string::npos
                                                            : second - space - 1);
            } else {
                serverVersion_ = full;
            }
        }
        PQclear(res);
    }
    return {};
}

void PostgresAdapter::disconnect() {
    if (impl_->conn) {
        PQfinish(impl_->conn);
        impl_->conn = nullptr;
    }
    serverVersion_.clear();
}

DbOutcome<QueryResult> PostgresAdapter::execute(const std::string& sql) {
    // The gate runs FIRST. A refused statement never reaches the wire.
    const PolicyVerdict verdict = SqlPolicy::check(sql);
    if (!verdict.allowed) {
        DatabaseError e;
        e.status  = DatabaseStatus::RejectedByPolicy;
        e.message = verdict.message;
        e.hint    = "Refused by the read-only policy before sending (" + verdict.rule + ").";
        return DbOutcome<QueryResult>::failure(e);
    }
    return executeInternal(sql);
}

DbOutcome<QueryResult> PostgresAdapter::executeInternal(const std::string& sql) {
    if (!isConnected()) {
        if (const DatabaseError e = connect(); !e.ok()) {
            return DbOutcome<QueryResult>::failure(e);
        }
    }

    const auto start = std::chrono::steady_clock::now();
    PGresult*  res   = PQexec(impl_->conn, sql.c_str());
    const double elapsed = millisSince(start);

    if (!res) {
        DatabaseError e;
        e.status  = DatabaseStatus::ConnectionFailed;
        e.message = "The database connection was lost while running the query.";
        return DbOutcome<QueryResult>::failure(e);
    }

    const ExecStatusType status = PQresultStatus(res);
    if (status != PGRES_TUPLES_OK && status != PGRES_COMMAND_OK) {
        DatabaseError e = fromResult(impl_->conn, res);
        PQclear(res);
        return DbOutcome<QueryResult>::failure(e);
    }

    QueryResult out = toQueryResult(res);
    out.roundTripMs = elapsed;
    PQclear(res);
    return DbOutcome<QueryResult>::success(std::move(out));
}

DbOutcome<PostgresPlan> PostgresAdapter::runExplain(const std::string& sql, bool analyze) {
    // The inner statement passes through the same gate. `EXPLAIN DELETE ...` plans a
    // delete, and under ANALYZE it performs one.
    const PolicyVerdict verdict = SqlPolicy::check(sql);
    if (!verdict.allowed) {
        DatabaseError e;
        e.status  = DatabaseStatus::RejectedByPolicy;
        e.message = verdict.message;
        e.hint    = "Refused by the read-only policy before sending (" + verdict.rule + ").";
        return DbOutcome<PostgresPlan>::failure(e);
    }

    // If the caller handed us something that is already an EXPLAIN, do not wrap it
    // again — `EXPLAIN EXPLAIN SELECT 1` is a syntax error.
    const bool alreadyExplain = (SqlPolicy::classify(sql) == StatementKind::Explain);
    std::ostringstream wrapped;
    if (alreadyExplain) {
        wrapped << sql;
    } else {
        wrapped << "EXPLAIN (" << (analyze ? "ANALYZE, " : "") << "FORMAT JSON) " << sql;
    }

    DbOutcome<QueryResult> raw = executeInternal(wrapped.str());
    if (!raw.ok()) return DbOutcome<PostgresPlan>::failure(raw.error);

    const std::optional<std::string> json = raw->scalar();
    if (!json.has_value()) {
        DatabaseError e;
        e.status  = DatabaseStatus::InternalError;
        e.message = "EXPLAIN returned no plan text.";
        return DbOutcome<PostgresPlan>::failure(e);
    }

    Result<PostgresPlan> parsed = parseExplainJson(*json);
    if (!parsed.ok()) {
        DatabaseError e;
        e.status  = DatabaseStatus::InternalError;
        e.message = "Could not read PostgreSQL's EXPLAIN output.";
        if (!parsed.errors().empty()) e.databaseMessage = parsed.errors()[0].message;
        return DbOutcome<PostgresPlan>::failure(e);
    }
    return DbOutcome<PostgresPlan>::success(parsed.release());
}

DbOutcome<PostgresPlan> PostgresAdapter::explain(const std::string& sql) {
    return runExplain(sql, false);
}

DbOutcome<PostgresPlan> PostgresAdapter::explainAnalyze(const std::string& sql,
                                                        bool acknowledgeExecution) {
    if (!acknowledgeExecution) {
        DatabaseError e;
        e.status  = DatabaseStatus::RejectedByPolicy;
        e.message =
            "EXPLAIN ANALYZE executes the query against the database. The caller must "
            "acknowledge that explicitly before it will run.";
        e.hint = "Pass acknowledgeExecution = true, and tell the user first.";
        return DbOutcome<PostgresPlan>::failure(e);
    }
    return runExplain(sql, true);
}

#else  // !QPE_WITH_POSTGRES

struct PostgresAdapter::Impl {};

PostgresAdapter::PostgresAdapter(ConnectionConfig config)
    : impl_(std::make_unique<Impl>()), config_(std::move(config)) {}
PostgresAdapter::~PostgresAdapter() = default;

std::shared_ptr<PostgresAdapter> PostgresAdapter::create(ConnectionConfig) {
    // No libpq: say so by returning nothing, rather than a broken object.
    return nullptr;
}

std::string PostgresAdapter::describe() const {
    return "PostgreSQL support was not compiled in (libpq not found at build time)";
}
bool          PostgresAdapter::isConnected() const { return false; }
void          PostgresAdapter::disconnect() {}

namespace {
DatabaseError notCompiledIn() {
    DatabaseError e;
    e.status  = DatabaseStatus::InternalError;
    e.message = "This build has no PostgreSQL support.";
    e.hint    = "Install libpq development headers and rebuild; CMake will pick them up.";
    return e;
}
}  // namespace

DatabaseError PostgresAdapter::connect() { return notCompiledIn(); }

DbOutcome<QueryResult> PostgresAdapter::execute(const std::string&) {
    return DbOutcome<QueryResult>::failure(notCompiledIn());
}
DbOutcome<QueryResult> PostgresAdapter::executeInternal(const std::string&) {
    return DbOutcome<QueryResult>::failure(notCompiledIn());
}
DbOutcome<PostgresPlan> PostgresAdapter::runExplain(const std::string&, bool) {
    return DbOutcome<PostgresPlan>::failure(notCompiledIn());
}
DbOutcome<PostgresPlan> PostgresAdapter::explain(const std::string&) {
    return DbOutcome<PostgresPlan>::failure(notCompiledIn());
}
DbOutcome<PostgresPlan> PostgresAdapter::explainAnalyze(const std::string&, bool) {
    return DbOutcome<PostgresPlan>::failure(notCompiledIn());
}

#endif  // QPE_WITH_POSTGRES

}  // namespace qpe
