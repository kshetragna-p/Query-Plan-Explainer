#include "lexer.hpp"

#include <cctype>
#include <utility>

namespace qpe {

namespace {
bool isIdentStart(char c) {
    return std::isalpha(static_cast<unsigned char>(c)) || c == '_';
}
bool isIdentPart(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}
bool isDigit(char c) {
    return c >= '0' && c <= '9';
}
}  // namespace

Lexer::Lexer(std::string source) : source_(std::move(source)) {}

char Lexer::peek(size_t ahead) const {
    const size_t i = pos_ + ahead;
    return (i < source_.size()) ? source_[i] : '\0';
}

char Lexer::advance() {
    if (atEnd()) return '\0';
    const char c = source_[pos_++];
    if (c == '\n') {
        line_++;
        column_ = 1;
    } else {
        column_++;
    }
    return c;
}

bool Lexer::match(char expected) {
    if (atEnd() || source_[pos_] != expected) return false;
    advance();
    return true;
}

void Lexer::skipWhitespaceAndComments() {
    for (;;) {
        const char c = peek();
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            advance();
        } else if (c == '-' && peek(1) == '-') {
            // Line comment: consume to end of line (but not the newline itself,
            // so the line counter is advanced by the normal whitespace path).
            while (!atEnd() && peek() != '\n') advance();
        } else if (c == '/' && peek(1) == '*') {
            const uint32_t startLine = line_, startCol = column_;
            const size_t   startOff  = pos_;
            advance();  // '/'
            advance();  // '*'
            bool closed = false;
            while (!atEnd()) {
                if (peek() == '*' && peek(1) == '/') {
                    advance();
                    advance();
                    closed = true;
                    break;
                }
                advance();
            }
            if (!closed) {
                addError("Unterminated block comment",
                         locationFrom(startOff, startLine, startCol),
                         "Add a closing '*/'.");
            }
        } else {
            return;
        }
    }
}

SourceLocation Lexer::locationFrom(size_t startOffset, uint32_t startLine,
                                   uint32_t startCol) const {
    return SourceLocation(startLine, startCol, static_cast<uint32_t>(startOffset),
                          static_cast<uint32_t>(pos_ - startOffset));
}

Token Lexer::makeToken(TokenKind kind, std::string text, size_t startOffset,
                       uint32_t startLine, uint32_t startCol) const {
    Token t;
    t.kind     = kind;
    t.text     = std::move(text);
    t.location = locationFrom(startOffset, startLine, startCol);
    return t;
}

void Lexer::addError(const std::string& message, const SourceLocation& loc,
                     const std::string& hint) {
    Diagnostic d;
    d.stage    = DiagnosticStage::Lexer;
    d.message  = message;
    d.location = loc;
    d.hint     = hint;
    errors_.push_back(std::move(d));
}

std::vector<Token> Lexer::tokenize() {
    std::vector<Token> tokens;
    for (;;) {
        Token t = nextToken();
        const bool end = t.isEnd();
        tokens.push_back(std::move(t));
        if (end) break;
    }
    return tokens;
}

Token Lexer::nextToken() {
    skipWhitespaceAndComments();

    const size_t   startOff  = pos_;
    const uint32_t startLine = line_;
    const uint32_t startCol  = column_;

    if (atEnd()) {
        return makeToken(TokenKind::EndOfInput, "", startOff, startLine, startCol);
    }

    const char c = peek();

    if (isIdentStart(c))  return scanIdentifierOrKeyword();
    if (c == '"')         return scanQuotedIdentifier();
    if (isDigit(c))       return scanNumber();
    // A '.' followed by a digit starts a float like `.5`. A bare '.' is the
    // qualified-name separator, handled by scanOperatorOrPunctuation.
    if (c == '.' && isDigit(peek(1))) return scanNumber();
    if (c == '\'')        return scanString();

    return scanOperatorOrPunctuation();
}

Token Lexer::scanIdentifierOrKeyword() {
    const size_t   startOff  = pos_;
    const uint32_t startLine = line_;
    const uint32_t startCol  = column_;

    while (!atEnd() && isIdentPart(peek())) advance();

    std::string text = source_.substr(startOff, pos_ - startOff);
    const Keyword kw = lookupKeyword(text);

    Token t = makeToken(kw == Keyword::None ? TokenKind::Identifier : TokenKind::Keyword,
                        std::move(text), startOff, startLine, startCol);
    t.keyword = kw;
    return t;
}

Token Lexer::scanQuotedIdentifier() {
    const size_t   startOff  = pos_;
    const uint32_t startLine = line_;
    const uint32_t startCol  = column_;

    advance();  // opening '"'
    std::string value;
    bool closed = false;

    while (!atEnd()) {
        const char c = peek();
        if (c == '"') {
            // "" inside a quoted identifier is an escaped double quote.
            if (peek(1) == '"') {
                advance();
                advance();
                value += '"';
                continue;
            }
            advance();
            closed = true;
            break;
        }
        if (c == '\n') break;  // identifiers do not span lines
        value += advance();
    }

    if (!closed) {
        Token t = makeToken(TokenKind::Invalid, "Unterminated quoted identifier",
                            startOff, startLine, startCol);
        addError("Unterminated quoted identifier", t.location,
                 "Add a closing double quote.");
        return t;
    }

    // Quoted identifiers are never keywords: "select" is a column named select.
    Token t = makeToken(TokenKind::Identifier, std::move(value), startOff, startLine, startCol);
    t.keyword = Keyword::None;
    return t;
}

Token Lexer::scanNumber() {
    const size_t   startOff  = pos_;
    const uint32_t startLine = line_;
    const uint32_t startCol  = column_;

    bool isFloat = false;

    while (!atEnd() && isDigit(peek())) advance();

    // Fractional part. Only consume the '.' if it is part of the number;
    // `1.5` is a float but in `t.col` the dot is a separator — that case never
    // reaches here because scanNumber is only entered on a leading digit or
    // on '.' followed by a digit.
    if (peek() == '.' && isDigit(peek(1))) {
        isFloat = true;
        advance();  // '.'
        while (!atEnd() && isDigit(peek())) advance();
    } else if (peek() == '.' && !isIdentStart(peek(1))) {
        // Trailing-dot form: `1.` is a valid SQL float.
        isFloat = true;
        advance();
    }

    // Exponent: e/E, optional sign, at least one digit.
    if (peek() == 'e' || peek() == 'E') {
        const size_t save     = pos_;
        const uint32_t savedL = line_, savedC = column_;
        advance();
        if (peek() == '+' || peek() == '-') advance();
        if (isDigit(peek())) {
            isFloat = true;
            while (!atEnd() && isDigit(peek())) advance();
        } else {
            // Not actually an exponent (e.g. `1east`): roll back.
            pos_    = save;
            line_   = savedL;
            column_ = savedC;
        }
    }

    // A number immediately followed by identifier characters is malformed:
    // `123abc` is not two tokens, it is a typo.
    if (!atEnd() && isIdentStart(peek())) {
        while (!atEnd() && isIdentPart(peek())) advance();
        Token t = makeToken(TokenKind::Invalid,
                            source_.substr(startOff, pos_ - startOff),
                            startOff, startLine, startCol);
        addError("Malformed number '" + t.text + "'", t.location,
                 "Numbers cannot be directly followed by letters.");
        return t;
    }

    return makeToken(isFloat ? TokenKind::Float : TokenKind::Integer,
                     source_.substr(startOff, pos_ - startOff),
                     startOff, startLine, startCol);
}

Token Lexer::scanString() {
    const size_t   startOff  = pos_;
    const uint32_t startLine = line_;
    const uint32_t startCol  = column_;

    advance();  // opening '\''
    std::string value;
    bool closed = false;

    while (!atEnd()) {
        const char c = peek();
        if (c == '\'') {
            // '' is the SQL-standard escape for a single quote.
            if (peek(1) == '\'') {
                advance();
                advance();
                value += '\'';
                continue;
            }
            advance();
            closed = true;
            break;
        }
        if (c == '\n') break;  // string literals do not span lines
        value += advance();
    }

    if (!closed) {
        Token t = makeToken(TokenKind::Invalid, "Unterminated string literal",
                            startOff, startLine, startCol);
        addError("Unterminated string literal", t.location,
                 "Add a closing single quote.");
        return t;
    }

    // NOTE: text holds the DECODED value, not the raw source spelling.
    return makeToken(TokenKind::String, std::move(value), startOff, startLine, startCol);
}

Token Lexer::scanOperatorOrPunctuation() {
    const size_t   startOff  = pos_;
    const uint32_t startLine = line_;
    const uint32_t startCol  = column_;

    const char c = advance();
    TokenKind kind = TokenKind::Operator;
    Symbol    sym  = Symbol::None;

    switch (c) {
        case '=': sym = Symbol::Equal; break;
        case '+': sym = Symbol::Plus; break;
        case '-': sym = Symbol::Minus; break;
        case '*': sym = Symbol::Star; break;
        case '/': sym = Symbol::Slash; break;
        case '%': sym = Symbol::Percent; break;

        case '!':
            if (match('=')) { sym = Symbol::NotEqual; }
            else {
                Token t = makeToken(TokenKind::Invalid, "!", startOff, startLine, startCol);
                addError("Unexpected character '!'", t.location,
                         "Did you mean '!=' ?");
                return t;
            }
            break;

        case '<':
            if (match('='))      sym = Symbol::LessEqual;
            else if (match('>')) sym = Symbol::NotEqual;  // SQL's <> is !=
            else                 sym = Symbol::Less;
            break;

        case '>':
            if (match('=')) sym = Symbol::GreaterEqual;
            else            sym = Symbol::Greater;
            break;

        case '(': kind = TokenKind::Punctuation; sym = Symbol::LeftParen; break;
        case ')': kind = TokenKind::Punctuation; sym = Symbol::RightParen; break;
        case ',': kind = TokenKind::Punctuation; sym = Symbol::Comma; break;
        case '.': kind = TokenKind::Punctuation; sym = Symbol::Dot; break;
        case ';': kind = TokenKind::Punctuation; sym = Symbol::Semicolon; break;

        default: {
            std::string ch(1, c);
            Token t = makeToken(TokenKind::Invalid, ch, startOff, startLine, startCol);
            addError("Unexpected character '" + ch + "'", t.location);
            return t;
        }
    }

    Token t = makeToken(kind, source_.substr(startOff, pos_ - startOff),
                        startOff, startLine, startCol);
    t.symbol = sym;
    return t;
}

}  // namespace qpe
