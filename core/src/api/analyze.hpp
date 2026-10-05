#pragma once
#include <memory>
#include <string>

#include "../stats/statistics.hpp"

namespace qpe {

/// Error categories crossing the serialization boundary.
///
/// A fixed, small set the TypeScript side can exhaustively switch on. Deliberately
/// **not** the internal `DiagnosticStage` enum: that is an implementation detail
/// that may grow a stage without the frontend caring, whereas this is a published
/// contract. Mapping between them is one function, in one place.
enum class ApiErrorType {
    None,
    ParseError,         ///< lexer or parser could not read the SQL
    SemanticError,      ///< bound against the catalog and found wanting
    UnsupportedQuery,   ///< valid SQL, outside our frozen subset or refused by policy
    OptimizationError,  ///< a rule produced an invalid plan (the optimizer fell back)
    DatabaseError,      ///< the database layer failed; never raised by analysis alone
    InternalError,      ///< a bug in the engine
};

const char* toString(ApiErrorType t);

/// Options for one analysis request.
struct AnalyzeOptions {
    /// Include the token stream. Off by default: it is the largest and least used
    /// part of the response, and §23 says to avoid serializing what nobody reads.
    bool includeTokens = false;
    /// Include the relational algebra rendering.
    bool includeRelationalAlgebra = true;
    /// Include the enumeration trace from join ordering. Verbose.
    bool includeEnumerationTrace = false;
    /// Include per-node cost breakdowns on the physical plan.
    bool includeCostBreakdown = true;
    /// Pretty-print the JSON. Off for production, on for humans reading it.
    bool pretty = false;

    /// Statistics to plan against. When null, the built-in sample statistics are
    /// used and the response says so — so a caller never mistakes fixture numbers
    /// for their own database's.
    std::shared_ptr<const StatisticsCatalog> statistics;
};

/// Analyse one SQL query and return the whole result as JSON.
///
/// ### Why one coarse call rather than many fine ones
///
/// §23 asks for the tradeoff. Every call across the WASM boundary costs a
/// JS-to-wasm transition plus a copy of the argument into and the result out of
/// linear memory. A fine-grained API — `getTokenCount()`, `getToken(i)`,
/// `getPlanNode(id)` — would make a plan of 40 nodes into hundreds of transitions,
/// and each would have to either keep engine state alive between calls (so the
/// module holds C++ objects the JS side has handles to: lifetime bugs across a
/// language boundary) or re-run the pipeline (absurd).
///
/// One call, one parse, one serialization. The cost is that a caller wanting only
/// the AST still pays for the physical plan; the `AnalyzeOptions` flags exist to
/// trim the genuinely large parts. The payoff is that there is no engine state
/// between calls at all — the module is a pure function from string to string,
/// which is also why it needs no teardown and cannot leak.
///
/// ### Never throws
///
/// A parse error, an unsupported query, even an internal failure all come back as a
/// JSON object with `success: false` and a structured `error`. An exception escaping
/// into WASM becomes an unhelpful `abort()` in the browser console, and
/// Architecture Decision 3 already rules exceptions out of the engine.
std::string analyzeQueryToJson(const std::string& sql, const AnalyzeOptions& options = {});

/// The engine version, exposed so a frontend can check the contract it was built
/// against.
const char* engineVersion();

/// The version of the serialized contract. Bumped when a field changes meaning or
/// disappears — additive fields do not bump it, so a frontend can add features
/// without a lockstep release.
int contractVersion();

}  // namespace qpe
