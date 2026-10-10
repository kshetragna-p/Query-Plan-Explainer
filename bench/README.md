# The benchmark suite

```bash
cmake --build build -j
./build/bench/qpe-bench                       # the tables, on the terminal
./build/bench/qpe-bench --json                # machine-readable

eval "$(./scripts/local-postgres.sh env)"     # optional
node bench/report.mjs > docs/benchmark-results.md
```

## What it measures

Two kinds of number, kept apart on purpose.

**Measured**: wall-clock microseconds for each planning stage — lex, parse, bind,
logical plan, optimize, physical plan — over repeated runs, reported as medians.

**Estimated**: this engine's cost model applied to the plan *before* optimization and
to the plan *after*, over the same statistics. Both sides go through the same physical
planner, because comparing an unoptimized logical estimate with an optimized physical
one would be comparing two different quantities and calling the difference an
improvement.

## What it does not measure, and will not

**The engine plans queries; it does not execute them.** There is no execution time
here and no speedup. The only ratio in the whole harness is
`(optimized − baseline) / baseline` over the engine's *own* estimates in the engine's
*own* units — one model's opinion of two plans.

Where PostgreSQL appears, its figures are in its own units in their own columns. No
cell divides one system's cost by the other's. Row counts are compared, because a row
is a row.

## Rule attribution

```bash
./build/bench/qpe-bench --rules pushdown      # one rule at a time
./build/bench/qpe-bench --rules pruning
./build/bench/qpe-bench --rules join
```

This is what makes it possible to say *projection pruning accounts for this* rather
than *optimization accounts for this*. It is how the report establishes that the
gains on three- and four-relation joins come from join ordering rather than from
pushdown — and that projection pruning scores as a cost **increase**, because the cost
model has no row-width term and so cannot see what pruning achieves.

## The corpus

Twenty queries covering scans, filters at both ends of the selectivity scale,
pushdown, pruning, two-/three-/four-relation joins, aggregation, sorting with a limit,
a self-join, a run with no statistics at all, and two queries chosen because the
estimator is known to be wrong about them.

It deliberately includes queries the optimizer **cannot** improve. A benchmark
containing only improvable queries is a flattering benchmark.

One case it cannot reach: the `Blocked` outcome needs a `HAVING`-style predicate, and
the SQL subset has no `HAVING`. That path is covered by the unit tests instead, and
the report says so rather than leaving the gap implied.

## Caveats on the environment

* Single machine, no CPU pinning, timings taken inside a container. Medians over many
  runs make these stable enough to compare *stages against each other*; treat an
  absolute microsecond figure as indicative.
* The estimate tables use the built-in fixture statistics. The PostgreSQL table uses
  the connected database's real statistics, read from `pg_stats`. The two sets of
  "our cost" figures therefore differ — same engine, same formulas, different input
  numbers — and the report says so where they appear.
* `qpe-bench` exits non-zero if any query fails to plan, so it doubles as a smoke
  check in CI without anyone having to read the tables.
