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
            // A window around the error rather than the whole line.
            //
            // A caret line is only useful if a human can see the caret. A generated or
            // pathological query can be one line of a hundred thousand characters —
            // nesting 50,000 parentheses produces exactly that — and printing all of it
            // buries the message, blows up the JSON a browser has to render, and puts
            // the caret somewhere nobody will scroll to. So the line is cropped to a
            // window around the offending column, with an ellipsis marking each side
            // that was cut.
            constexpr size_t kMaxLineLength = 160;
            constexpr size_t kContextBefore = 60;

            const uint32_t column = (location.column > 0) ? location.column - 1 : 0;
            std::string    shown = text;
            size_t         caretColumn = column;

            if (text.size() > kMaxLineLength) {
                const size_t start  = (column > kContextBefore) ? column - kContextBefore : 0;
                const size_t length = std::min(kMaxLineLength, text.size() - start);
                shown       = text.substr(start, length);
                caretColumn = column - start;
                if (start > 0) {
                    shown = "..." + shown;
                    caretColumn += 3;
                }
                if (start + length < text.size()) shown += "...";
            }

            out << "  " << shown << "\n";
            // Column is 1-based; indent by (column-1) plus the 2-space gutter. The
            // caret is clamped to the window: a span longer than what is shown would
            // run off the end and read as a second error.
            const size_t caretWidth =
                std::min<size_t>(std::max<uint32_t>(1, location.length),
                                 shown.size() > caretColumn ? shown.size() - caretColumn : 1);
            out << "  " << std::string(caretColumn, ' ') << std::string(caretWidth, '^')
                << "\n";
        }
    }

    if (!hint.empty()) out << "hint: " << hint << "\n";
    return out.str();
}

}  // namespace qpe
