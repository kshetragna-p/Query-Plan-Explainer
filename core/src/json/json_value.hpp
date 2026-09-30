#pragma once
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "../common/result.hpp"

namespace qpe {

/// A parsed JSON value.
///
/// Milestones 2-5 only ever *emitted* JSON, so `JsonWriter` was all we needed.
/// Milestone 6 has to *read* it: statistics are external data (Architecture
/// Decision 1 — the engine is given its inputs, never fetches them), and a
/// statistics file is the first input the engine parses that is not SQL.
///
/// Still hand-written, for the same reason as the writer: `core/` depends on the
/// standard library and nothing else, and a reader we control reports errors
/// through the same `Diagnostic` channel as the SQL parser — so a malformed
/// statistics file gets a line, a column and a caret, exactly like a malformed
/// query.
///
/// Same tagged-union shape as the AST and the bound expressions (Architecture
/// Decision 8): the type is recursive, so `std::variant` would need
/// indirection anyway, and every consumer switches on the tag.
class JsonValue {
public:
    enum class Kind { Null, Bool, Number, String, Array, Object };

    Kind kind = Kind::Null;

    bool        boolValue   = false;
    double      numberValue = 0.0;
    std::string stringValue;

    std::vector<std::unique_ptr<JsonValue>>          arrayItems;
    /// Ordered, so iterating a parsed object is deterministic. A JSON object is
    /// unordered by specification, but *our* traversal of it must not be, or the
    /// statistics we load could depend on hash order.
    std::map<std::string, std::unique_ptr<JsonValue>> objectMembers;

    JsonValue() = default;
    explicit JsonValue(Kind k) : kind(k) {}

    JsonValue(const JsonValue&)            = delete;
    JsonValue& operator=(const JsonValue&) = delete;

    bool isNull() const   { return kind == Kind::Null; }
    bool isObject() const { return kind == Kind::Object; }
    bool isArray() const  { return kind == Kind::Array; }
    bool isNumber() const { return kind == Kind::Number; }
    bool isString() const { return kind == Kind::String; }
    bool isBool() const   { return kind == Kind::Bool; }

    /// Member lookup. nullptr when absent or when this is not an object — so a
    /// caller reading an optional field writes one `if`, not three.
    const JsonValue* member(const std::string& name) const;

    /// Typed optional accessors. Each returns nullopt when the member is absent
    /// OR present with the wrong type; a caller that needs to distinguish those
    /// cases uses `member()` directly. Returning nullopt rather than a default
    /// is what keeps "statistic not supplied" distinct from "statistic is zero".
    std::optional<double>      numberMember(const std::string& name) const;
    std::optional<std::string> stringMember(const std::string& name) const;
    std::optional<bool>        boolMember(const std::string& name) const;
};

using JsonValuePtr = std::unique_ptr<JsonValue>;

/// Parse a complete JSON document.
///
/// Rejects trailing content after the top-level value, as RFC 8259 requires.
/// Errors carry a SourceLocation into the input text, so the caller can render
/// the same caret diagnostics the SQL front end produces.
Result<JsonValuePtr> parseJson(const std::string& text);

}  // namespace qpe
