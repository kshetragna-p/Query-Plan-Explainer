#pragma once
#include <cstdint>
#include <string>

namespace qpe {

/// A half-open span of source text: [offset, offset+length).
///
/// `line` and `column` are 1-based because humans read error messages.
/// `offset` and `length` are 0-based byte indices into the original SQL string,
/// which is what a caret renderer needs.
///
/// Every Token and every AST node carries one. Retrofitting source locations
/// later means touching every construction site, so they exist from line one.
struct SourceLocation {
    uint32_t line   = 1;
    uint32_t column = 1;
    uint32_t offset = 0;
    uint32_t length = 0;

    SourceLocation() = default;
    SourceLocation(uint32_t l, uint32_t c, uint32_t o, uint32_t len)
        : line(l), column(c), offset(o), length(len) {}

    /// Span covering both locations. Used to give a composite expression
    /// (e.g. `a + b`) a location covering its whole extent.
    static SourceLocation merge(const SourceLocation& a, const SourceLocation& b) {
        // Choose the earlier start, then extend to the later end.
        const SourceLocation& start = (a.offset <= b.offset) ? a : b;
        const uint32_t endA = a.offset + a.length;
        const uint32_t endB = b.offset + b.length;
        const uint32_t end  = (endA >= endB) ? endA : endB;
        SourceLocation out = start;
        out.length = (end > start.offset) ? (end - start.offset) : 0;
        return out;
    }

    std::string toString() const {
        return "line " + std::to_string(line) + ", column " + std::to_string(column);
    }
};

}  // namespace qpe
