#pragma once
#include <cassert>
#include <optional>
#include <utility>

#include "diagnostic.hpp"

namespace qpe {

/// Error-or-value, used instead of exceptions.
///
/// Architecture Decision 3: no C++ exceptions cross the WASM boundary, because
/// Embind handles them poorly and they cost binary size. Every fallible engine
/// operation returns Result<T> and the caller checks.
///
/// Deliberately minimal: this is not std::expected. It holds either a T or a
/// list of Diagnostics (a list, because the parser reports several errors per run).
template <typename T>
class Result {
public:
    static Result success(T value) {
        Result r;
        r.value_ = std::move(value);
        return r;
    }

    static Result failure(Diagnostic diag) {
        Result r;
        r.errors_.push_back(std::move(diag));
        return r;
    }

    static Result failure(Diagnostics diags) {
        Result r;
        r.errors_ = std::move(diags);
        return r;
    }

    bool ok() const { return value_.has_value() && errors_.empty(); }
    explicit operator bool() const { return ok(); }

    /// Precondition: ok(). Asserts in debug builds.
    T& operator*() { assert(value_.has_value()); return *value_; }
    const T& operator*() const { assert(value_.has_value()); return *value_; }
    T* operator->() { assert(value_.has_value()); return &*value_; }
    const T* operator->() const { assert(value_.has_value()); return &*value_; }

    /// Move the value out. Precondition: value present.
    T release() { assert(value_.has_value()); return std::move(*value_); }

    const Diagnostics& errors() const { return errors_; }

    /// Partial success: a value AND errors. The parser uses this to return a
    /// best-effort AST alongside the problems it found, so the CLI can still
    /// show a token stream when parsing failed.
    bool hasValue() const { return value_.has_value(); }
    void addError(Diagnostic d) { errors_.push_back(std::move(d)); }

private:
    Result() = default;
    std::optional<T> value_;
    Diagnostics      errors_;
};

}  // namespace qpe
