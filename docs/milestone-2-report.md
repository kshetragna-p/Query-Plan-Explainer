# Milestone 2 — Completion Record

**Status:** Complete. 122/122 tests passing. Committed as `c2e5a5f`.
**Date:** 2026-09-18

> Note: Milestone 1 had been designed but never built, so its foundation
> (CMake skeleton, `common/`, JSON writer, `docs/sql-subset.md`) was built
> as part of this milestone.

## Pipeline stage reached

```
SQL text ──▶ Lexer ──▶ Tokens ──▶ Parser ──▶ AST ──▶ { tree printer, JSON }
```

Next: Milestone 3 (binder + logical planner).

## Files created

| Path | Purpose |
|---|---|
| `CMakeLists.txt`, `core/`, `cli/`, `tests/CMakeLists.txt` | Build system, `-Werror=switch` |
| `core/src/common/source_location.hpp` | `{line, column, offset, length}` |
| `core/src/common/diagnostic.{hpp,cpp}` | Structured errors + caret rendering |
| `core/src/common/result.hpp` | `Result<T>` — no exceptions (Decision 3) |
| `core/src/sql/token.{hpp,cpp}` | `TokenKind`, `Keyword`, `Symbol` enums |
| `core/src/sql/lexer.{hpp,cpp}` | Tokenizer, 351 lines |
| `core/src/sql/parser.{hpp,cpp}` | Recursive descent + Pratt, 553 lines |
| `core/src/ast/expression.{hpp,cpp}` | Tagged-union expression node |
| `core/src/ast/ast.{hpp,cpp}` | `SelectStatement` and clause structs |
| `core/src/ast/ast_printer.{hpp,cpp}` | Tree printer + `expressionToSql` |
| `core/src/json/json_writer.{hpp,cpp}` | Hand-written JSON writer |
| `core/src/json/serialize_ast.{hpp,cpp}` | AST → JSON, free functions |
| `cli/main.cpp` | `qpe` CLI |
| `docs/sql-subset.md` | **Frozen grammar** (EBNF) |
| `README.md` | Build, usage, architecture notes |

~2,700 lines of engine + CLI, ~1,160 lines of tests.

## Architecture decisions honored

| Decision | How |
|---|---|
| 3 — no exceptions across WASM boundary | `Result<T>` + `Diagnostic` everywhere |
| 8 — tagged unions, not virtual hierarchy | `ExprKind` enum + switch, `-Werror=switch` |
| 11 — SQL subset frozen | `docs/sql-subset.md` written *before* the parser |
| 14 — frontend never sees C++ internals | JSON serialization is free functions in `json/` |
| 16 — `core/` depends on stdlib only | No JSON library, no Boost; gtest confined to `tests/` |
| 22 — milestone ends building and passing | Clean build, 122/122, zero warnings |

### One documented deviation

The architecture said "expressions are `std::variant`". Implemented as an
**enum tag + `unique_ptr` children** instead. Reason: the type is recursive, so
a variant needs `unique_ptr` indirection anyway — you pay the ceremony without
the payoff, and `std::visit` over a recursive structure still needs explicit
recursion. The *intent* of Decision 8 (structural pattern matching without
vtable dispatch) is fully preserved. `-Werror=switch` recovers variant's
exhaustiveness checking.

## SQL supported

`SELECT` / `*`, `FROM` + aliases (with and without `AS`), `[INNER] JOIN … ON`
(multiple), `WHERE`, `GROUP BY`, `ORDER BY … ASC|DESC`, `LIMIT`, qualified
columns, integer/float/string/boolean/NULL literals, function calls incl.
`COUNT(*)`, `= != <> < > <= >=`, `+ - * / %`, `AND OR NOT`, parentheses,
`--` and `/* */` comments.

Precedence: `OR` < `AND` < `NOT` < comparison < `+ -` < `* /` < unary.
Verified: `a = 1 OR b = 2 AND c = 3` → `(a=1) OR ((b=2) AND (c=3))`.

## Tests — 122 total

| Suite | Count | Covers |
|---|---|---|
| Lexer | 30 | keywords, identifiers, numbers, strings, operators, comments, positions, invalid input |
| Parser | 26 | all six required queries, aliases, joins, clauses, expressions |
| Precedence | 22 | full ladder, associativity, parentheses |
| ParseError | 19 | expected/found/location for each error class |
| JsonWriter | 13 | escaping, UTF-8, NaN/Inf, nesting |
| Serialize | 12 | contract shape the frontend will consume |

Clean under AddressSanitizer, UndefinedBehaviorSanitizer and Valgrind
(0 leaks, 0 errors).

## Bug found and fixed during the milestone

**Use-after-move in `Parser::parseStatement`.** The code was:

```cpp
auto r = stmt ? Result::success(std::move(stmt)) : Result::failure(errors_);
if (stmt) { for (const auto& e : errors_) r.addError(e); }   // stmt is now null!
```

The ternary moved `stmt`, so `if (stmt)` was always false and errors were never
attached to the Result. Effect: `SELECT FROM users` **reported success** and
returned an AST with an empty select list — a silent misparse, exactly what
Architecture Decision 11 forbids. Sixteen tests caught it as a cluster.

Fixed by capturing `hadStatement` before the move. The lesson is worth keeping:
a moved-from `unique_ptr` is null, and testing it after the move is a silent
logic error the compiler will not flag.

## Known limitations

1. **No semantic validation.** The parser accepts `SELECT nosuchcol FROM nosuchtable`
   and any `identifier(args)` as a function call. Deliberate — that is the binder's
   job in Milestone 3.
2. **Single base table in FROM.** `FROM a, b` (implicit cross join) is rejected.
3. **Inner joins only.** `JoinType` has the outer variants but the parser rejects
   them; they arrive with Milestone 4's four-case pushdown table.
4. **No `HAVING`, `DISTINCT`, subqueries, CTEs, set ops, window functions,
   `IN`/`BETWEEN`/`LIKE`/`IS NULL`.** All listed in `docs/sql-subset.md`.
5. **No error recovery *within* an expression.** A malformed expression aborts
   the clause; the parser resynchronizes at the next clause keyword.
6. **Recursion depth is unbounded.** 150-deep parentheses parse fine, but a
   pathological input could overflow the stack. A depth cap belongs in M3.
7. **Numeric literals are not range-checked.** `strtoll` saturates silently on
   overflow. Belongs with type checking in the binder.

## How Milestone 3 connects

The binder consumes exactly what this milestone produces:

- `Expression::qualifier` / `columnName` are **separate fields**, never a joined
  `"u.name"` string — the binder builds its scope map without re-splitting.
- `TableRef::tableName` / `alias` likewise separate, with `effectiveName()`
  already provided. One `RelationId` per `TableRef` gives self-joins distinct
  IDs for free.
- Every node carries a `SourceLocation`, so binder errors ("unknown column
  `u.xyz`") point at the right characters with no re-lexing.
- `Diagnostic` already has a `Binder` stage value.
- `SelectStatement` clause order matches the canonical evaluation order the
  planner walks: Scan → Join → Filter → Aggregate → Project → Sort → Limit.

Nothing in Milestone 3 should require changing the AST. If it does, that is a
signal to re-read this note rather than to reshape the tree.
