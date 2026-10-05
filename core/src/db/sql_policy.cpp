#include "sql_policy.hpp"

#include <algorithm>
#include <cctype>
#include <sstream>

namespace qpe {

const char* toString(StatementKind k) {
    switch (k) {
        case StatementKind::Select:      return "SELECT";
        case StatementKind::Explain:     return "EXPLAIN";
        case StatementKind::Show:        return "SHOW";
        case StatementKind::Writing:     return "data modification";
        case StatementKind::Ddl:         return "schema modification";
        case StatementKind::Permission:  return "permission change";
        case StatementKind::Transaction: return "transaction or session control";
        case StatementKind::Other:       return "unrecognised statement";
        case StatementKind::Empty:       return "empty";
    }
    return "unknown";
}

const char* SqlPolicy::readOnlyMessage() {
    return "Only read-only SELECT queries are currently supported.";
}

namespace {

char upper(char c) { return static_cast<char>(std::toupper(static_cast<unsigned char>(c))); }

bool isWordChar(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$';
}

/// Characters allowed in a dollar-quote TAG: letters, digits and underscore — but NOT
/// '$', which is the delimiter.
///
/// Using `isWordChar` here was a bug: it accepts '$', so scanning the tag in `$$body$$`
/// ran straight past the closing '$' of the opening delimiter and off through the body,
/// never recognising the quote. A `;` inside a dollar-quoted string then looked like a
/// statement separator, and an unterminated `$$` was not detected at all — a false
/// negative, which is the dangerous direction.
bool isTagChar(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

/// Uppercase copy, for keyword matching.
std::string toUpper(const std::string& s) {
    std::string out = s;
    std::transform(out.begin(), out.end(), out.begin(), upper);
    return out;
}

/// The first word of a statement, uppercased. Empty when there is none.
std::string leadingWord(const std::string& s, size_t from = 0) {
    size_t i = from;
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) i++;
    // A statement may open with '(' — `(SELECT ...) UNION (SELECT ...)`.
    while (i < s.size() && s[i] == '(') {
        i++;
        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) i++;
    }
    size_t start = i;
    while (i < s.size() && isWordChar(s[i])) i++;
    return toUpper(s.substr(start, i - start));
}

/// Whole-word search in an already-uppercased, comment-stripped string.
bool containsWord(const std::string& upperSql, const std::string& word) {
    size_t pos = 0;
    while ((pos = upperSql.find(word, pos)) != std::string::npos) {
        const bool leftOk  = (pos == 0) || !isWordChar(upperSql[pos - 1]);
        const size_t after = pos + word.size();
        const bool rightOk = (after >= upperSql.size()) || !isWordChar(upperSql[after]);
        if (leftOk && rightOk) return true;
        pos = after;
    }
    return false;
}

}  // namespace

// ------------------------------------------------------- comment stripping ---

namespace {

/// One scanner, two modes.
///
/// `blankLiterals == false` reproduces the input with comments removed and literals
/// verbatim (what a human wants to read). `true` additionally replaces every literal's
/// contents with spaces, which is the form the structural checks need — see the header.
std::string scan(const std::string& sql, bool blankLiterals, bool* unterminated) {
    std::string out;
    out.reserve(sql.size());
    if (unterminated) *unterminated = false;

    size_t i = 0;
    const size_t n = sql.size();

    while (i < n) {
        const char c = sql[i];

        // Single-quoted string literal, or double-quoted identifier. A doubled
        // delimiter is an escape in both.
        if (c == '\'' || c == '"') {
            const char quote = c;
            out += quote;
            i++;
            bool closed = false;
            while (i < n) {
                if (sql[i] == quote) {
                    if (i + 1 < n && sql[i + 1] == quote) {
                        out += blankLiterals ? "  " : std::string(2, quote);
                        i += 2;
                        continue;
                    }
                    out += quote;
                    i++;
                    closed = true;
                    break;
                }
                out += blankLiterals ? ' ' : sql[i];
                i++;
            }
            if (!closed && unterminated) *unterminated = true;
            continue;
        }

        // Dollar-quoted string: $tag$ ... $tag$. This is how a function body — and
        // anything hidden inside one — gets past a scanner that only knows about
        // single quotes.
        if (c == '$') {
            const size_t tagStart = i;
            size_t j = i + 1;
            while (j < n && isTagChar(sql[j])) j++;
            if (j < n && sql[j] == '$') {
                const std::string tag   = sql.substr(tagStart, j - tagStart + 1);
                const size_t      close = sql.find(tag, j + 1);
                if (close == std::string::npos) {
                    // Unterminated. Blank the remainder either way: nothing inside an
                    // unclosed quote can be judged, and the verdict will be a refusal.
                    if (unterminated) *unterminated = true;
                    out += tag;
                    out.append(n - (j + 1), ' ');
                    i = n;
                } else {
                    // Keep the delimiters; the body is always blanked, because a
                    // dollar-quoted body is arbitrary text (often a whole function) and
                    // must never be scanned as SQL in either mode.
                    out += tag;
                    out.append(close - (j + 1), ' ');
                    out += tag;
                    i = close + tag.size();
                }
                continue;
            }
            out += c;
            i++;
            continue;
        }

        // -- line comment
        if (c == '-' && i + 1 < n && sql[i + 1] == '-') {
            while (i < n && sql[i] != '\n') i++;
            out += ' ';   // a comment separates tokens
            continue;
        }

        // /* block comment */, which nests in PostgreSQL
        if (c == '/' && i + 1 < n && sql[i + 1] == '*') {
            int depth = 1;
            i += 2;
            while (i < n && depth > 0) {
                if (sql[i] == '/' && i + 1 < n && sql[i + 1] == '*') {
                    depth++;
                    i += 2;
                } else if (sql[i] == '*' && i + 1 < n && sql[i + 1] == '/') {
                    depth--;
                    i += 2;
                } else {
                    i++;
                }
            }
            if (depth > 0 && unterminated) *unterminated = true;
            out += ' ';
            continue;
        }

        out += c;
        i++;
    }
    return out;
}

}  // namespace

std::string SqlPolicy::stripComments(const std::string& sql, bool* unterminated) {
    return scan(sql, /*blankLiterals=*/false, unterminated);
}

std::string SqlPolicy::stripCommentsAndBlankLiterals(const std::string& sql,
                                                     bool* unterminated) {
    return scan(sql, /*blankLiterals=*/true, unterminated);
}

// ------------------------------------------------------ multiple statements ---

bool SqlPolicy::hasMultipleStatements(const std::string& stripped) {
    // PRECONDITION: `stripped` came from stripCommentsAndBlankLiterals, so a ';' inside
    // a string literal has already been blanked and any ';' left is a real separator.
    // Passing the comment-only form here was a bug: `WHERE c = 'a;b'` was refused.
    // A single trailing ';' is fine — that is just how people type.
    size_t pos = stripped.find(';');
    while (pos != std::string::npos) {
        // Is there anything other than whitespace after it?
        for (size_t i = pos + 1; i < stripped.size(); ++i) {
            if (!std::isspace(static_cast<unsigned char>(stripped[i]))) return true;
        }
        pos = stripped.find(';', pos + 1);
    }
    return false;
}

// -------------------------------------------------------------- classify -----

StatementKind SqlPolicy::classify(const std::string& sql) {
    // Blanked, so a keyword inside a literal cannot change the classification.
    const std::string stripped = stripCommentsAndBlankLiterals(sql);
    const std::string word     = leadingWord(stripped);

    if (word.empty()) return StatementKind::Empty;

    if (word == "SELECT" || word == "TABLE" || word == "VALUES") return StatementKind::Select;
    if (word == "WITH") {
        // A CTE is only read-only if none of its parts writes. `WITH x AS
        // (DELETE ... RETURNING *) SELECT * FROM x` starts with WITH and deletes
        // rows, so the prefix alone proves nothing.
        const std::string upperSql = toUpper(stripped);
        if (containsWord(upperSql, "INSERT") || containsWord(upperSql, "UPDATE") ||
            containsWord(upperSql, "DELETE") || containsWord(upperSql, "MERGE")) {
            return StatementKind::Writing;
        }
        return StatementKind::Select;
    }
    if (word == "EXPLAIN") return StatementKind::Explain;
    if (word == "SHOW") return StatementKind::Show;

    if (word == "INSERT" || word == "UPDATE" || word == "DELETE" || word == "MERGE" ||
        word == "COPY" || word == "IMPORT") {
        return StatementKind::Writing;
    }
    if (word == "CREATE" || word == "DROP" || word == "ALTER" || word == "TRUNCATE" ||
        word == "REINDEX" || word == "CLUSTER" || word == "VACUUM" || word == "ANALYZE" ||
        word == "REFRESH" || word == "COMMENT" || word == "SECURITY") {
        return StatementKind::Ddl;
    }
    if (word == "GRANT" || word == "REVOKE") return StatementKind::Permission;
    if (word == "BEGIN" || word == "START" || word == "COMMIT" || word == "ROLLBACK" ||
        word == "SET" || word == "RESET" || word == "SAVEPOINT" || word == "RELEASE" ||
        word == "LOCK" || word == "DISCARD" || word == "LISTEN" || word == "NOTIFY" ||
        word == "PREPARE" || word == "EXECUTE" || word == "DEALLOCATE" || word == "DO" ||
        word == "CALL") {
        return StatementKind::Transaction;
    }
    return StatementKind::Other;
}

bool SqlPolicy::isExplainAnalyze(const std::string& sql) {
    const std::string stripped = stripCommentsAndBlankLiterals(sql);
    if (leadingWord(stripped) != "EXPLAIN") return false;
    // ANALYZE may appear bare (`EXPLAIN ANALYZE SELECT`) or inside the option list
    // (`EXPLAIN (ANALYZE, BUFFERS) SELECT`). Looking for the word anywhere before
    // the inner statement would be wrong — a column could be named `analyze` — so
    // scan only up to the first `SELECT`/`WITH`/`TABLE`/`VALUES`.
    const std::string upperSql = toUpper(stripped);
    size_t limit = upperSql.size();
    for (const char* kw : {"SELECT", "WITH", "TABLE", "VALUES"}) {
        const size_t p = upperSql.find(kw);
        if (p != std::string::npos) limit = std::min(limit, p);
    }
    return containsWord(upperSql.substr(0, limit), "ANALYZE");
}

// ----------------------------------------------------------------- check -----

PolicyVerdict SqlPolicy::check(const std::string& sql) {
    PolicyVerdict v;

    bool              unterminated = false;
    const std::string stripped     = stripCommentsAndBlankLiterals(sql, &unterminated);
    const std::string upperSql     = toUpper(stripped);

    v.kind = classify(sql);

    if (unterminated) {
        v.allowed = false;
        v.rule    = "unterminated-literal";
        v.message =
            "The query contains an unterminated string literal or comment, so it "
            "cannot be checked safely. " +
            std::string(readOnlyMessage());
        return v;
    }

    if (v.kind == StatementKind::Empty) {
        v.allowed = false;
        v.rule    = "empty";
        v.message  = "The query is empty.";
        return v;
    }

    if (hasMultipleStatements(stripped)) {
        v.allowed = false;
        v.rule    = "multiple-statements";
        v.message =
            "Only one statement may be sent at a time. A string containing several "
            "statements separated by ';' is rejected, because a read-only first "
            "statement says nothing about the ones after it.";
        return v;
    }

    switch (v.kind) {
        case StatementKind::Select:
        case StatementKind::Explain:
        case StatementKind::Show:
            break;   // candidates; the extra checks below still apply
        case StatementKind::Writing:
        case StatementKind::Ddl:
        case StatementKind::Permission:
        case StatementKind::Transaction:
        case StatementKind::Other:
        case StatementKind::Empty:
            v.allowed = false;
            v.rule    = "statement-kind";
            v.message = std::string(readOnlyMessage()) + " This looks like a " +
                        toString(v.kind) + " statement, which is refused.";
            return v;
    }

    // `SELECT ... INTO newtable` creates a table. It is a SELECT by prefix and DDL
    // in effect. (`INTO` inside a plpgsql body cannot reach here: bodies are
    // dollar-quoted and blanked, and DO is refused anyway.)
    if (containsWord(upperSql, "INTO")) {
        v.allowed = false;
        v.rule    = "select-into";
        v.message =
            "SELECT ... INTO creates a new table, so it is refused. Use a plain "
            "SELECT.";
        return v;
    }

    // COPY ... TO/FROM PROGRAM runs a shell command on the server.
    if (containsWord(upperSql, "PROGRAM")) {
        v.allowed = false;
        v.rule    = "copy-program";
        v.message = "Statements that reference PROGRAM can execute shell commands on "
                    "the server and are refused.";
        return v;
    }

    // `SELECT pg_sleep(...)` and friends are not blocked here — a statement timeout
    // handles them, and blocking function names by denylist is exactly the losing
    // game this class avoids elsewhere.

    if (v.kind == StatementKind::Explain) {
        // The inner statement has to be read-only too: `EXPLAIN DELETE FROM users`
        // is accepted by PostgreSQL and plans a delete. (Plain EXPLAIN does not
        // execute it — but EXPLAIN ANALYZE does.)
        for (const char* kw : {"INSERT", "UPDATE", "DELETE", "MERGE", "CREATE", "DROP",
                               "ALTER", "TRUNCATE"}) {
            if (containsWord(upperSql, kw)) {
                v.allowed = false;
                v.rule    = "explain-inner-statement";
                v.message = std::string(readOnlyMessage()) +
                            " The statement inside EXPLAIN is not read-only.";
                return v;
            }
        }
        v.executesQuery = isExplainAnalyze(sql);
    }

    v.allowed = true;
    v.rule    = "allowed";
    return v;
}

}  // namespace qpe
