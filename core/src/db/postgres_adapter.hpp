#pragma once
#include <memory>
#include <string>

#include "database.hpp"
#include "postgres_plan.hpp"

namespace qpe {

/// Was libpq available when this was built?
///
/// The adapter's *header* always exists so callers compile either way; only the
/// implementation is conditional. Without libpq, `create()` returns nullptr and the
/// CLI says why — rather than the whole project failing to build on a machine
/// without PostgreSQL headers, which would make the engine harder to work on for no
/// benefit.
bool postgresSupportCompiledIn();

/// A `DatabaseAdapter` speaking to a real PostgreSQL server through libpq.
///
/// ### Where libpq is allowed to appear
///
/// Only in `postgres_adapter.cpp`. Nothing else in `core/` includes `libpq-fe.h`,
/// and the optimizer, cost model and planner cannot reach this class — they depend
/// on `StatisticsCatalog`, which the statistics provider fills. That is what "do not
/// tightly couple PostgreSQL-specific code to the optimizer" means in practice: if
/// libpq vanished, this one file and its CMake target would be the only casualties.
///
/// ### Safety
///
/// `execute()` runs `SqlPolicy::check` **before** touching the connection, so a
/// refused statement never reaches the wire. `connect()` additionally sets
/// `statement_timeout` and `default_transaction_read_only`, so even a statement that
/// slipped past the gate could not write and could not run forever. Three layers,
/// because the cost of being wrong here is someone's data.
class PostgresAdapter final : public DatabaseAdapter {
public:
    /// nullptr when libpq was not compiled in.
    static std::shared_ptr<PostgresAdapter> create(ConnectionConfig config);

    ~PostgresAdapter() override;

    std::string describe() const override;
    bool        isConnected() const override;

    DatabaseError connect() override;
    void          disconnect() override;

    DbOutcome<QueryResult> execute(const std::string& sql) override;
    DbOutcome<QueryResult> executeInternal(const std::string& sql) override;

    /// `EXPLAIN (FORMAT JSON) <sql>` — plans the query without running it.
    DbOutcome<PostgresPlan> explain(const std::string& sql);

    /// `EXPLAIN (ANALYZE, FORMAT JSON) <sql>` — **runs the query**.
    ///
    /// `acknowledgeExecution` must be true. It is not a redundant flag: every other
    /// path in this class is guaranteed not to execute anything, and a caller
    /// reaching this one is stepping outside that guarantee. Making it say so out
    /// loud means the decision appears at the call site, where a reviewer sees it,
    /// rather than being implied by the method name.
    DbOutcome<PostgresPlan> explainAnalyze(const std::string& sql, bool acknowledgeExecution);

    /// Server version string, once connected.
    const std::string& serverVersion() const { return serverVersion_; }

    const ConnectionConfig& config() const { return config_; }

private:
    explicit PostgresAdapter(ConnectionConfig config);

    DbOutcome<PostgresPlan> runExplain(const std::string& sql, bool analyze);

    struct Impl;
    std::unique_ptr<Impl> impl_;
    ConnectionConfig      config_;
    std::string           serverVersion_;
};

}  // namespace qpe
