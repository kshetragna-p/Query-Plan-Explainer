#include "fake_adapter.hpp"

#include "sql_policy.hpp"

namespace qpe {

DatabaseError FakeAdapter::connect() {
    if (connectFailure_) {
        DatabaseError e;
        e.status  = DatabaseStatus::ConnectionFailed;
        e.message = *connectFailure_;
        e.hint    = "This is a configured failure in the fake adapter.";
        connected_ = false;
        return e;
    }
    connected_ = true;
    return {};
}

FakeAdapter& FakeAdapter::respondTo(std::string substring, QueryResult result) {
    Rule r;
    r.substring = std::move(substring);
    r.result    = std::move(result);
    rules_.push_back(std::move(r));
    return *this;
}

FakeAdapter& FakeAdapter::failOn(std::string substring, DatabaseError error) {
    Rule r;
    r.substring = std::move(substring);
    r.error     = std::move(error);
    rules_.push_back(std::move(r));
    return *this;
}

FakeAdapter& FakeAdapter::failConnection(std::string message) {
    connectFailure_ = std::move(message);
    return *this;
}

QueryResult FakeAdapter::table(std::vector<std::string> columnNames,
                               std::vector<std::vector<std::string>> rows) {
    QueryResult r;
    for (auto& name : columnNames) {
        ResultColumn c;
        c.name = std::move(name);
        r.columns.push_back(std::move(c));
    }
    for (auto& row : rows) {
        std::vector<Value> out;
        out.reserve(row.size());
        for (auto& cell : row) {
            // "\\N" is the psql/COPY convention for NULL, and reusing it keeps test
            // fixtures readable.
            if (cell == "\\N") {
                out.push_back(Value::null());
            } else {
                out.push_back(Value::of(std::move(cell)));
            }
        }
        r.rows.push_back(std::move(out));
    }
    return r;
}

DbOutcome<QueryResult> FakeAdapter::run(const std::string& sql, bool applyPolicy) {
    Call call;
    call.sql = sql;

    if (!connected_) {
        calls_.push_back(call);
        DatabaseError e;
        e.status  = DatabaseStatus::ConnectionFailed;
        e.message = "Not connected.";
        e.hint    = "Call connect() first.";
        return DbOutcome<QueryResult>::failure(e);
    }

    if (applyPolicy) {
        // The same gate as production. A fake that was more permissive would let a
        // policy regression through every test that uses it.
        const PolicyVerdict verdict = SqlPolicy::check(sql);
        if (!verdict.allowed) {
            calls_.push_back(call);   // recorded, but reachedBackend stays false
            DatabaseError e;
            e.status  = DatabaseStatus::RejectedByPolicy;
            e.message = verdict.message;
            e.hint    = "Refused by the read-only policy (" + verdict.rule + ").";
            return DbOutcome<QueryResult>::failure(e);
        }
    }

    // Last matching rule wins, so a test can register a general rule and then
    // override it with a specific one.
    for (auto it = rules_.rbegin(); it != rules_.rend(); ++it) {
        if (sql.find(it->substring) == std::string::npos) continue;
        call.reachedBackend = true;
        calls_.push_back(call);
        if (it->error) return DbOutcome<QueryResult>::failure(*it->error);
        QueryResult copy = *it->result;
        copy.roundTripMs = 0.0;
        return DbOutcome<QueryResult>::success(std::move(copy));
    }

    call.reachedBackend = true;
    calls_.push_back(call);
    DatabaseError e;
    e.status          = DatabaseStatus::QueryFailed;
    e.message         = "No canned response matches this query.";
    e.databaseMessage = "fake adapter: unmatched query";
    e.hint            = "Register one with respondTo().";
    return DbOutcome<QueryResult>::failure(e);
}

DbOutcome<QueryResult> FakeAdapter::execute(const std::string& sql) { return run(sql, true); }

DbOutcome<QueryResult> FakeAdapter::executeInternal(const std::string& sql) {
    return run(sql, false);
}

}  // namespace qpe
