#pragma once
#include <string>

#include "ast.hpp"

namespace qpe {

/// Renders an AST as an indented tree for humans.
///
/// This is a *free function over the AST*, not a method on the nodes. The AST
/// knows nothing about how it is displayed — same separation as JSON
/// serialization (Architecture, Section 2.2, `json/` isolation rationale).
///
/// Example output:
///
///   SelectStatement
///   ├── SelectList
///   │   └── SelectItem
///   │       └── ColumnRef(u.name)
///   ├── From
///   │   └── Table(users AS u)
///   └── Where
///       └── BinaryExpression(>)
///           ├── ColumnRef(u.age)
///           └── Literal(Integer, 20)
std::string printAst(const SelectStatement& stmt);

/// Render a single expression subtree (used by tests and by the CLI).
std::string printExpression(const Expression& expr);

/// One-line infix rendering, e.g. `(u.id = o.user_id)`. Useful in plan node
/// labels later, and much easier to eyeball in tests than a tree.
std::string expressionToSql(const Expression& expr);

}  // namespace qpe
