# Query Plan Explainer & Mini Query Optimizer

An educational SQL query optimizer built from scratch in C++17. It takes a SQL
query and shows how a database turns it into an execution plan — parsing it,
converting it to relational algebra, optimizing the plan, and explaining *why*
each optimization was applied.

**Current status: Milestone 2 of 10 complete.**
SQL text → tokens → AST works end to end, with 122 passing tests. The binder,
planner, optimizer, cost model, PostgreSQL comparison and web frontend are
designed in [`ARCHITECTURE.md`](ARCHITECTURE.md) and not yet implemented.

## What works today

```
SQL text ──▶ Lexer ──▶ Tokens ──▶ Parser ──▶ AST ──▶ { tree printer, JSON }
```

| Component | Status |
|---|---|
| Lexer (tokenizer) | ✅ Complete, 30 tests |
| Recursive-descent + Pratt parser | ✅ Complete, 26 tests |
| AST with source locations | ✅ Complete |
| Operator precedence & associativity | ✅ Complete, 22 tests |
| Error messages with carets | ✅ Complete, 19 tests |
| JSON serialization | ✅ Complete, 25 tests |
| Binder / name resolution | ⬜ Milestone 3 |
| Logical planner | ⬜ Milestone 3 |
| Predicate pushdown, projection pruning | ⬜ Milestone 4 |
| Join ordering, cost model | ⬜ Milestones 5–6 |
| WebAssembly, React UI, PostgreSQL | ⬜ Milestones 7–8 |

## Build

Requires CMake ≥ 3.16 and a C++17 compiler. GoogleTest is vendored under
`third_party/`, so the build needs no network access.

```bash
cmake -S . -B build
cmake --build build -j
```

## Run the tests

```bash
cd build && ctest --output-on-failure
```

All 122 tests pass, and the suite is clean under AddressSanitizer,
UndefinedBehaviorSanitizer and Valgrind.

## Use the CLI

```bash
./build/cli/qpe --sql "SELECT name FROM users" --ast
./build/cli/qpe --sql "SELECT * FROM t WHERE a > 1" --tokens
./build/cli/qpe --sql "SELECT a FROM t" --json
./build/cli/qpe --file query.sql --all
```

| Flag | Effect |
|---|---|
| `--sql "..."` | Read the query from the command line |
| `--file path` | Read the query from a file |
| `--tokens` | Print the token stream |
| `--ast` | Print the AST as a tree (default) |
| `--json` | Print the AST as JSON |
| `--all` | All three |
| `--compact` | Single-line JSON |

## Example

```bash
$ ./build/cli/qpe --sql "SELECT u.name FROM users u WHERE u.age > 20" --ast
```

```
SelectStatement
├── SelectList
│   └── SelectItem
│       └── ColumnRef(table=u, column=name)
├── From
│   └── Table(users AS u)
└── Where
    └── BinaryExpression(>)
        ├── ColumnRef(table=u, column=age)
        └── Literal(Integer, 20)
```

The same AST as JSON (abridged):

```json
{
  "type": "SelectStatement",
  "selectAll": false,
  "select": [
    { "type": "SelectItem",
      "expression": { "type": "ColumnRef", "table": "u", "column": "name",
                      "location": { "line": 1, "column": 8, "offset": 7, "length": 6 } },
      "alias": null }
  ],
  "from": { "type": "Table", "name": "users", "alias": "u" },
  "joins": [],
  "where": {
    "type": "BinaryExpression", "operator": "Greater", "symbol": ">",
    "left":  { "type": "ColumnRef", "table": "u", "column": "age" },
    "right": { "type": "Literal", "literalType": "Integer", "value": 20 }
  },
  "groupBy": [], "orderBy": [], "limit": null
}
```

## Error messages

Errors name what was expected, what was found, and where:

```bash
$ ./build/cli/qpe --sql "SELECT FROM users;"
```

```
Parse error at line 1, column 8:
Expected an expression, but found keyword FROM.
  SELECT FROM users;
         ^^^^
hint: The select list cannot be empty. Name a column, or use '*'.
```

## Supported SQL subset

The full grammar is frozen in [`docs/sql-subset.md`](docs/sql-subset.md). In brief:

**Supported:** `SELECT` (including `*`), `FROM` with aliases, `[INNER] JOIN … ON`,
`WHERE`, `GROUP BY`, `ORDER BY … ASC|DESC`, `LIMIT`, qualified column references
(`u.name`), integer/float/string/boolean/`NULL` literals, function calls
including `COUNT(*)`, the comparison operators `= != <> < > <= >=`, arithmetic
`+ - * / %`, logical `AND OR NOT`, parentheses, `--` and `/* */` comments.

**Not supported yet** (each gives a clear error, never a silent misparse):
subqueries, CTEs, outer joins, `HAVING`, `DISTINCT`, set operations, window
functions, `CASE`, `IN`, `BETWEEN`, `LIKE`, `IS NULL`, and any non-`SELECT`
statement.

This is a deliberate subset. A well-defined subset is a design decision, not a
limitation to apologize for.

## Architecture notes

### Why recursive descent *and* Pratt parsing

Statement grammar (`SELECT … FROM … WHERE …`) is a fixed sequence of clauses, so
recursive descent maps one function per grammar production and reads like the
EBNF. Expression grammar has seven precedence levels, which in pure recursive
descent becomes seven near-identical chained functions. Pratt parsing
(precedence climbing) replaces that cascade with a single
`parseExpression(minBindingPower)` loop consulting a binding-power table.

Associativity falls out of the binding powers: a left-associative operator uses
`(bp, bp+1)`, so in `a - b - c` the right operand cannot absorb the second `-`
and the result groups as `(a-b)-c`. A right-associative operator would use
`(bp+1, bp)`.

### AST ownership

Every node owns its children through `std::unique_ptr`. An AST is a tree, never
a DAG, so unique ownership is exactly right and `shared_ptr` would pay reference
counting for a guarantee we don't need. There is no `delete` in the codebase.

### Expressions are tagged unions, not a class hierarchy

`Expression` carries an `ExprKind` tag and is matched with `switch`, rather than
using virtual dispatch. The optimizer (Milestone 4) does constant structural
pattern matching — "is this a binary comparison with a column on one side?" —
and a `switch` expresses that far better than a visitor.

`std::variant` was considered and rejected for this specific case: the type is
recursive, so a variant needs `unique_ptr` indirection anyway, which costs the
ceremony without the payoff. The exhaustiveness checking variant would have
given us is recovered with `-Werror=switch`, so adding an `ExprKind` without
handling it everywhere is a compile error.

### Source locations everywhere

Every token and every AST node carries `{line, column, offset, length}`. Line and
column are 1-based for humans; offset and length index into the source for caret
rendering. These are present from the first line of code because retrofitting
them means touching every construction site.

### Serialization is a separate layer

No AST node has a `toJson()` method, and no AST header includes a JSON header.
`core/src/json/serialize_ast.cpp` holds free functions that read the AST. The
AST does not know the wire format exists, so changing the format touches one
file. This is the mechanism behind "the frontend never sees C++ internals."

### The engine is pure

`core/` performs no I/O, opens no sockets, and depends on the C++ standard
library alone. That is what will make the WebAssembly build trivial in
Milestone 7 and what makes every test deterministic today.

## Repository layout

```
core/src/
  common/   SourceLocation, Result<T>, Diagnostic
  sql/      Lexer, Parser, Token
  ast/      Expression, SelectStatement, tree printer
  json/     JsonWriter, AST serialization
cli/        Command-line driver
tests/unit/ 122 GoogleTest cases
docs/       Frozen SQL grammar
third_party/googletest
```

## License

Educational project.
