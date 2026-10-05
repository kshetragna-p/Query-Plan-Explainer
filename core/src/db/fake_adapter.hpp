#pragma once
#include <functional>
#include <map>
#include <string>

#include "database.hpp"

namespace qpe {

/// A `DatabaseAdapter` backed by canned responses.
///
/// This is not a convenience — it is what makes the integration *testable*. Every
/// test that is about our own logic (does the policy refuse this? does the EXPLAIN
/// parser handle a missing field? does the statistics converter apply the
/// `n_distinct` sign convention?) runs against this, so:
///
///   - `ctest` is green on a machine with no PostgreSQL anywhere;
///   - a failure means our code is wrong, not that a container did not start;
///   - error paths that are hard to provoke in a real server (connection lost
///     mid-query, a statistics view returning NULL) are trivial to test.
///
/// The live-server tests are a separate, smaller set that check we speak the real
/// protocol correctly, and they skip themselves when no server is configured.
///
/// It applies the **same** `SqlPolicy` as the real adapter. A fake that was more
/// permissive than production would let a policy regression through.
class FakeAdapter final : public DatabaseAdapter {
public:
    FakeAdapter() = default;

    std::string describe() const override { return "fake adapter (" + label_ + ")"; }
    bool        isConnected() const override { return connected_; }

    DatabaseError connect() override;
    void          disconnect() override { connected_ = false; }

    DbOutcome<QueryResult> execute(const std::string& sql) override;
    DbOutcome<QueryResult> executeInternal(const std::string& sql) override;

    // --- test configuration -------------------------------------------------

    /// Respond to any query whose text contains `substring` with `result`. Later
    /// registrations win, so a test can override a general rule with a specific one.
    FakeAdapter& respondTo(std::string substring, QueryResult result);

    /// Respond to matching queries with an error.
    FakeAdapter& failOn(std::string substring, DatabaseError error);

    /// Make `connect()` fail, so the connection-failure path is reachable.
    FakeAdapter& failConnection(std::string message);

    /// Record of every statement the adapter was asked to run, in order —
    /// including ones the policy refused, so a test can assert that a refused
    /// statement was never *sent*.
    struct Call {
        std::string sql;
        bool        reachedBackend = false;
    };
    const std::vector<Call>& calls() const { return calls_; }
    void                     clearCalls() { calls_.clear(); }

    FakeAdapter& label(std::string l) {
        label_ = std::move(l);
        return *this;
    }

    /// Build a result from a header row and string cells. `"\\N"` means NULL, so a
    /// test can express a missing statistic without extra machinery.
    static QueryResult table(std::vector<std::string> columnNames,
                             std::vector<std::vector<std::string>> rows);

private:
    DbOutcome<QueryResult> run(const std::string& sql, bool applyPolicy);

    struct Rule {
        std::string                  substring;
        std::optional<QueryResult>   result;
        std::optional<DatabaseError> error;
    };

    std::vector<Rule>        rules_;
    std::vector<Call>        calls_;
    bool                     connected_ = false;
    std::optional<std::string> connectFailure_;
    std::string              label_ = "in-memory";
};

}  // namespace qpe
