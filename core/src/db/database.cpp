#include "database.hpp"

#include <algorithm>
#include <cstdlib>

#include "../common/parse_number.hpp"
#include <iomanip>
#include <sstream>

namespace qpe {

const char* toString(DatabaseStatus s) {
    switch (s) {
        case DatabaseStatus::Ok:               return "Ok";
        case DatabaseStatus::QueryFailed:      return "QueryFailed";
        case DatabaseStatus::ConnectionFailed: return "ConnectionFailed";
        case DatabaseStatus::RejectedByPolicy: return "RejectedByPolicy";
        case DatabaseStatus::InternalError:    return "InternalError";
    }
    return "Unknown";
}

// ------------------------------------------------------------ QueryResult ----

std::optional<size_t> QueryResult::columnIndex(const std::string& name) const {
    for (size_t i = 0; i < columns.size(); ++i) {
        if (columns[i].name == name) return i;
    }
    return std::nullopt;
}

std::optional<std::string> QueryResult::scalar() const {
    if (rows.empty() || rows[0].empty()) return std::nullopt;
    if (rows[0][0].isNull) return std::nullopt;
    return rows[0][0].text;
}

std::string QueryResult::toTable(size_t maxRows) const {
    if (columns.empty()) return "(no columns)\n";

    std::vector<size_t> width(columns.size());
    for (size_t i = 0; i < columns.size(); ++i) width[i] = columns[i].name.size();
    const size_t shown = std::min(maxRows, rows.size());
    for (size_t r = 0; r < shown; ++r) {
        for (size_t c = 0; c < columns.size() && c < rows[r].size(); ++c) {
            const size_t len = rows[r][c].isNull ? 4 : rows[r][c].text.size();
            width[c] = std::max(width[c], std::min<size_t>(len, 40));
        }
    }

    std::ostringstream out;
    for (size_t i = 0; i < columns.size(); ++i) {
        out << (i ? " | " : "") << std::left << std::setw(static_cast<int>(width[i]))
            << columns[i].name;
    }
    out << "\n";
    for (size_t i = 0; i < columns.size(); ++i) {
        out << (i ? "-+-" : "") << std::string(width[i], '-');
    }
    out << "\n";

    for (size_t r = 0; r < shown; ++r) {
        for (size_t c = 0; c < columns.size(); ++c) {
            std::string cell = "NULL";
            if (c < rows[r].size() && !rows[r][c].isNull) cell = rows[r][c].text;
            if (cell.size() > 40) cell = cell.substr(0, 37) + "...";
            out << (c ? " | " : "") << std::left << std::setw(static_cast<int>(width[c])) << cell;
        }
        out << "\n";
    }
    if (rows.size() > shown) {
        out << "... " << (rows.size() - shown) << " more row"
            << (rows.size() - shown == 1 ? "" : "s") << "\n";
    }
    out << "(" << rows.size() << " row" << (rows.size() == 1 ? "" : "s") << ")\n";
    return out.str();
}

// -------------------------------------------------------- ConnectionConfig ---

namespace {

std::optional<std::string> env(const char* name) {
    const char* v = std::getenv(name);
    if (!v || *v == '\0') return std::nullopt;
    return std::string(v);
}

}  // namespace

ConnectionConfig ConnectionConfig::fromEnvironment() {
    ConnectionConfig c;
    if (const auto v = env("PGHOST")) c.host = *v;
    if (const auto v = env("PGPORT")) {
        // A malformed PGPORT leaves the default rather than failing: `describe()` shows
        // which port was actually used, so the mistake is visible without the process
        // dying over an environment variable.
        if (const auto port = parseIntInRange(*v, 1, 65535)) c.port = *port;
    }
    if (const auto v = env("PGDATABASE")) c.database = *v;
    if (const auto v = env("PGUSER")) c.user = *v;
    // Read but never logged, never echoed, never serialized.
    if (const auto v = env("PGPASSWORD")) c.password = *v;
    if (const auto v = env("PGSOCKETDIR")) c.socketDirectory = *v;
    if (const auto v = env("QPE_STATEMENT_TIMEOUT_MS")) {
        // Capped at an hour: a timeout is a safety limit, and a typo that removed it
        // entirely would defeat the point.
        if (const auto ms = parseIntInRange(*v, 0, 3600000)) c.statementTimeoutMs = *ms;
    }
    return c;
}

bool ConnectionConfig::configuredInEnvironment() {
    // PGDATABASE is the marker: a developer who has set it up has set that.
    return env("PGDATABASE").has_value() &&
           (env("PGHOST").has_value() || env("PGSOCKETDIR").has_value());
}

std::string ConnectionConfig::describe() const {
    std::ostringstream s;
    if (!socketDirectory.empty()) {
        s << "socket " << socketDirectory << " port " << port;
    } else {
        s << host << ":" << port;
    }
    s << " database=" << database << " user=" << user;
    // The password is deliberately absent. This string reaches logs and CLI output.
    return s.str();
}

}  // namespace qpe
