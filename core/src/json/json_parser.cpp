#include "json_value.hpp"

#include <cctype>
#include <cstdlib>

namespace qpe {

// ---------------------------------------------------------------- accessors --

const JsonValue* JsonValue::member(const std::string& name) const {
    if (kind != Kind::Object) return nullptr;
    auto it = objectMembers.find(name);
    return it == objectMembers.end() ? nullptr : it->second.get();
}

std::optional<double> JsonValue::numberMember(const std::string& name) const {
    const JsonValue* m = member(name);
    if (!m || !m->isNumber()) return std::nullopt;
    return m->numberValue;
}

std::optional<std::string> JsonValue::stringMember(const std::string& name) const {
    const JsonValue* m = member(name);
    if (!m || !m->isString()) return std::nullopt;
    return m->stringValue;
}

std::optional<bool> JsonValue::boolMember(const std::string& name) const {
    const JsonValue* m = member(name);
    if (!m || !m->isBool()) return std::nullopt;
    return m->boolValue;
}

// ------------------------------------------------------------------ parser ---

namespace {

/// Recursive-descent JSON parser.
///
/// The same shape as the SQL parser (Milestone 2): a cursor over the input, one
/// function per grammar production, and every failure reported as a Diagnostic
/// with a SourceLocation rather than thrown. Nesting depth is capped, because
/// this parser reads a file the user supplies and unbounded recursion on
/// attacker-shaped input is how a recursive-descent parser overflows its stack.
class Parser {
public:
    explicit Parser(const std::string& text) : src_(text) {}

    Result<JsonValuePtr> parseDocument() {
        skipWhitespace();
        Result<JsonValuePtr> v = parseValue(0);
        if (!v.ok()) return v;
        skipWhitespace();
        if (pos_ < src_.size()) {
            return Result<JsonValuePtr>::failure(
                error("Unexpected content after the end of the JSON document.",
                      "end of input", describeCurrent()));
        }
        return v;
    }

private:
    /// Nesting depth cap.
    ///
    /// The cap exists because this parser reads files the user supplies (a statistics
    /// document) and output a server sends (EXPLAIN's JSON), and unbounded recursion on
    /// attacker-shaped input is how a recursive-descent parser overflows its stack.
    ///
    /// 256 rather than a tighter figure, because the engine's OWN output can nest deeply:
    /// a `WHERE` clause with 200 conjuncts serializes as a 200-level `left`/`right` chain,
    /// and at 64 the engine produced JSON its own parser then refused to read. That
    /// asymmetry was invisible until a test round-tripped a deeply nested query, and it
    /// matters because anything that re-reads our output — a test, a cache, a server
    /// forwarding a response — would hit it.
    ///
    /// The cost of 256 is bounded: each level is three or four small frames, so the worst
    /// case is a few hundred kilobytes of stack, well inside both the native default and
    /// the 5 MiB the WebAssembly module is linked with.
    static constexpr int kMaxDepth = 256;

    const std::string& src_;
    size_t pos_    = 0;
    size_t line_   = 1;
    size_t column_ = 1;

    // --- cursor -------------------------------------------------------------

    bool atEnd() const { return pos_ >= src_.size(); }
    char peek() const { return atEnd() ? '\0' : src_[pos_]; }

    void advance() {
        if (atEnd()) return;
        if (src_[pos_] == '\n') {
            line_++;
            column_ = 1;
        } else {
            column_++;
        }
        pos_++;
    }

    void skipWhitespace() {
        while (!atEnd()) {
            const char c = src_[pos_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                advance();
            } else {
                break;
            }
        }
    }

    SourceLocation here(size_t length = 1) const {
        SourceLocation loc;
        loc.line   = static_cast<uint32_t>(line_);
        loc.column = static_cast<uint32_t>(column_);
        loc.offset = static_cast<uint32_t>(pos_);
        loc.length = static_cast<uint32_t>(length);
        return loc;
    }

    std::string describeCurrent() const {
        if (atEnd()) return "end of input";
        return std::string("'") + src_[pos_] + "'";
    }

    Diagnostic error(const std::string& message, const std::string& expected,
                     const std::string& found) const {
        Diagnostic d;
        d.stage    = DiagnosticStage::Statistics;
        d.message  = message;
        d.location = here();
        d.expected = expected;
        d.found    = found;
        return d;
    }

    // --- productions --------------------------------------------------------

    Result<JsonValuePtr> parseValue(int depth) {
        if (depth > kMaxDepth) {
            return Result<JsonValuePtr>::failure(
                error("JSON nesting is too deep (limit " + std::to_string(kMaxDepth) +
                          "). Deeply nested input would overflow the parser's stack.",
                      "a shallower document", "deeper nesting"));
        }
        skipWhitespace();
        if (atEnd()) {
            return Result<JsonValuePtr>::failure(
                error("Unexpected end of input; a JSON value was expected.", "a value",
                      "end of input"));
        }
        switch (peek()) {
            case '{': return parseObject(depth);
            case '[': return parseArray(depth);
            case '"': return parseString();
            case 't': return parseKeyword("true");
            case 'f': return parseKeyword("false");
            case 'n': return parseKeyword("null");
            default:  return parseNumber();
        }
    }

    Result<JsonValuePtr> parseObject(int depth) {
        auto node = std::make_unique<JsonValue>(JsonValue::Kind::Object);
        advance();  // '{'
        skipWhitespace();
        if (peek() == '}') {
            advance();
            return Result<JsonValuePtr>::success(std::move(node));
        }
        for (;;) {
            skipWhitespace();
            if (peek() != '"') {
                return Result<JsonValuePtr>::failure(
                    error("Object keys must be quoted strings.", "a quoted key",
                          describeCurrent()));
            }
            Result<JsonValuePtr> keyNode = parseString();
            if (!keyNode.ok()) return keyNode;
            const std::string key = (*keyNode)->stringValue;

            skipWhitespace();
            if (peek() != ':') {
                return Result<JsonValuePtr>::failure(
                    error("Expected ':' after the object key '" + key + "'.", "':'",
                          describeCurrent()));
            }
            advance();  // ':'

            Result<JsonValuePtr> value = parseValue(depth + 1);
            if (!value.ok()) return value;
            // A duplicate key overwrites; RFC 8259 leaves this to the
            // implementation, and last-wins is the least surprising choice.
            node->objectMembers[key] = value.release();

            skipWhitespace();
            if (peek() == ',') {
                advance();
                continue;
            }
            if (peek() == '}') {
                advance();
                return Result<JsonValuePtr>::success(std::move(node));
            }
            return Result<JsonValuePtr>::failure(
                error("Expected ',' or '}' in object.", "',' or '}'", describeCurrent()));
        }
    }

    Result<JsonValuePtr> parseArray(int depth) {
        auto node = std::make_unique<JsonValue>(JsonValue::Kind::Array);
        advance();  // '['
        skipWhitespace();
        if (peek() == ']') {
            advance();
            return Result<JsonValuePtr>::success(std::move(node));
        }
        for (;;) {
            Result<JsonValuePtr> value = parseValue(depth + 1);
            if (!value.ok()) return value;
            node->arrayItems.push_back(value.release());

            skipWhitespace();
            if (peek() == ',') {
                advance();
                continue;
            }
            if (peek() == ']') {
                advance();
                return Result<JsonValuePtr>::success(std::move(node));
            }
            return Result<JsonValuePtr>::failure(
                error("Expected ',' or ']' in array.", "',' or ']'", describeCurrent()));
        }
    }

    Result<JsonValuePtr> parseString() {
        advance();  // opening quote
        auto node = std::make_unique<JsonValue>(JsonValue::Kind::String);
        std::string out;
        for (;;) {
            if (atEnd()) {
                return Result<JsonValuePtr>::failure(
                    error("Unterminated string literal.", "a closing '\"'", "end of input"));
            }
            const char c = peek();
            if (c == '"') {
                advance();
                node->stringValue = std::move(out);
                return Result<JsonValuePtr>::success(std::move(node));
            }
            if (c == '\\') {
                advance();
                if (atEnd()) {
                    return Result<JsonValuePtr>::failure(
                        error("Unterminated escape sequence.", "an escape character",
                              "end of input"));
                }
                const char esc = peek();
                advance();
                switch (esc) {
                    case '"':  out += '"';  break;
                    case '\\': out += '\\'; break;
                    case '/':  out += '/';  break;
                    case 'b':  out += '\b'; break;
                    case 'f':  out += '\f'; break;
                    case 'n':  out += '\n'; break;
                    case 'r':  out += '\r'; break;
                    case 't':  out += '\t'; break;
                    case 'u': {
                        // \uXXXX. We accept it and encode the code point as UTF-8.
                        // Surrogate pairs are not combined: statistics files carry
                        // table and column names, so this path is vanishingly rare
                        // and silently mis-combining would be worse than leaving
                        // each half as its own replacement-safe sequence.
                        uint32_t cp = 0;
                        for (int i = 0; i < 4; ++i) {
                            if (atEnd() || !std::isxdigit(static_cast<unsigned char>(peek()))) {
                                return Result<JsonValuePtr>::failure(
                                    error("A \\u escape needs exactly four hex digits.",
                                          "a hex digit", describeCurrent()));
                            }
                            const char h = peek();
                            advance();
                            cp = cp * 16 + static_cast<uint32_t>(
                                               std::isdigit(static_cast<unsigned char>(h))
                                                   ? h - '0'
                                                   : (std::tolower(h) - 'a' + 10));
                        }
                        appendUtf8(out, cp);
                        break;
                    }
                    default:
                        return Result<JsonValuePtr>::failure(
                            error(std::string("Unknown escape sequence '\\") + esc + "'.",
                                  "a valid escape", std::string("'\\") + esc + "'"));
                }
                continue;
            }
            out += c;
            advance();
        }
    }

    static void appendUtf8(std::string& out, uint32_t cp) {
        if (cp < 0x80) {
            out += static_cast<char>(cp);
        } else if (cp < 0x800) {
            out += static_cast<char>(0xC0 | (cp >> 6));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            out += static_cast<char>(0xE0 | (cp >> 12));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        }
    }

    Result<JsonValuePtr> parseNumber() {
        const size_t start = pos_;
        if (peek() == '-' || peek() == '+') advance();
        bool digits = false;
        while (!atEnd() && std::isdigit(static_cast<unsigned char>(peek()))) {
            advance();
            digits = true;
        }
        if (peek() == '.') {
            advance();
            while (!atEnd() && std::isdigit(static_cast<unsigned char>(peek()))) {
                advance();
                digits = true;
            }
        }
        if (peek() == 'e' || peek() == 'E') {
            advance();
            if (peek() == '-' || peek() == '+') advance();
            while (!atEnd() && std::isdigit(static_cast<unsigned char>(peek()))) advance();
        }
        if (!digits) {
            return Result<JsonValuePtr>::failure(
                error("Expected a JSON value.", "a value", describeCurrent()));
        }
        auto node = std::make_unique<JsonValue>(JsonValue::Kind::Number);
        node->numberValue = std::strtod(src_.substr(start, pos_ - start).c_str(), nullptr);
        return Result<JsonValuePtr>::success(std::move(node));
    }

    Result<JsonValuePtr> parseKeyword(const std::string& word) {
        if (src_.compare(pos_, word.size(), word) != 0) {
            return Result<JsonValuePtr>::failure(
                error("Expected '" + word + "'.", word, describeCurrent()));
        }
        for (size_t i = 0; i < word.size(); ++i) advance();
        if (word == "null") return Result<JsonValuePtr>::success(
            std::make_unique<JsonValue>(JsonValue::Kind::Null));
        auto node = std::make_unique<JsonValue>(JsonValue::Kind::Bool);
        node->boolValue = (word == "true");
        return Result<JsonValuePtr>::success(std::move(node));
    }
};

}  // namespace

Result<JsonValuePtr> parseJson(const std::string& text) {
    Parser p(text);
    return p.parseDocument();
}

}  // namespace qpe
