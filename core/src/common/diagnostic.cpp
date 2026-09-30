#include "diagnostic.hpp"

#include <algorithm>
#include <sstream>

namespace qpe {

namespace {

/// Extract the 1-based `line`th line of `source`, without its newline.
std::string extractLine(const std::string& source, uint32_t line) {
    uint32_t current = 1;
    size_t   start   = 0;
    for (size_t i = 0; i <= source.size(); ++i) {
        if (i == source.size() || source[i] == '\n') {
            if (current == line) {
                return source.substr(start, i - start);
            }
            current++;
            start = i + 1;
        }
    }
    return {};
}

}  // namespace

std::string Diagnostic::format(const std::string& source, bool withCaret) const {
    std::ostringstream out;

    // Capitalized stage name for the header, e.g. "Parse error".
    std::string stageWord;
    switch (stage) {
        case DiagnosticStage::Lexer:     stageWord = "Lex error";      break;
        case DiagnosticStage::Parser:    stageWord = "Parse error";    break;
        case DiagnosticStage::Binder:    stageWord = "Binding error";  break;
        case DiagnosticStage::Planner:   stageWord = "Planning error"; break;
        case DiagnosticStage::Optimizer: stageWord = "Optimizer error";break;
        case DiagnosticStage::Statistics: stageWord = "Statistics error"; break;
    }

    out << stageWord << " at " << location.toString() << ":\n";
    out << message;
    if (message.empty() || message.back() != '.') out << ".";
    out << "\n";

    if (withCaret) {
        const std::string text = extractLine(source, location.line);
        if (!text.empty()) {
            out << "  " << text << "\n";
            // Column is 1-based; indent by (column-1) plus the 2-space gutter.
            const uint32_t pad = (location.column > 0) ? location.column - 1 : 0;
            out << "  " << std::string(pad, ' ')
                << std::string(std::max<uint32_t>(1, location.length), '^') << "\n";
        }
    }

    if (!hint.empty()) out << "hint: " << hint << "\n";
    return out.str();
}

}  // namespace qpe
