#pragma once
#include <string>

#include "../common/source_location.hpp"

namespace qpe {

/// Broad lexical category. The parser switches on this first.
enum class TokenKind {
    Identifier,   ///< users, user_id, u, "quoted ident"
    Keyword,      ///< SELECT, FROM, ... (see Keyword below)
    Integer,      ///< 123
    Float,        ///< 42.5, 1e5
    String,       ///< 'hello'
    Operator,     ///< = != <> < > <= >= + - * / %
    Punctuation,  ///< ( ) , . ;
    EndOfInput,
    Invalid       ///< lexing error; carries a message in `text`
};

/// Reserved words. `None` means the token is not a keyword.
///
/// Keeping this a separate enum (rather than folding keywords into TokenKind)
/// means the parser can ask "is this token the keyword FROM?" in one comparison
/// instead of a string compare on every check.
enum class Keyword {
    None,
    Select, From, Where, Join, Inner, On, As,
    Group, By, Order, Limit, Asc, Desc,
    And, Or, Not,
    True, False, Null
};

/// Specific operator/punctuation symbol. Same rationale as Keyword: the parser
/// compares an enum, not a string.
enum class Symbol {
    None,
    Equal, NotEqual, Less, Greater, LessEqual, GreaterEqual,
    Plus, Minus, Star, Slash, Percent,
    LeftParen, RightParen, Comma, Dot, Semicolon
};

struct Token {
    TokenKind      kind    = TokenKind::EndOfInput;
    Keyword        keyword = Keyword::None;
    Symbol         symbol  = Symbol::None;

    /// The token's text. For strings this is the *decoded* value (quotes removed,
    /// '' unescaped); for everything else it is the text exactly as written.
    std::string    text;

    SourceLocation location;

    bool isKeyword(Keyword k) const { return kind == TokenKind::Keyword && keyword == k; }
    bool isSymbol(Symbol s) const {
        return (kind == TokenKind::Operator || kind == TokenKind::Punctuation) && symbol == s;
    }
    bool isEnd() const { return kind == TokenKind::EndOfInput; }
};

const char* toString(TokenKind k);
const char* toString(Keyword k);
const char* toString(Symbol s);

/// Human-readable description of a token for error messages, e.g.
/// `keyword FROM`, `identifier 'users'`, `end of input`.
std::string describe(const Token& t);

/// Case-insensitive keyword lookup. Returns Keyword::None if not reserved.
Keyword lookupKeyword(const std::string& identifier);

}  // namespace qpe
