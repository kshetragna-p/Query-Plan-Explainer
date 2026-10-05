#pragma once
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <string>

namespace qpe {

/// Non-throwing numeric parsing.
///
/// ### Why this exists
///
/// Architecture Decision 3 says the engine does not use exceptions: every fallible
/// operation returns `Result<T>` or an `optional`, because exceptions cost binary size
/// and cross the WebAssembly boundary badly.
///
/// Milestone 7 quietly broke that. Reading `PGPORT` and parsing numbers out of
/// `pg_stats` both reached for `std::stoi` / `std::stod`, which throw, and so needed
/// `try`/`catch` — the only `try` blocks anywhere in `core/`. It went unnoticed until
/// the WebAssembly build failed to link: wasi-sdk's prebuilt `libc++abi` is compiled
/// without exception support, so `__cxa_throw` does not exist and those four call
/// sites were the entire reason the module would not build.
///
/// That is the decision paying for itself. Rather than add `-fexceptions` or guard the
/// call sites with `#ifdef`, these functions do the same parsing with `strtod` and
/// `strtol`, which report failure through `errno` and an end pointer. The engine is
/// now exception-free as documented, and the wasm build needs no special case.
///
/// ### What "valid" means here
///
/// Stricter than the standard library's. `std::stod("12abc")` returns 12; these return
/// nullopt. A statistic of `12abc` is a bug somewhere upstream, and silently accepting
/// the 12 would turn it into a wrong cost estimate instead of a visible failure.
/// Leading and trailing whitespace is allowed; anything else is not.

/// Parse a complete string as a finite double. nullopt on anything else.
inline std::optional<double> parseDouble(const std::string& text) {
    if (text.empty()) return std::nullopt;

    const char* begin = text.c_str();
    char*       end   = nullptr;
    errno             = 0;
    const double value = std::strtod(begin, &end);

    if (end == begin) return std::nullopt;        // nothing consumed
    if (errno == ERANGE) return std::nullopt;     // over- or underflow
    if (!std::isfinite(value)) return std::nullopt;   // "inf", "nan"

    // Every remaining character must be whitespace, or the string was not a number.
    for (const char* p = end; *p != '\0'; ++p) {
        if (*p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') return std::nullopt;
    }
    return value;
}

/// Parse a complete string as a long long. nullopt on anything else.
inline std::optional<long long> parseInt(const std::string& text) {
    if (text.empty()) return std::nullopt;

    const char* begin = text.c_str();
    char*       end   = nullptr;
    errno             = 0;
    const long long value = std::strtoll(begin, &end, 10);

    if (end == begin) return std::nullopt;
    if (errno == ERANGE) return std::nullopt;
    for (const char* p = end; *p != '\0'; ++p) {
        if (*p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') return std::nullopt;
    }
    return value;
}

/// Parse as an `int`, rejecting values outside its range rather than truncating.
inline std::optional<int> parseIntInRange(const std::string& text, int low, int high) {
    const std::optional<long long> value = parseInt(text);
    if (!value) return std::nullopt;
    if (*value < static_cast<long long>(low) || *value > static_cast<long long>(high)) {
        return std::nullopt;
    }
    return static_cast<int>(*value);
}

}  // namespace qpe
