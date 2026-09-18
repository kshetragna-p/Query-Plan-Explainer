#pragma once
#include <string>
#include <vector>

#include "../common/diagnostic.hpp"
#include "token.hpp"

namespace qpe {

/// SQL tokenizer: character stream -> token stream.
///
/// Design constraints (Architecture, Section 2.2):
///  - Deterministic, single pass, at most one character of lookahead.
///  - Context-free: it does NOT know that the `u` in `FROM users u` is an alias.
///    That is the parser's job. Keeping the lexer context-free is what keeps it small.
///  - Never throws. Invalid input produces an Invalid token AND a Diagnostic,
///    then lexing continues so we can report several problems per run.
///
/// Usage:
///     Lexer lexer(sql);
///     std::vector<Token> tokens = lexer.tokenize();
///     if (lexer.hasErrors()) { ... lexer.errors() ... }
class Lexer {
public:
    explicit Lexer(std::string source);

    /// Tokenize the whole input. The final token is always EndOfInput.
    std::vector<Token> tokenize();

    bool hasErrors() const { return !errors_.empty(); }
    const Diagnostics& errors() const { return errors_; }
    const std::string& source() const { return source_; }

private:
    // --- character-level helpers ---
    bool   atEnd() const { return pos_ >= source_.size(); }
    char   peek(size_t ahead = 0) const;
    char   advance();
    bool   match(char expected);        ///< consume if next char == expected
    void   skipWhitespaceAndComments();

    // --- token scanners ---
    Token  nextToken();
    Token  scanIdentifierOrKeyword();
    Token  scanQuotedIdentifier();
    Token  scanNumber();
    Token  scanString();
    Token  scanOperatorOrPunctuation();

    // --- bookkeeping ---
    SourceLocation locationFrom(size_t startOffset, uint32_t startLine, uint32_t startCol) const;
    Token makeToken(TokenKind kind, std::string text, size_t startOffset,
                    uint32_t startLine, uint32_t startCol) const;
    void  addError(const std::string& message, const SourceLocation& loc,
                   const std::string& hint = "");

    std::string source_;
    size_t      pos_    = 0;
    uint32_t    line_   = 1;
    uint32_t    column_ = 1;
    Diagnostics errors_;
};

}  // namespace qpe
