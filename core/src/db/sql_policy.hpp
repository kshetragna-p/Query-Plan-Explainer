#pragma once
#include <string>
#include <vector>

namespace qpe {

/// What kind of statement a string is, as far as the safety gate is concerned.
enum class StatementKind {
    Select,       ///< SELECT, or WITH ... SELECT
    Explain,      ///< EXPLAIN ..., including EXPLAIN ANALYZE
    Show,         ///< SHOW — read-only server settings
    Writing,      ///< INSERT / UPDATE / DELETE / MERGE
    Ddl,          ///< CREATE / DROP / ALTER / TRUNCATE
    Permission,   ///< GRANT / REVOKE
    Transaction,  ///< BEGIN / COMMIT / ROLLBACK / SET
    Other,        ///< recognised as something, but not one of the above
    Empty,        ///< nothing but whitespace and comments
};

const char* toString(StatementKind k);

/// The verdict of the read-only gate.
struct PolicyVerdict {
    bool          allowed = false;
    StatementKind kind    = StatementKind::Empty;
    /// The exact message to show when `allowed` is false.
    std::string   message;
    /// Which rule refused it, for logs and tests.
    std::string   rule;
    /// True when the statement is `EXPLAIN ANALYZE`, which **executes the query**.
    /// Allowed, but the caller has to opt in and the user has to be told.
    bool          executesQuery = false;
};

/// The read-only safety gate.
///
/// ### Why this exists in the engine and not only in the UI
///
/// This is a query-*analysis* tool. A user typing `DROP TABLE users` to see what
/// plan it produces should get an explanation, not a missing table. Frontend
/// validation is a usability feature: it gives fast feedback and it can be bypassed
/// by anyone who opens a network tab. The gate that actually protects the database
/// has to sit on the same side of the trust boundary as the connection, which is
/// here — and `PostgresAdapter::execute` runs it before sending a single byte.
///
/// ### Why it is not a full SQL parser
///
/// We *have* a SQL parser (Milestone 2), but it only understands our frozen subset.
/// The gate must make a safe decision about strings the parser cannot parse at all,
/// so it works on the leading keyword after stripping comments and whitespace, and
/// it **fails closed**: anything it does not positively recognise as read-only is
/// refused. An allowlist that rejects valid queries is an inconvenience; a denylist
/// that misses one destructive form is a deleted table.
///
/// ### What it deliberately refuses beyond the obvious
///
///  - **Multiple statements.** `SELECT 1; DROP TABLE users` is one string with a
///    read-only prefix. libpq's simple query protocol would happily run both, so a
///    gate that only inspected the first keyword would pass it. Any statement
///    separator outside a string literal is refused.
///  - **Unterminated string literals and comments**, which are how a separator gets
///    smuggled past a naive scanner.
///  - `SELECT ... INTO`, which creates a table.
///  - Data-modifying CTEs: `WITH x AS (DELETE FROM ... RETURNING *) SELECT ...` has
///    a `WITH` prefix and deletes rows.
///  - `COPY ... TO PROGRAM` / `FROM PROGRAM`, which executes shell commands.
///
/// The gate is not a substitute for a read-only database role. Both should exist,
/// and the README says so — defence in depth, because this is a class of check
/// where being wrong once is unrecoverable.
class SqlPolicy {
public:
    /// Should this statement be sent to the database?
    static PolicyVerdict check(const std::string& sql);

    /// Classify without judging. Exposed for tests and for display.
    static StatementKind classify(const std::string& sql);

    /// Strip `--` line comments and `/* */` block comments, preserving string and
    /// identifier literals verbatim. Exposed because it is the part most likely to be
    /// wrong, and so the part most worth testing directly.
    ///
    /// `unterminated` is set when the input ends inside a literal or comment.
    static std::string stripComments(const std::string& sql, bool* unterminated = nullptr);

    /// Strip comments AND blank the *contents* of every string, identifier and
    /// dollar-quoted literal, keeping the delimiters.
    ///
    /// **This is the form every structural check must use**, and getting that wrong
    /// produced four bugs at once when this class was first written:
    ///
    ///   `SELECT c FROM t WHERE city = 'INTO'`   was refused as SELECT ... INTO
    ///   `SELECT c FROM t WHERE n = 'PROGRAM'`   was refused as COPY ... TO PROGRAM
    ///   `SELECT c FROM t WHERE c = 'a;b'`       was refused as multiple statements
    ///   `SELECT $$a; b$$ FROM t`                was refused as multiple statements
    ///
    /// The first three are false positives, which are how a safety feature ends up
    /// switched off by a frustrated user. Blanking the contents makes a keyword or a
    /// separator *inside* a literal invisible to the checks while leaving the
    /// statement's structure — including the literal's position — intact.
    static std::string stripCommentsAndBlankLiterals(const std::string& sql,
                                                     bool* unterminated = nullptr);

    /// True when the statement is `EXPLAIN ... ANALYZE ...` in any spelling,
    /// including `EXPLAIN (ANALYZE, BUFFERS)`.
    static bool isExplainAnalyze(const std::string& sql);

    /// The message shown for a rejected statement. One place, so the CLI, the WASM
    /// error path and the tests cannot drift apart.
    static const char* readOnlyMessage();

private:
    /// Does the statement contain a separator that would start a second statement?
    static bool hasMultipleStatements(const std::string& stripped);
};

}  // namespace qpe
