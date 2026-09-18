#include "json_writer.hpp"

#include <cassert>
#include <cmath>
#include <cstdio>

namespace qpe {

std::string JsonWriter::escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b";  break;
            case '\f': out += "\\f";  break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (c < 0x20) {
                    // Control characters must be \u-escaped.
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    // Bytes >= 0x20 pass through, including UTF-8 continuation
                    // bytes. We never split a multi-byte sequence because we
                    // copy byte-for-byte.
                    out += static_cast<char>(c);
                }
        }
    }
    return out;
}

void JsonWriter::newlineAndIndent() {
    if (!pretty_) return;
    out_ += '\n';
    out_.append(static_cast<size_t>(depth_) * 2, ' ');
}

void JsonWriter::prepareValueSlot() {
    if (expectingValue_) {
        // A key was just written; the colon is already emitted.
        expectingValue_ = false;
        return;
    }
    if (!hasEntry_.empty()) {
        if (hasEntry_.back()) out_ += ',';
        hasEntry_.back() = true;
        newlineAndIndent();
    }
}

void JsonWriter::beginObject() {
    prepareValueSlot();
    out_ += '{';
    depth_++;
    isObject_.push_back(true);
    hasEntry_.push_back(false);
}

void JsonWriter::endObject() {
    assert(!isObject_.empty() && isObject_.back() && "endObject without beginObject");
    const bool had = hasEntry_.back();
    isObject_.pop_back();
    hasEntry_.pop_back();
    depth_--;
    if (had) newlineAndIndent();
    out_ += '}';
}

void JsonWriter::beginArray() {
    prepareValueSlot();
    out_ += '[';
    depth_++;
    isObject_.push_back(false);
    hasEntry_.push_back(false);
}

void JsonWriter::endArray() {
    assert(!isObject_.empty() && !isObject_.back() && "endArray without beginArray");
    const bool had = hasEntry_.back();
    isObject_.pop_back();
    hasEntry_.pop_back();
    depth_--;
    if (had) newlineAndIndent();
    out_ += ']';
}

void JsonWriter::key(const std::string& k) {
    assert(!isObject_.empty() && isObject_.back() && "key() outside an object");
    if (hasEntry_.back()) out_ += ',';
    hasEntry_.back() = true;
    newlineAndIndent();
    out_ += '"';
    out_ += escape(k);
    out_ += "\":";
    if (pretty_) out_ += ' ';
    expectingValue_ = true;
}

void JsonWriter::value(const std::string& v) {
    prepareValueSlot();
    out_ += '"';
    out_ += escape(v);
    out_ += '"';
}

void JsonWriter::value(int64_t v) {
    prepareValueSlot();
    out_ += std::to_string(v);
}

void JsonWriter::value(double v) {
    prepareValueSlot();
    if (std::isnan(v) || std::isinf(v)) {
        // JSON has no NaN/Infinity. Emitting null keeps the document valid.
        out_ += "null";
        return;
    }
    // %.17g round-trips an IEEE754 double exactly.
    char buf[40];
    std::snprintf(buf, sizeof(buf), "%.17g", v);
    out_ += buf;
}

void JsonWriter::value(bool v) {
    prepareValueSlot();
    out_ += v ? "true" : "false";
}

void JsonWriter::nullValue() {
    prepareValueSlot();
    out_ += "null";
}

}  // namespace qpe
