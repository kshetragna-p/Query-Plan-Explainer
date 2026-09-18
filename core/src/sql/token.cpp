#include "token.hpp"

#include <algorithm>
#include <unordered_map>

namespace qpe {

const char* toString(TokenKind k) {
    switch (k) {
        case TokenKind::Identifier:  return "Identifier";
        case TokenKind::Keyword:     return "Keyword";
        case TokenKind::Integer:     return "Integer";
        case TokenKind::Float:       return "Float";
        case TokenKind::String:      return "String";
        case TokenKind::Operator:    return "Operator";
        case TokenKind::Punctuation: return "Punctuation";
        case TokenKind::EndOfInput:  return "EndOfInput";
        case TokenKind::Invalid:     return "Invalid";
    }
    return "Unknown";
}

const char* toString(Keyword k) {
    switch (k) {
        case Keyword::None:   return "";
        case Keyword::Select: return "SELECT";
        case Keyword::From:   return "FROM";
        case Keyword::Where:  return "WHERE";
        case Keyword::Join:   return "JOIN";
        case Keyword::Inner:  return "INNER";
        case Keyword::On:     return "ON";
        case Keyword::As:     return "AS";
        case Keyword::Group:  return "GROUP";
        case Keyword::By:     return "BY";
        case Keyword::Order:  return "ORDER";
        case Keyword::Limit:  return "LIMIT";
        case Keyword::Asc:    return "ASC";
        case Keyword::Desc:   return "DESC";
        case Keyword::And:    return "AND";
        case Keyword::Or:     return "OR";
        case Keyword::Not:    return "NOT";
        case Keyword::True:   return "TRUE";
        case Keyword::False:  return "FALSE";
        case Keyword::Null:   return "NULL";
    }
    return "";
}

const char* toString(Symbol s) {
    switch (s) {
        case Symbol::None:         return "";
        case Symbol::Equal:        return "=";
        case Symbol::NotEqual:     return "!=";
        case Symbol::Less:         return "<";
        case Symbol::Greater:      return ">";
        case Symbol::LessEqual:    return "<=";
        case Symbol::GreaterEqual: return ">=";
        case Symbol::Plus:         return "+";
        case Symbol::Minus:        return "-";
        case Symbol::Star:         return "*";
        case Symbol::Slash:        return "/";
        case Symbol::Percent:      return "%";
        case Symbol::LeftParen:    return "(";
        case Symbol::RightParen:   return ")";
        case Symbol::Comma:        return ",";
        case Symbol::Dot:          return ".";
        case Symbol::Semicolon:    return ";";
    }
    return "";
}

std::string describe(const Token& t) {
    switch (t.kind) {
        case TokenKind::Keyword:     return std::string("keyword ") + toString(t.keyword);
        case TokenKind::Identifier:  return "identifier '" + t.text + "'";
        case TokenKind::Integer:     return "integer " + t.text;
        case TokenKind::Float:       return "number " + t.text;
        case TokenKind::String:      return "string literal '" + t.text + "'";
        case TokenKind::Operator:    return std::string("operator '") + toString(t.symbol) + "'";
        case TokenKind::Punctuation: return std::string("'") + toString(t.symbol) + "'";
        case TokenKind::EndOfInput:  return "end of input";
        case TokenKind::Invalid:     return "invalid token";
    }
    return "unknown token";
}

Keyword lookupKeyword(const std::string& identifier) {
    // Static table built once. Keywords are matched case-insensitively
    // (SQL standard), so we upper-case the probe.
    static const std::unordered_map<std::string, Keyword> table = {
        {"SELECT", Keyword::Select}, {"FROM",  Keyword::From},
        {"WHERE",  Keyword::Where},  {"JOIN",  Keyword::Join},
        {"INNER",  Keyword::Inner},  {"ON",    Keyword::On},
        {"AS",     Keyword::As},     {"GROUP", Keyword::Group},
        {"BY",     Keyword::By},     {"ORDER", Keyword::Order},
        {"LIMIT",  Keyword::Limit},  {"ASC",   Keyword::Asc},
        {"DESC",   Keyword::Desc},   {"AND",   Keyword::And},
        {"OR",     Keyword::Or},     {"NOT",   Keyword::Not},
        {"TRUE",   Keyword::True},   {"FALSE", Keyword::False},
        {"NULL",   Keyword::Null},
    };

    std::string upper;
    upper.reserve(identifier.size());
    for (char c : identifier) {
        upper += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    auto it = table.find(upper);
    return (it == table.end()) ? Keyword::None : it->second;
}

}  // namespace qpe
