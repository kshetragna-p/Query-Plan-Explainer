# Supported SQL Subset

**Status:** Frozen contract as of Milestone 2. Anything outside this grammar must produce a
clear error, never a crash or a silent misparse (Architecture Decision 11).

This is deliberately a *subset*. A well-defined subset is a design decision, not an apology.

## Grammar (EBNF)

```ebnf
statement       = select_stmt , [ ";" ] ;

select_stmt     = "SELECT" , select_list ,
                  "FROM"   , table_ref ,
                  { join_clause } ,
                  [ "WHERE"    , expression ] ,
                  [ "GROUP" , "BY" , expression_list ] ,
                  [ "ORDER" , "BY" , order_item , { "," , order_item } ] ,
                  [ "LIMIT" , integer_literal ] ;

select_list     = "*" | select_item , { "," , select_item } ;
select_item     = expression , [ [ "AS" ] , identifier ] ;

table_ref       = identifier , [ [ "AS" ] , identifier ] ;   (* name , alias *)

join_clause     = [ "INNER" ] , "JOIN" , table_ref , "ON" , expression ;

order_item      = expression , [ "ASC" | "DESC" ] ;

expression_list = expression , { "," , expression } ;

(* Expressions are parsed by precedence climbing; this shows the precedence
   levels, not the literal recursive-descent shape. *)
expression      = or_expr ;
or_expr         = and_expr    , { "OR"  , and_expr } ;
and_expr        = not_expr    , { "AND" , not_expr } ;
not_expr        = [ "NOT" ] , comparison ;
comparison      = additive    , [ comp_op , additive ] ;
additive        = multiplicative , { ( "+" | "-" ) , multiplicative } ;
multiplicative  = unary       , { ( "*" | "/" | "%" ) , unary } ;
unary           = [ "-" | "+" ] , primary ;
primary         = literal
                | column_ref
                | function_call
                | "(" , expression , ")" ;

comp_op         = "=" | "!=" | "<>" | "<" | ">" | "<=" | ">=" ;

column_ref      = identifier , [ "." , identifier ] ;   (* qualifier . column *)
function_call   = identifier , "(" , ( "*" | [ expression_list ] ) , ")" ;

literal         = integer_literal | float_literal | string_literal
                | "TRUE" | "FALSE" | "NULL" ;
```

## Operator precedence (lowest binds loosest)

| Level | Operators        | Associativity |
|-------|------------------|---------------|
| 1     | `OR`             | left          |
| 2     | `AND`            | left          |
| 3     | `NOT`            | prefix, right |
| 4     | `= != <> < > <= >=` | left       |
| 5     | `+ -` (binary)   | left          |
| 6     | `* / %`          | left          |
| 7     | `- +` (unary)    | prefix, right |
| 8     | `( )`, function call | —         |

`a = 1 OR b = 2 AND c = 3` therefore parses as `(a = 1) OR ((b = 2) AND (c = 3))`.

## Lexical elements

- **Keywords** (case-insensitive): SELECT FROM WHERE JOIN INNER ON AS GROUP BY ORDER
  LIMIT ASC DESC AND OR NOT TRUE FALSE NULL
- **Identifiers**: `[A-Za-z_][A-Za-z0-9_]*`, or `"double quoted"` for identifiers needing
  escape. Unquoted identifiers are case-sensitive as written (we preserve the text;
  case-folding is a binder concern).
- **Integers**: `[0-9]+`   **Floats**: `[0-9]+.[0-9]*` / `.[0-9]+` / scientific `1e5`, `1.5E-3`
- **Strings**: `'single quoted'`, with `''` as the escaped single quote (SQL standard).
- **Comments**: `-- line comment` to end of line; `/* block comment */` (not nested).
- **Operators**: `= != <> < > <= >= + - * / %`
- **Punctuation**: `( ) , . ;`

## Deliberately NOT supported in Milestone 2

Each returns a clear parse error rather than being silently mis-handled:

| Construct | Why deferred |
|---|---|
| Subqueries, CTEs (`WITH`) | Needs scope nesting in the binder (M3+) |
| `LEFT`/`RIGHT`/`FULL OUTER JOIN` | Parsed shape exists (`JoinType`) but only INNER is accepted until the optimizer implements the four-case pushdown table (M4) |
| `HAVING` | Belongs with aggregate handling (M3) |
| `DISTINCT` | Plan-level concern (M3) |
| `UNION` / `INTERSECT` / `EXCEPT` | Set operations need a different plan root (later) |
| Window functions, `CASE`, `IN`, `BETWEEN`, `LIKE`, `IS NULL` | Expression vocabulary growth; `IS NULL` arrives with M4 outer-join work |
| `INSERT` / `UPDATE` / `DELETE` / DDL | This is a query *planner*; we only read |
| Comma-separated multi-table FROM (`FROM a, b`) | Implicit cross join; explicit JOIN only for now |
| `OFFSET`, `LIMIT ALL` | Trivial to add later; not needed yet |

## Semantic checks NOT done by the parser

The parser is deliberately dumb. It checks *syntax only*. These are M3 (binder) concerns:

- Whether a table or column actually exists
- Whether `COUNT` is a real function or has correct arity
- Whether an alias is ambiguous or duplicated
- Type checking of any kind
