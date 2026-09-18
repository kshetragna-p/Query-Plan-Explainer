#pragma once
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "expression.hpp"

namespace qpe {

/// One entry in the SELECT list: an expression plus an optional output alias.
///
/// `SELECT age + 1 AS next_age` -> { expression: BinaryOp(+), alias: "next_age" }
/// `SELECT *`                   -> { expression: Star,        alias: nullopt   }
struct SelectItem {
    ExprPtr                    expression;
    std::optional<std::string> alias;
    SourceLocation             location;
};

/// A table in FROM or JOIN: `users u`, `users AS u`, or bare `users`.
///
/// Table name and alias stay separate fields. The binder builds its scope map
/// from exactly these two, so it never has to parse anything.
struct TableRef {
    std::string                tableName;
    std::optional<std::string> alias;
    SourceLocation             location;

    /// The name this table is referred to by in expressions: the alias if one
    /// was given, otherwise the table name.
    const std::string& effectiveName() const {
        return alias.has_value() ? *alias : tableName;
    }
};

/// Join variants. Only Inner is accepted by the Milestone 2 parser; the others
/// exist so the enum does not have to change when Milestone 4 implements the
/// four-case outer-join pushdown table (Architecture Decision 20).
enum class JoinType { Inner, LeftOuter, RightOuter, FullOuter, Cross };

const char* toString(JoinType t);

/// A JOIN applied to the FROM chain.
///
/// We store joins as a flat list rather than a nested tree. The parser sees
/// `FROM a JOIN b ON .. JOIN c ON ..` as [b ON .., c ON ..] against a base
/// table `a`. Building the actual left-deep tree is the planner's job in
/// Milestone 3, which is where join *shape* starts to matter.
struct JoinClause {
    JoinType       type = JoinType::Inner;
    TableRef       table;         ///< the right-hand table being joined in
    ExprPtr        onCondition;   ///< required for inner joins in our subset
    SourceLocation location;
};

enum class SortDirection { Ascending, Descending };
const char* toString(SortDirection d);

struct OrderByItem {
    ExprPtr        expression;
    SortDirection  direction = SortDirection::Ascending;
    SourceLocation location;
};

/// The root of a parsed query.
///
/// This is *pure syntax*: a faithful record of what was written. Nothing here
/// has been validated. `qualifier` on a ColumnRef is still a raw string; no
/// table is known to exist. Milestone 3's binder turns this into a bound AST.
struct SelectStatement {
    std::vector<SelectItem>  selectList;
    /// True for `SELECT *`. The selectList is then empty.
    bool                     selectAll = false;

    std::optional<TableRef>  fromTable;   ///< our subset requires exactly one base table
    std::vector<JoinClause>  joins;

    ExprPtr                  whereClause;     ///< null when absent
    std::vector<ExprPtr>     groupBy;
    std::vector<OrderByItem> orderBy;
    std::optional<int64_t>   limit;

    SourceLocation           location;
};

using SelectStatementPtr = std::unique_ptr<SelectStatement>;

}  // namespace qpe
