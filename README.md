# Query Plan Explainer & Mini Query Optimizer

An educational SQL query optimizer built from scratch in C++17. It takes a SQL
query and shows how a database turns it into an execution plan — parsing it,
converting it to relational algebra, optimizing the plan, and explaining *why*
each optimization was applied.

**Current status: Milestone 3 of 10 complete.**
SQL text → tokens → AST → bound query → relational algebra → logical plan works
end to end, with 232 passing tests. The optimizer, cost model, PostgreSQL
comparison and web frontend are designed in [`ARCHITECTURE.md`](ARCHITECTURE.md)
and not yet implemented.

## What works today

```
SQL ──▶ Lexer ──▶ Tokens ──▶ Parser ──▶ AST ──▶ Binder ──▶ Bound query
                                                              │
                                    ┌─────────────────────────┴───────────┐
                                    ▼                                     ▼
                          Relational Algebra                      Logical Plan
                          (π, σ, ⋈, γ, τ)                  (LogicalProject, …)
```

| Component | Status |
|---|---|
| Lexer (tokenizer) | ✅ Complete, 30 tests |
| Recursive-descent + Pratt parser | ✅ Complete, 26 tests |
| AST with source locations | ✅ Complete |
| Operator precedence & associativity | ✅ Complete, 22 tests |
| Error messages with carets | ✅ Complete, 19 tests |
| Catalog & schema representation | ✅ Complete |
| Binder / column resolution | ✅ Complete, 54 tests |
| Relational algebra + renderer | ✅ Complete |
| Logical planner & schema propagation | ✅ Complete, 39 tests |
| JSON serialization | ✅ Complete, 42 tests |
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

All 232 tests pass, and the suite is clean under AddressSanitizer,
UndefinedBehaviorSanitizer and Valgrind.

## Use the CLI

```bash
./build/cli/qpe --sql "SELECT name FROM users"                      # logical plan
./build/cli/qpe --sql "SELECT name FROM users" --algebra            # relational algebra
./build/cli/qpe --sql "SELECT name FROM users" --plan --ids --rels  # with metadata
./build/cli/qpe --file query.sql --all                              # every stage + JSON
```

| Flag | Effect |
|---|---|
| `--sql "..."` | Read the query from the command line |
| `--file path` | Read the query from a file |
| `--tokens` | Print the token stream |
| `--ast` | Print the abstract syntax tree |
| `--algebra` | Print the relational algebra expression |
| `--plan` | Print the logical query plan (default) |
| `--json` | Also print JSON for the selected stages |
| `--all` | Every stage, with JSON |
| `--ids` | Show plan node IDs |
| `--schema` | Show each node's output schema |
| `--rels` | Show each node's RelationSet |
| `--compact` | Single-line JSON |

The engine is queried against a small built-in sample catalog (`users`,
`orders`, `accounts`). Loading a catalog from JSON arrives with Milestone 7,
when the WebAssembly boundary needs it.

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

## Query Representation Pipeline

A query passes through four representations, each doing one job:

```
SQL           the text the user wrote
 ↓ lexer + parser
AST           what was written, structurally — no meaning attached
 ↓ binder
Bound query   every name resolved, every expression typed
 ↓ planner
Relational    the mathematical expression:  π, σ, ⋈, γ, τ
Algebra
 ↓ planner
Logical Plan  the operator tree a system executes and rewrites
```

### What relational algebra is, and why we use it

Relational algebra is a small, closed set of operators over relations (tables).
Closed means every operator takes relations and produces a relation, so they
compose without limit. The six we use:

| Operator | Symbol | Meaning |
|---|---|---|
| Table scan | *R* | read a base relation |
| Selection | σ<sub>p</sub>(R) | keep the rows satisfying *p* |
| Projection | π<sub>c</sub>(R) | keep/compute the columns *c* |
| Join | R ⋈<sub>θ</sub> S | pair rows of *R* and *S* satisfying *θ* |
| Aggregate | γ<sub>keys; aggs</sub>(R) | group and summarize |
| Sort | τ<sub>keys</sub>(R) | order the rows |

**Why bother, when we could rewrite the SQL directly?** Because algebra has
*laws*, and laws let you prove a rewrite is correct instead of hoping it is.
Milestone 4's predicate pushdown is one such law:

> σ<sub>p</sub>(R ⋈ S) ≡ R ⋈ σ<sub>p</sub>(S)  when *p* references only attributes of *S*

That equivalence is why the optimizer is allowed to move a filter below a join.
Without the algebra you have a pile of special cases; with it you have a theorem
and a precondition to check.

Two of our operators — Sort (τ) and Limit — are *not* part of classical
relational algebra, because classical algebra works on sets, which have no order
and no size limit. SQL works on bags with an optional ordering, so real systems
extend the algebra. The same mismatch is why SQL's projection does not remove
duplicates the way mathematical π does.

### What a logical query plan is

A logical plan is an operator tree that a database actually holds in memory,
manipulates, and eventually hands to an executor. It says **what** to compute,
not **how**: `LogicalJoin` does not say whether the join will be a hash join or a
nested loop — that is a *physical* decision, and it belongs to Milestone 7.

### Why we keep algebra and logical plan separate

They look similar, and the difference is worth being precise about:

| | Relational algebra | Logical plan |
|---|---|---|
| What it is | A mathematical *expression* | An operator *tree* a system manipulates |
| Carries | Operator + operands, nothing else | Node IDs, output schema, RelationSet, cost slots |
| When two are equal | When they denote the same relation | When the trees match node for node |
| Its job | To prove a rewrite is sound | To *be* the thing that gets rewritten |

Concretely, the extra machinery on a plan node is what optimization needs:

- **Stable node IDs** let the UI show "*this* filter moved below *that* join"
  rather than one tree disappearing and another appearing.
- **Cached output schema** means a rule can ask "what columns does this subtree
  emit?" in O(1) instead of re-walking it.
- **`RelationSet`** — a bitmask of which base relations a subtree touches — turns
  the pushdown-validity question into one expression:
  `(predicateRelations & ~childRelations) == 0`.
- **Estimate slots** are empty today and filled by the cost model in Milestone 6.

None of that belongs in the algebra, because none of it changes *which relation
the expression denotes*. Keeping them apart keeps the algebra honest and the
plan useful.

### Why the binder sits between them

The binder resolves every name before any plan exists. `u.name` stops being two
strings and becomes `(relation 0, column 1, type STRING)`.

This is the module most student projects skip, and skipping it is why their
optimizers are subtly wrong. Consider:

```sql
SELECT o1.amount FROM orders o1 JOIN orders o2 ON o1.user_id = o2.user_id
```

Both sides are the table `orders`. Any optimizer that decides where a predicate
may go by matching alias *strings* has no reliable way to tell the two sides
apart. With binding, they are relations 0 and 1, and the question becomes a
bitmask test that cannot be got wrong.

### Logical order vs written order

SQL is written `SELECT … FROM … WHERE …`, but it cannot be *evaluated* in that
order — `SELECT` picks columns from rows that `FROM` and `WHERE` have not
produced yet. The logical order is:

```
FROM → JOIN → WHERE → GROUP BY → SELECT → ORDER BY → LIMIT
```

Two consequences follow directly, and both are common interview questions:

- A `SELECT` alias is **not** visible in `WHERE` or `GROUP BY` (they run first),
  but **is** visible in `ORDER BY` (which runs after projection).
- `WHERE` cannot reference an aggregate, because aggregation happens after it.
  That is exactly what `HAVING` is for.

The planner builds the tree in this order, bottom-up.

### Example 1 — filter and projection

```bash
$ ./build/cli/qpe --sql "SELECT name FROM users WHERE age > 20" --algebra --plan --ids
```

```
=== RELATIONAL ALGEBRA ===
π_{users.name}(σ_{(users.age > 20)}(users))

=== LOGICAL PLAN ===
#3 LogicalProject [users.name]
└── #2 LogicalFilter [(users.age > 20)]
    └── #1 LogicalScan [users]
```

### Example 2 — join, with relation sets shown

```bash
$ ./build/cli/qpe --sql "SELECT u.name, o.amount FROM users u \
    JOIN orders o ON u.id = o.user_id WHERE o.amount > 100" --algebra --plan --ids --rels
```

```
=== RELATIONAL ALGEBRA ===
π_{u.name, o.amount}(σ_{(o.amount > 100)}((users AS u ⋈_{(u.id = o.user_id)} orders AS o)))

=== LOGICAL PLAN ===
#5 LogicalProject [u.name, o.amount]  rels={R0,R1}
└── #4 LogicalFilter [(o.amount > 100)]  rels={R0,R1}
    └── #3 LogicalJoin [INNER, (u.id = o.user_id)]  rels={R0,R1}
        ├── #1 LogicalScan [users AS u]  rels={R0}
        └── #2 LogicalScan [orders AS o]  rels={R1}
```

Note the filter sits **above** the join even though its predicate references only
`orders` (R1). That is deliberate: this is the naive, semantically literal plan.
Moving it down is predicate pushdown, and it belongs to Milestone 4. This plan is
the correct baseline that the rewrite must be proven to preserve.

### Semantic errors

The binder rejects what the parser cannot see:

```bash
$ ./build/cli/qpe --sql "SELECT id FROM users JOIN orders ON users.id = orders.user_id"
```

```
Binding error at line 1, column 8:
Ambiguous column reference 'id'.
  SELECT id FROM users JOIN orders ON users.id = orders.user_id
         ^^
hint: It could mean users.id or orders.id. Qualify it explicitly.
```

It also catches unknown columns and tables, unknown aliases, duplicate aliases,
type errors (`name + 1`), aggregates in `WHERE`, and the classic "column must
appear in the GROUP BY clause".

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
  catalog/  DataType, Schema, Catalog, RelationSet
  binder/   Scope, BoundExpression, Binder
  algebra/  RelationalExpr + notation renderer
  plan/     PlanNode, LogicalPlan, Planner, tree printer
  json/     JsonWriter, AST + plan serialization
cli/        Command-line driver
tests/unit/ 232 GoogleTest cases
docs/       Frozen SQL grammar, milestone reports
third_party/googletest
```

## License

Educational project.
