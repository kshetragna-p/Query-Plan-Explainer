#pragma once
#include <string>
#include <vector>

#include "../ast/ast.hpp"
#include "../common/diagnostic.hpp"
#include "../sql/token.hpp"
#include "json_writer.hpp"

namespace qpe {

/// JSON serialization for lexer/parser output.
///
/// These are FREE FUNCTIONS, deliberately. No AST node has a `toJson()` method
/// and no AST header includes a JSON header. The AST does not know the wire
/// format exists, so changing the format touches only this file — which is the
/// concrete mechanism behind "the frontend never sees C++ internals"
/// (Architecture Decision 14).
void serializeToken(JsonWriter& w, const Token& t);
void serializeTokens(JsonWriter& w, const std::vector<Token>& tokens);
void serializeExpression(JsonWriter& w, const Expression& e);
void serializeSelectStatement(JsonWriter& w, const SelectStatement& stmt);
void serializeDiagnostic(JsonWriter& w, const Diagnostic& d);
void serializeDiagnostics(JsonWriter& w, const Diagnostics& diags);

/// Convenience wrappers returning a complete document.
std::string tokensToJson(const std::vector<Token>& tokens, bool pretty = true);
std::string astToJson(const SelectStatement& stmt, bool pretty = true);

}  // namespace qpe
