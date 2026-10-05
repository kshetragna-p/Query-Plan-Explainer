// The WebAssembly boundary's implementation.
//
// Thin by design. Every function here does three things: read a C string, call into
// the engine, and hand back an owned C string. No logic lives here that the native
// build does not also exercise — which is what makes `tests/unit/wasm_api_test.cpp`
// a real test of the boundary rather than a test of a parallel implementation.
//
// Compiled into BOTH builds:
//   * the native library, so the C++ test suite can call these exact functions;
//   * the wasm module, where they become the exported surface.
//
// There is no `#ifdef __EMSCRIPTEN__` anywhere in this file. That is deliberate: the
// spec asks for one core with two builds, not three implementations, and a
// conditional here would be the first crack in that.

#include "qpe_api.h"

#include <cstring>
#include <new>
#include <string>

#include "../core/src/api/analyze.hpp"
#include "../core/src/db/sql_policy.hpp"
#include "../core/src/json/json_value.hpp"
#include "../core/src/json/json_writer.hpp"

namespace {

/// Copy a std::string into a fresh C string the caller owns.
///
/// `new char[]` rather than `strdup`, so `qpe_free` can be `delete[]` and the pairing
/// is visible in C++ terms. Returns nullptr on allocation failure rather than
/// throwing, because an exception escaping into wasm becomes an opaque `abort()` in
/// the browser console.
const char* release(const std::string& text) noexcept {
    char* buffer = new (std::nothrow) char[text.size() + 1];
    if (!buffer) return nullptr;
    std::memcpy(buffer, text.data(), text.size());
    buffer[text.size()] = '\0';
    return buffer;
}

/// Parse the options object. An absent or malformed document yields defaults rather
/// than an error: options are a convenience, and failing an entire analysis because a
/// caller sent `{pretty: tru}` would be a poor trade.
qpe::AnalyzeOptions parseOptions(const char* optionsJson) {
    qpe::AnalyzeOptions options;
    if (!optionsJson || *optionsJson == '\0') return options;

    qpe::Result<qpe::JsonValuePtr> doc = qpe::parseJson(optionsJson);
    if (!doc.ok() || !(*doc)->isObject()) return options;

    const qpe::JsonValue& o = **doc;
    if (const auto v = o.boolMember("includeTokens")) options.includeTokens = *v;
    if (const auto v = o.boolMember("includeRelationalAlgebra")) {
        options.includeRelationalAlgebra = *v;
    }
    if (const auto v = o.boolMember("includeEnumerationTrace")) {
        options.includeEnumerationTrace = *v;
    }
    if (const auto v = o.boolMember("includeCostBreakdown")) options.includeCostBreakdown = *v;
    if (const auto v = o.boolMember("pretty")) options.pretty = *v;
    return options;
}

/// A last-resort error document, for the case where even building the normal response
/// failed. Hand-assembled because the JSON writer itself might be the thing that
/// threw.
const char* internalFailure(const char* what) noexcept {
    std::string json = R"({"success":false,"error":{"type":"InternalError","message":")";
    json += what;
    json += R"(","line":null,"column":null}})";
    return release(json);
}

}  // namespace

extern "C" {

const char* qpe_analyze_query(const char* sql, const char* optionsJson) {
    if (!sql) return internalFailure("The sql argument was null.");
#if defined(__cpp_exceptions)
    // A safety net, not a mechanism. `core/` contains no `throw` and no `try` at all
    // (Architecture Decision 3), so the only thing that can arrive here is
    // std::bad_alloc from a container. Catching it turns an opaque wasm trap into a
    // JSON error the frontend can display.
    //
    // Guarded by the STANDARD feature-test macro rather than a toolchain `#ifdef`,
    // because some wasm toolchains ship a C++ runtime built without exception support
    // — wasi-sdk 24 is one — and on those the net simply is not available. Nothing
    // else about the build differs, and no behaviour changes on well-formed input.
    try {
        const qpe::AnalyzeOptions options = parseOptions(optionsJson);
        return release(qpe::analyzeQueryToJson(sql, options));
    } catch (const std::exception& e) {
        return internalFailure(e.what());
    } catch (...) {
        return internalFailure("An unknown internal error occurred.");
    }
#else
    const qpe::AnalyzeOptions options = parseOptions(optionsJson);
    return release(qpe::analyzeQueryToJson(sql, options));
#endif
}

/// Body shared by both compilations, so the JSON is written in exactly one place.
static const char* checkPolicyImpl(const char* sql) {
    {
        const qpe::PolicyVerdict verdict = qpe::SqlPolicy::check(sql);
        qpe::JsonWriter          w(false);
        w.beginObject();
        w.field("allowed", verdict.allowed);
        w.field("kind", qpe::toString(verdict.kind));
        w.field("executesQuery", verdict.executesQuery);
        w.field("rule", verdict.rule);
        w.field("message", verdict.message);
        w.field("advisoryOnly",
                "This check is for editor feedback. The gate that protects the database "
                "runs server-side, on the same side of the trust boundary as the "
                "connection.");
        w.endObject();
        return release(w.str());
    }
}

const char* qpe_check_policy(const char* sql) {
    if (!sql) return internalFailure("The sql argument was null.");
#if defined(__cpp_exceptions)
    try {
        return checkPolicyImpl(sql);
    } catch (...) {
        return internalFailure("Policy check failed.");
    }
#else
    return checkPolicyImpl(sql);
#endif
}

void qpe_free(const char* result) {
    // delete[] on a null pointer is well-defined and does nothing, so no guard is
    // needed — but callers do pass null, so this is worth stating.
    delete[] result;
}

const char* qpe_engine_version(void) {
    // Statically allocated: the caller must not free it. Returning a fresh allocation
    // here would be a leak waiting to happen, since a version string is the thing a
    // caller is least likely to release.
    return qpe::engineVersion();
}

int qpe_contract_version(void) { return qpe::contractVersion(); }

}  // extern "C"
