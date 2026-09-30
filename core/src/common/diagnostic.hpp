#pragma once
#include <string>
#include <vector>

#include "source_location.hpp"

namespace qpe {

/// Which pipeline stage produced a diagnostic. Lets the frontend show
/// "your SQL failed at parsing" vs "at binding" without string matching.
enum class DiagnosticStage { Lexer, Parser, Binder, Planner, Optimizer, Statistics };

inline const char* toString(DiagnosticStage s) {
    switch (s) {
        case DiagnosticStage::Lexer:     return "lexer";
        case DiagnosticStage::Parser:    return "parser";
        case DiagnosticStage::Binder:    return "binder";
        case DiagnosticStage::Planner:   return "planner";
        case DiagnosticStage::Optimizer: return "optimizer";
        case DiagnosticStage::Statistics: return "statistics";
    }
    return "unknown";
}

/// A single error, carrying enough structure that the UI can render a caret
/// and the CLI can print a readable message.
///
/// `expected` and `found` are kept as separate fields rather than being baked
/// into `message`, so the frontend can format them differently if it wants.
struct Diagnostic {
    DiagnosticStage stage = DiagnosticStage::Parser;
    std::string     message;
    SourceLocation  location;
    std::string     expected;  ///< what the parser wanted, e.g. "an expression"
    std::string     found;     ///< what it actually saw, e.g. "keyword FROM"
    std::string     hint;      ///< optional actionable suggestion

    /// Render with a caret under the offending span:
    ///
    ///   Parse error at line 1, column 8:
    ///   Expected an expression after SELECT, but found keyword FROM.
    ///     SELECT FROM users;
    ///            ^^^^
    std::string format(const std::string& source, bool withCaret = true) const;
};

using Diagnostics = std::vector<Diagnostic>;

}  // namespace qpe
