# Benchmark results

Engine 1.0.0. 200 runs per query for the timing medians.
Statistics: sample statistics fixture.

Regenerate with:

```bash
cmake --build build -j
eval "$(./scripts/local-postgres.sh env)"   # optional; omit for estimates only
node bench/report.mjs > docs/benchmark-results.md
```

## Methodology, and what these numbers are not

**The engine plans queries; it does not execute them.** There is therefore no
execution time here and no speedup. Two kinds of number are reported, and they are
kept apart on purpose:

1. **Measured planning time** — wall-clock microseconds for each stage, taken with
   a steady clock over 200 repetitions and reported as the median. These are
   real measurements of real work.
2. **Estimated cost** — this engine's cost model applied to the plan before
   optimization and to the plan after, over the same statistics. Comparing those two
   is legitimate: it is one model's opinion of two plans in one set of units. It says
   what the optimizer *believes*, not what a database would *do*.

The baseline is the unoptimized logical plan put through the **same physical
planner** as the optimized one. Comparing an unoptimized logical estimate with an
optimized physical one would be comparing two different quantities and calling the
difference an improvement.

Where PostgreSQL appears, its figures are in **its own** cost units, in their own
columns. No cell divides one system's cost by the other's. Row counts are compared,
because a row is a row.

### Which of these numbers are reproducible

Our own figures are deterministic. The seed data is a pure function of the row
number with no `random()` anywhere, the fixture catalog is checked in, and the cost
model and estimator are pure arithmetic over those — so every cost and every row
count in our columns reproduces exactly on a fresh clone.

**PostgreSQL's row estimates do not.** They are read from `pg_stats`, which `ANALYZE`
builds from a *random sample* of each table. Reload the database and re-`ANALYZE`,
and its estimates move by a fraction of a percent — `q18-skew` has been seen at both
8,708 and 8,727 rows across two loads of byte-identical data. So the ratios in the
comparison table below are stable to about two significant figures and no further.
Quote them as "roughly a fifth" and "nearly twice", not as exact constants.

Planning times are medians of a timed loop on a shared machine and are the least
reproducible numbers here; treat the *ordering* of the stages as the finding and the
absolute microseconds as indicative. They also depend on the build type — `make bench`
configures `Release`, and a `Debug` or sanitizer build is slower by an order of
magnitude, so a figure quoted without its build type means little.

## Estimated cost, before and after optimization

| Query | Category | Baseline | Optimized | Change | Est. rows | Confidence |
|---|---|---:|---:|---:|---:|---|
| `q01-scan` | scan | 2,250.00 | 2,250.00 | +0.0% | 100,000 | from statistics |
| `q02-filter-selective` | filter | 2,250.48 | 2,250.48 | +0.0% | 190 | from statistics |
| `q03-filter-broad` | filter | 2,490.63 | 2,490.63 | +0.0% | 96,250 | from statistics |
| `q04-filter-conjunction` | filter | 2,500.39 | 2,500.39 | +0.0% | 157 | from statistics |
| `q05-pushdown` | pushdown | 49,190.13 | 49,311.73 | +0.2% | 980,196 | from statistics |
| `q06-pushdown-one-side` | pushdown | 45,531.25 | 42,251.56 | -7.2% | 515,625 | from statistics |
| `q07-or-into-join` | pushdown | 45,128.56 | 41,635.69 | -7.7% | 251,425 | from statistics |
| `q08-pruning` | pruning | 45,125.00 | 34,750.00 | -23.0% | 250,000 | from statistics |
| `q09-join-two` | join | 44,500.00 | 47,250.00 | +6.2% | 1,000,000 | from statistics |
| `q10-join-three` | join | 56,552.50 | 38,335.00 | -32.2% | 1,000 | defaulted |
| `q11-join-four` | join | 56,649.22 | 38,294.38 | -32.4% | 1,000 | defaulted |
| `q12-join-four-selective` | join | 56,650.00 | 37,428.60 | -33.9% | 190 | defaulted |
| `q13-aggregate` | aggregate | 3,006.25 | 3,006.25 | +0.0% | 500 | from statistics |
| `q14-aggregate-join` | aggregate | 53,508.05 | 54,511.20 | +1.9% | 500 | from statistics |
| `q15-sort-limit` | sort | 18,609.67 | 18,609.67 | +0.0% | 10 | from statistics |
| `q16-self-join` | join | 8,250.00 | 8,750.00 | +6.1% | 100,000 | from statistics |
| `q17-no-statistics` | no-stats | 158.33 | 89.17 | -43.7% | 3,333 | defaulted |
| `q18-skew` | estimation | 2,250.48 | 2,250.48 | +0.0% | 190 | from statistics |
| `q19-long-tail` | estimation | 27,250.45 | 27,250.45 | +0.0% | 900,180 | from statistics |
| `q20-already-optimal` | no-op | 2,473.44 | 2,473.44 | +0.0% | 89,375 | from statistics |

Both cost columns are this engine's estimates, in this engine's cost units.
Nothing was executed.

## Which rule caused which change

The same corpus with one rule enabled at a time. This is what makes it possible to
say *projection pruning accounts for this* rather than *optimization accounts for
this*.

| Query | Pushdown only | Pruning only | Join-order only | All three |
|---|---:|---:|---:|---:|
| `q01-scan` | +0.0% | +0.0% | +0.0% | +0.0% |
| `q02-filter-selective` | +0.0% | +0.0% | +0.0% | +0.0% |
| `q03-filter-broad` | +0.0% | +0.0% | +0.0% | +0.0% |
| `q04-filter-conjunction` | +0.0% | +0.0% | +0.0% | +0.0% |
| `q05-pushdown` | -5.2% | +5.6% | +0.0% | +0.2% |
| `q06-pushdown-one-side` | -12.9% | +6.0% | +0.0% | -7.2% |
| `q07-or-into-join` | -13.8% | +6.1% | +0.0% | -7.7% |
| `q08-pruning` | -24.9% | +6.1% | +0.0% | -23.0% |
| `q09-join-two` | +0.0% | +6.2% | +0.0% | +6.2% |
| `q10-join-three` | +0.0% | +5.3% | -37.1% | -32.2% |
| `q11-join-four` | -5.6% | +5.3% | -37.0% | -32.4% |
| `q12-join-four-selective` | -30.3% | +5.3% | -37.0% | -33.9% |
| `q13-aggregate` | +0.0% | +0.0% | +0.0% | +0.0% |
| `q14-aggregate-join` | -2.8% | +5.1% | +0.0% | +1.9% |
| `q15-sort-limit` | +0.0% | +0.0% | +0.0% | +0.0% |
| `q16-self-join` | +0.0% | +6.1% | +0.0% | +6.1% |
| `q17-no-statistics` | -45.8% | +3.2% | +0.0% | -43.7% |
| `q18-skew` | +0.0% | +0.0% | +0.0% | +0.0% |
| `q19-long-tail` | +0.0% | +0.0% | +0.0% | +0.0% |
| `q20-already-optimal` | +0.0% | +0.0% | +0.0% | +0.0% |

## What the estimates show

Of 20 queries: **7 the optimizer believes it improved**,
**10 it left unchanged**, and **3 it scored as worse**.
All three groups are worth having. A benchmark containing only improvable queries
would be a flattering benchmark.

### Where the gains come from

Attributed per query rather than asserted. The rule credited is whichever one,
alone, accounts for the largest share of the reduction.

| Query | All rules | Pushdown alone | Pruning alone | Join-order alone | Mostly from |
|---|---:|---:|---:|---:|---|
| `q17-no-statistics` | -43.7% | -45.8% | +3.2% | +0.0% | predicate pushdown |
| `q12-join-four-selective` | -33.9% | -30.3% | +5.3% | -37.0% | join ordering |
| `q11-join-four` | -32.4% | -5.6% | +5.3% | -37.0% | join ordering |
| `q10-join-three` | -32.2% | +0.0% | +5.3% | -37.1% | join ordering |
| `q08-pruning` | -23.0% | -24.9% | +6.1% | +0.0% | predicate pushdown |
| `q07-or-into-join` | -7.7% | -13.8% | +6.1% | +0.0% | predicate pushdown |
| `q06-pushdown-one-side` | -7.2% | -12.9% | +6.0% | +0.0% | predicate pushdown |

Two different mechanisms show up in that table, and the attribution is what
separates them:

* **Predicate pushdown** wins where a selective predicate sits above a join. The
  filter is then evaluated on the relation instead of on the join output, and the
  join has fewer rows to work with.
* **Join ordering** wins where pushdown alone does nothing. Those are the queries
  with three or more relations, where the DP can put the smaller intermediate
  result on the build side and avoid materialising a large one — a saving pushdown
  cannot produce because there is no predicate to move.

### A case where the model is wrong, and why

**Projection pruning scores about +5.6% — a cost *increase* — in
every query where it is the only rule that fires.** It is not making the plan
worse. The cost model cannot see what it achieves.

Pruning inserts projections below a join so that fewer columns are carried
through it. The benefit is **narrower rows**: a smaller hash table, less memory,
less copying. Our cost model has no row-width term anywhere — `project` charges
`rows × projectionCostPerRow` and the hash build charges per row — so the model
sees the cost of the extra operator and none of the saving.

Three things follow, and they matter more than the number:

1. **No wrong decision is made.** Pruning is a rule, not a cost-based choice, so
   it applies regardless of what the model thinks of it. The figure misreports a
   benefit; it does not cause a bad plan.
2. **It is exactly the kind of thing a simplified cost model gets wrong**, and it
   was found by measuring rather than by reasoning. The fix is to carry average
   row width through the cardinality estimate — the statistics already record
   `averageWidth` per column — and to scale the projection and hash-build terms
   by it.
3. **It is not fixed here.** Threading width through selectivity, cardinality and
   every cost formula is a change to the model's core at the last milestone, and
   a measured, documented limitation is worth more than a rushed one.

### Queries the optimizer correctly leaves alone

* `q01-scan` — The floor: one table, no predicate, nothing to optimize.
* `q02-filter-selective` — A highly selective equality predicate. Selectivity comes from the column's distinct count.
* `q03-filter-broad` — A range predicate matching most of the table — the opposite end of the selectivity scale from q02.
* `q04-filter-conjunction` — Two independent predicates. Exercises the independence assumption: the model multiplies the selectivities.
* `q05-pushdown` — The canonical case. Both predicates are written above the join and belong below it.
* `q13-aggregate` — GROUP BY: a blocking operator, so startup cost equals total cost.

### One case the benchmark cannot reach

The optimizer has a fourth outcome, `Blocked`, for a predicate that cannot legally
move through an operator — a `HAVING`-style predicate on an aggregate's own
output, for instance. **No query in this corpus produces one**, and that is a fact
about the SQL subset rather than about the optimizer: the subset has no `HAVING`,
so the only way to build such a plan is directly, which the unit tests do
(`Pushdown.AggregateResultPredicateIsBlockedAtAggregate`).

`q07-or-into-join` was written expecting to be that case and turned out not to be.
An OR spanning both relations cannot be pushed *below* the join — neither input
can evaluate it alone — but for an INNER join a filter directly above is
equivalent to an extra join condition (σ_p(R ⋈_θ S) ≡ R ⋈_{θ∧p} S), so the
optimizer merges it in and the pairs are rejected as they are formed. The
description in the corpus was corrected to match what the engine does.

## Planning time (median, microseconds)

| Query | Lex | Parse | Bind | Plan | Optimize | Physical | Total |
|---|---:|---:|---:|---:|---:|---:|---:|
| `q01-scan` | 0.7 | 0.4 | 1.0 | 0.8 | 2.0 | 2.5 | **7.4** |
| `q02-filter-selective` | 0.8 | 0.5 | 0.9 | 1.1 | 4.4 | 5.9 | **13.6** |
| `q03-filter-broad` | 0.8 | 0.6 | 0.9 | 1.1 | 4.4 | 6.4 | **14.1** |
| `q04-filter-conjunction` | 1.1 | 1.1 | 1.2 | 1.2 | 6.4 | 10.2 | **21.1** |
| `q05-pushdown` | 5.5 | 3.1 | 3.2 | 3.5 | 139.2 | 36.3 | **190.8** |
| `q06-pushdown-one-side` | 4.7 | 2.3 | 2.5 | 2.7 | 105.1 | 26.2 | **143.5** |
| `q07-or-into-join` | 5.3 | 2.4 | 2.7 | 3.2 | 123.8 | 30.2 | **167.7** |
| `q08-pruning` | 4.4 | 2.2 | 2.0 | 2.3 | 102.4 | 27.3 | **140.6** |
| `q09-join-two` | 3.8 | 1.6 | 2.0 | 2.0 | 76.2 | 22.7 | **108.3** |
| `q10-join-three` | 6.3 | 2.7 | 3.1 | 3.5 | 219.4 | 41.5 | **276.7** |
| `q11-join-four` | 10.2 | 4.4 | 4.9 | 5.8 | 524.4 | 65.5 | **615.2** |
| `q12-join-four-selective` | 10.9 | 5.4 | 5.9 | 6.6 | 593.4 | 75.0 | **697.2** |
| `q13-aggregate` | 1.7 | 0.9 | 1.6 | 1.4 | 3.7 | 5.0 | **14.4** |
| `q14-aggregate-join` | 5.6 | 2.6 | 3.5 | 3.9 | 113.3 | 34.0 | **162.8** |
| `q15-sort-limit` | 1.1 | 0.6 | 1.1 | 1.1 | 3.7 | 5.0 | **12.7** |
| `q16-self-join` | 3.7 | 2.1 | 2.0 | 2.1 | 78.4 | 22.9 | **111.2** |
| `q17-no-statistics` | 4.5 | 2.4 | 2.4 | 2.7 | 107.4 | 29.2 | **148.6** |
| `q18-skew` | 0.9 | 0.8 | 1.3 | 1.1 | 4.4 | 6.0 | **14.5** |
| `q19-long-tail` | 0.8 | 0.6 | 0.9 | 1.0 | 4.1 | 7.0 | **14.4** |
| `q20-already-optimal` | 1.0 | 0.8 | 0.7 | 0.9 | 3.9 | 6.3 | **13.6** |

## Join-order search effort

The DP over relation subsets. `subsets` is how many distinct relation sets were
solved, `splits` how many ways of dividing them were examined, `candidates` how many
join trees were built and costed.

| Query | Relations | Subsets | Splits | Candidates | Chosen order |
|---|---:|---:|---:|---:|---|
| `q05-pushdown` | 2 | 3 | 1 | 1 | `PhysicalHashJoin{0,1}` |
| `q06-pushdown-one-side` | 2 | 3 | 1 | 1 | `PhysicalHashJoin{0,1}` |
| `q07-or-into-join` | 2 | 3 | 1 | 1 | `PhysicalHashJoin{0,1}` |
| `q08-pruning` | 2 | 3 | 1 | 1 | `PhysicalHashJoin{0,1}` |
| `q09-join-two` | 2 | 3 | 1 | 1 | `PhysicalHashJoin{0,1}` |
| `q10-join-three` | 3 | 6 | 6 | 4 | `PhysicalHashJoin{1,2} then PhysicalHashJoin{0,1,2}` |
| `q11-join-four` | 4 | 10 | 25 | 10 | `PhysicalHashJoin{1,2} then PhysicalHashJoin{0,1,2} then PhysicalHashJoin{0,1,2,3}` |
| `q12-join-four-selective` | 4 | 10 | 25 | 10 | `PhysicalHashJoin{1,2} then PhysicalHashJoin{0,1,2} then PhysicalHashJoin{0,1,2,3}` |
| `q14-aggregate-join` | 2 | 3 | 1 | 1 | `PhysicalHashJoin{0,1}` |
| `q16-self-join` | 2 | 3 | 1 | 1 | `PhysicalHashJoin{0,1}` |
| `q17-no-statistics` | 2 | 3 | 1 | 1 | `PhysicalHashJoin{0,1}` |

## PostgreSQL comparison

Collected with `EXPLAIN` only — no query was executed for this table. Each row is
two independent planners' opinions of the same SQL, in their own units.

> **These rows use different statistics from the tables above.** The estimate
> tables are produced by `qpe-bench`, which binds against the built-in fixture
> catalog. This table is produced by `qpe-pg`, which reads the real schema from
> `information_schema` and real statistics from `pg_stats`. Our cost figures
> therefore differ between the two — same engine, same formulas, different input
> numbers. Mixing a row from one with a row from the other would be comparing
> estimates of two different databases.

| Query | Our operator | PostgreSQL operator | Our rows | Its rows | Our cost | Its cost |
|---|---|---|---:|---:|---:|---:|
| `q01-scan` | PhysicalProject | Seq Scan | 50,000 | 50,000 | 1,189.00 | 1,064.00 |
| `q02-filter-selective` | PhysicalProject | Bitmap Heap Scan | 1,650 | 1,232 | 1,193.12 | 597.24 |
| `q03-filter-broad` | PhysicalProject | Seq Scan | 47,646 | 48,843 | 1,308.12 | 1,189.00 |
| `q04-filter-conjunction` | PhysicalProject | Bitmap Heap Scan | 1,337 | 2,263 | 1,317.34 | 632.99 |
| `q05-pushdown` | PhysicalProject | Hash Join | 173,551 | 172,191 | 10,150.33 | 6,229.90 |
| `q06-pushdown-one-side` | PhysicalProject | Hash Join | 76,305 | 55,908 | 8,260.31 | 5,082.08 |
| `q07-or-into-join` | PhysicalProject | Hash Join | 54,593 | 150,489 | 8,819.45 | 5,685.05 |
| `q08-pruning` | PhysicalProject | Hash Join | 50,000 | 140,020 | 7,410.00 | 6,027.59 |
| `q09-join-two` | PhysicalProject | Hash Join | 198,704 | 200,000 | 9,900.28 | 5,685.04 |
| `q10-join-three` | PhysicalProject | Hash Join | 500,000 | 500,000 | 32,556.13 | 24,332.13 |
| `q11-join-four` | PhysicalProject | Hash Join | 385,371 | 379,530 | 37,073.25 | 25,952.93 |
| `q12-join-four-selective` | PhysicalProject | Hash Join | 6,555 | 6,275 | 23,890.21 | 10,691.52 |
| `q13-aggregate` | PhysicalProject | Aggregate | 30 | 30 | 1,564.38 | 1,172.59 |
| `q14-aggregate-join` | PhysicalProject | Aggregate | 30 | 30 | 11,619.14 | 6,434.83 |
| `q15-sort-limit` | PhysicalLimit | Limit | 10 | 10 | 8,868.85 | 0.93 |
| `q16-self-join` | PhysicalProject | Hash Join | 50,000 | 50,000 | 4,503.00 | 2,884.26 |
| `q17-no-statistics` | PhysicalProject | Hash Join | 175,219 | 190,508 | 9,686.63 | 5,780.38 |
| `q18-skew` | PhysicalProject | Bitmap Heap Scan | 1,650 | 8,727 | 1,193.12 | 773.01 |
| `q19-long-tail` | PhysicalProject | Seq Scan | 190,081 | 101,575 | 4,446.20 | 3,971.00 |
| `q20-already-optimal` | PhysicalProject | Seq Scan | 44,090 | 47,627 | 1,299.23 | 1,189.00 |

20 of 20 queries planned on both sides.

The two cost columns are **not** comparable and no ratio between them is given.
They are included so the shapes can be read side by side, not so they can be
divided.

### Where the two planners disagree about row counts

Row counts *are* comparable. A large gap is a statement about our estimator, since
PostgreSQL has per-column histograms and most-common-value lists and we have a
distinct count and a range.

| Query | Our rows | PostgreSQL rows | Ratio (ours ÷ its) |
|---|---:|---:|---:|
| `q01-scan` | 50,000 | 50,000 | 1.00× |
| `q02-filter-selective` | 1,650 | 1,232 | 1.34× |
| `q03-filter-broad` | 47,646 | 48,843 | 0.98× |
| `q04-filter-conjunction` | 1,337 | 2,263 | 0.59× |
| `q05-pushdown` | 173,551 | 172,191 | 1.01× |
| `q06-pushdown-one-side` | 76,305 | 55,908 | 1.36× |
| `q07-or-into-join` | 54,593 | 150,489 | **0.36×** |
| `q08-pruning` | 50,000 | 140,020 | **0.36×** |
| `q09-join-two` | 198,704 | 200,000 | 0.99× |
| `q10-join-three` | 500,000 | 500,000 | 1.00× |
| `q11-join-four` | 385,371 | 379,530 | 1.02× |
| `q12-join-four-selective` | 6,555 | 6,275 | 1.04× |
| `q13-aggregate` | 30 | 30 | 1.00× |
| `q14-aggregate-join` | 30 | 30 | 1.00× |
| `q15-sort-limit` | 10 | 10 | 1.00× |
| `q16-self-join` | 50,000 | 50,000 | 1.00× |
| `q17-no-statistics` | 175,219 | 190,508 | 0.92× |
| `q18-skew` | 1,650 | 8,727 | **0.19×** |
| `q19-long-tail` | 190,081 | 101,575 | 1.87× |
| `q20-already-optimal` | 44,090 | 47,627 | 0.93× |

Bold marks a disagreement of more than twofold in either direction.

### What the row-count comparison shows

Of the 20 queries both planners estimated, **15 are within
1.5× of PostgreSQL** and **17 within 2×**. For an estimator working from
one distinct count and one min/max per column, against one with per-column
histograms and most-common-value lists, that is the result worth reporting — and it
is also why the misses below are interesting rather than embarrassing.

**Largest underestimate: `q18-skew` at 0.19×**
(1,650 against 8,727).
This is the uniformity assumption. Our selectivity for an equality predicate is
`(1 − nullFrac) / NDV`, which gives the *average* bucket; the column is
deliberately skewed, so the value asked about is far more common than average.
PostgreSQL has the value in its most-common-value list and reads the frequency
off directly.

**Largest overestimate: `q19-long-tail` at 1.87×**
(190,081 against 101,575).
This is linear interpolation over min/max. For a range predicate we assume values
are spread evenly between the two endpoints; the column has a long tail, so the
fraction of the *range* above the threshold is much larger than the fraction of
the *rows*. A histogram follows the shape and does not make this mistake.

Both failures were predicted from the formulas before any measurement existed —
they are the documented price of the two assumptions, now with numbers attached.


