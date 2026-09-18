#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace qpe {

/// Minimal streaming JSON writer.
///
/// Why hand-written (Architecture, Section 7): the engine only ever *emits*
/// JSON. A correct writer is ~150 lines; nlohmann/json is a 25k-line header
/// that slows compiles and inflates the eventual WASM binary. Architecture
/// Decision 16 says core/ depends on the standard library and nothing else.
///
/// The writer tracks nesting so it can insert commas correctly, and asserts
/// on misuse in debug builds (e.g. key() outside an object).
class JsonWriter {
public:
    explicit JsonWriter(bool pretty = false) : pretty_(pretty) {}

    void beginObject();
    void endObject();
    void beginArray();
    void endArray();

    /// Write an object key. Must be inside an object.
    void key(const std::string& k);

    void value(const std::string& v);
    void value(const char* v) { value(std::string(v)); }
    void value(int64_t v);
    void value(int v) { value(static_cast<int64_t>(v)); }
    void value(double v);
    void value(bool v);
    void nullValue();

    /// Convenience: key + value in one call.
    template <typename T>
    void field(const std::string& k, const T& v) { key(k); value(v); }

    std::string str() const { return out_; }

    /// Escape a string per RFC 8259. Exposed for testing.
    static std::string escape(const std::string& s);

private:
    void prepareValueSlot();
    void newlineAndIndent();

    std::string       out_;
    bool              pretty_ = false;
    int               depth_  = 0;
    // For each nesting level: is it an object (vs array), and has an entry been
    // written yet (so we know whether a comma is needed)?
    std::vector<bool> isObject_;
    std::vector<bool> hasEntry_;
    bool              expectingValue_ = false;  // a key() was just written
};

}  // namespace qpe
