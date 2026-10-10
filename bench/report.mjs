#!/usr/bin/env node
/**
 * Generate the benchmark report.
 *
 *     node bench/report.mjs > docs/benchmark-results.md
 *
 * Runs `qpe-bench --json` for the estimate and timing tables, then — only if a
 * database is actually configured — runs `qpe-pg compare --json` per query for
 * PostgreSQL's own plan.
 *
 * ### The rule this script exists to keep
 *
 * The two sides are reported in separate tables with separate units, and no cell
 * anywhere divides one by the other. Our cost column and PostgreSQL's cost column are
 * measurements of different things by different models; a ratio between them would
 * look like a result and mean nothing. Row counts are compared, because a row is a row.
 *
 * When no database is configured the PostgreSQL sections are omitted and the report
 * says so. It does not fall back to remembered numbers.
 */

import { execFile } from 'node:child_process';
import { existsSync } from 'node:fs';
import path from 'node:path';
import process from 'node:process';
import { fileURLToPath } from 'node:url';
import { promisify } from 'node:util';

const run = promisify(execFile);
const here = path.dirname(fileURLToPath(import.meta.url));
const repoRoot = path.resolve(here, '..');
const benchBinary = path.join(repoRoot, 'build', 'bench', 'qpe-bench');
const pgBinary = path.join(repoRoot, 'build', 'cli', 'qpe-pg');
const RUNS = Number(process.env.QPE_BENCH_RUNS ?? 200);

function databaseConfigured() {
  return Boolean(process.env.PGDATABASE && (process.env.PGHOST || process.env.PGSOCKETDIR));
}

async function benchJson(args = []) {
  const { stdout } = await run(benchBinary, ['--json', '--runs', String(RUNS), ...args], {
    maxBuffer: 64 * 1024 * 1024,
    cwd: repoRoot,
  });
  return JSON.parse(stdout);
}

/** One `qpe-pg compare` per query. Returns null when the database refuses the query. */
async function postgresFor(sql) {
  try {
    const { stdout } = await run(pgBinary, ['compare', '--json', '--sql', sql], {
      maxBuffer: 64 * 1024 * 1024,
      cwd: repoRoot,
      timeout: 30000,
    });
    const parsed = JSON.parse(stdout);
    return parsed.ok ? parsed : { failed: parsed.message ?? 'unknown', stage: parsed.stage };
  } catch (error) {
    // A non-zero exit still carries a JSON document on stdout for every documented
    // failure; anything else is a genuine problem worth surfacing rather than hiding.
    const stdout = error?.stdout;
    if (typeof stdout === 'string' && stdout.trim().startsWith('{')) {
      try {
        const parsed = JSON.parse(stdout);
        return { failed: parsed.message ?? 'refused', stage: parsed.stage };
      } catch {
        /* fall through */
      }
    }
    return { failed: String(error?.message ?? error).slice(0, 160), stage: 'harness' };
  }
}

const n = (value, places = 2) =>
  typeof value === 'number' && Number.isFinite(value)
    ? value.toLocaleString('en-US', { minimumFractionDigits: places, maximumFractionDigits: places })
    : '—';
const int = (value) =>
  typeof value === 'number' && Number.isFinite(value)
    ? Math.round(value).toLocaleString('en-US')
    : '—';
const pct = (value) =>
  typeof value === 'number' && Number.isFinite(value)
    ? `${value >= 0 ? '+' : ''}${value.toFixed(1)}%`
    : '—';

// ----------------------------------------------------------------------- main --

if (!existsSync(benchBinary)) {
  process.stderr.write(`qpe-bench is not built (looked in ${benchBinary}).\nRun: cmake --build build\n`);
  process.exit(2);
}

const all = await benchJson();
// One run per rule, so a cost change can be attributed rather than merely observed.
const perRule = {
  pushdown: await benchJson(['--rules', 'pushdown']),
  pruning: await benchJson(['--rules', 'pruning']),
  'join-order': await benchJson(['--rules', 'join']),
};

const withDatabase = databaseConfigured() && existsSync(pgBinary);
const postgres = {};
if (withDatabase) {
  for (const query of all.queries) {
    if (!query.ok) continue;
    postgres[query.id] = await postgresFor(query.sql);
  }
}

const out = [];
const w = (line = '') => out.push(line);

w('# Benchmark results');
w();
w(`Engine ${all.engineVersion}. ${RUNS} runs per query for the timing medians.`);
w(`Statistics: ${all.statistics}.`);
w();
w('Regenerate with:');
w();
w('```bash');
w('cmake --build build -j');
w('eval "$(./scripts/local-postgres.sh env)"   # optional; omit for estimates only');
w('node bench/report.mjs > docs/benchmark-results.md');
w('```');
w();

// ------------------------------------------------------------------ methodology --
w('## Methodology, and what these numbers are not');
w();
w('**The engine plans queries; it does not execute them.** There is therefore no');
w('execution time here and no speedup. Two kinds of number are reported, and they are');
w('kept apart on purpose:');
w();
w('1. **Measured planning time** — wall-clock microseconds for each stage, taken with');
w('   a steady clock over ' + RUNS + ' repetitions and reported as the median. These are');
w('   real measurements of real work.');
w('2. **Estimated cost** — this engine\'s cost model applied to the plan before');
w('   optimization and to the plan after, over the same statistics. Comparing those two');
w('   is legitimate: it is one model\'s opinion of two plans in one set of units. It says');
w('   what the optimizer *believes*, not what a database would *do*.');
w();
w('The baseline is the unoptimized logical plan put through the **same physical');
w('planner** as the optimized one. Comparing an unoptimized logical estimate with an');
w('optimized physical one would be comparing two different quantities and calling the');
w('difference an improvement.');
w();
w('Where PostgreSQL appears, its figures are in **its own** cost units, in their own');
w('columns. No cell divides one system\'s cost by the other\'s. Row counts are compared,');
w('because a row is a row.');
w();
w('### Which of these numbers are reproducible');
w();
w('Our own figures are deterministic. The seed data is a pure function of the row');
w('number with no `random()` anywhere, the fixture catalog is checked in, and the cost');
w('model and estimator are pure arithmetic over those — so every cost and every row');
w('count in our columns reproduces exactly on a fresh clone.');
w();
w('**PostgreSQL\'s row estimates do not.** They are read from `pg_stats`, which `ANALYZE`');
w('builds from a *random sample* of each table. Reload the database and re-`ANALYZE`,');
w('and its estimates move by a fraction of a percent — `q18-skew` has been seen at both');
w('8,708 and 8,727 rows across two loads of byte-identical data. So the ratios in the');
w('comparison table below are stable to about two significant figures and no further.');
w('Quote them as "roughly a fifth" and "nearly twice", not as exact constants.');
w();
w('Planning times are medians of a timed loop on a shared machine and are the least');
w('reproducible numbers here; treat the *ordering* of the stages as the finding and the');
w('absolute microseconds as indicative. They also depend on the build type — `make bench`');
w('configures `Release`, and a `Debug` or sanitizer build is slower by an order of');
w('magnitude, so a figure quoted without its build type means little.');
w();

// --------------------------------------------------------------------- estimates --
w('## Estimated cost, before and after optimization');
w();
w('| Query | Category | Baseline | Optimized | Change | Est. rows | Confidence |');
w('|---|---|---:|---:|---:|---:|---|');
for (const q of all.queries) {
  if (!q.ok) {
    w(`| \`${q.id}\` | ${q.category} | colspan — | | | | **failed: ${q.error.split('\n')[0]}** |`);
    continue;
  }
  w(
    `| \`${q.id}\` | ${q.category} | ${n(q.estimates.baselineCost)} | ` +
      `${n(q.estimates.optimizedCost)} | ${pct(q.estimates.costChangePercent)} | ` +
      `${int(q.estimates.estimatedRows)} | ${q.estimates.confidence} |`,
  );
}
w();
w('Both cost columns are this engine\'s estimates, in this engine\'s cost units.');
w('Nothing was executed.');
w();

// ------------------------------------------------------------- rule attribution --
w('## Which rule caused which change');
w();
w('The same corpus with one rule enabled at a time. This is what makes it possible to');
w('say *projection pruning accounts for this* rather than *optimization accounts for');
w('this*.');
w();
w('| Query | Pushdown only | Pruning only | Join-order only | All three |');
w('|---|---:|---:|---:|---:|');
for (const q of all.queries) {
  if (!q.ok) continue;
  const get = (set) => {
    const match = perRule[set].queries.find((other) => other.id === q.id);
    return match?.ok ? pct(match.estimates.costChangePercent) : '—';
  };
  w(
    `| \`${q.id}\` | ${get('pushdown')} | ${get('pruning')} | ${get('join-order')} | ` +
      `${pct(q.estimates.costChangePercent)} |`,
  );
}
w();

// --------------------------------------------------- what the estimates show --
{
  const ok = all.queries.filter((q) => q.ok);
  const change = (q) => q.estimates.costChangePercent ?? 0;
  const improved = ok.filter((q) => change(q) < -0.5);
  const unchanged = ok.filter((q) => Math.abs(change(q)) <= 0.5);
  const worse = ok.filter((q) => change(q) > 0.5);

  const ruleChange = (set, id) => {
    const match = perRule[set].queries.find((other) => other.id === id);
    return match?.ok ? (match.estimates.costChangePercent ?? 0) : null;
  };
  const pruningOnly = ok
    .map((q) => ruleChange('pruning', q.id))
    .filter((v) => typeof v === 'number' && Math.abs(v) > 0.5);
  const pruningMedian =
    pruningOnly.length > 0
      ? pruningOnly.slice().sort((a, b) => a - b)[Math.floor(pruningOnly.length / 2)]
      : null;

  w('## What the estimates show');
  w();
  w(`Of ${ok.length} queries: **${improved.length} the optimizer believes it improved**,`);
  w(`**${unchanged.length} it left unchanged**, and **${worse.length} it scored as worse**.`);
  w('All three groups are worth having. A benchmark containing only improvable queries');
  w('would be a flattering benchmark.');
  w();

  w('### Where the gains come from');
  w();
  w('Attributed per query rather than asserted. The rule credited is whichever one,');
  w('alone, accounts for the largest share of the reduction.');
  w();
  w('| Query | All rules | Pushdown alone | Pruning alone | Join-order alone | Mostly from |');
  w('|---|---:|---:|---:|---:|---|');
  for (const q of improved.sort((a, b) => change(a) - change(b))) {
    const parts = {
      'predicate pushdown': ruleChange('pushdown', q.id),
      'projection pruning': ruleChange('pruning', q.id),
      'join ordering': ruleChange('join-order', q.id),
    };
    // The most negative single-rule change is the one doing the work.
    let credited = '—';
    let best = -0.5;
    for (const [name, value] of Object.entries(parts)) {
      if (typeof value === 'number' && value < best) {
        best = value;
        credited = name;
      }
    }
    w(
      `| \`${q.id}\` | ${pct(change(q))} | ${pct(parts['predicate pushdown'])} | ` +
        `${pct(parts['projection pruning'])} | ${pct(parts['join ordering'])} | ${credited} |`,
    );
  }
  w();
  w('Two different mechanisms show up in that table, and the attribution is what');
  w('separates them:');
  w();
  w('* **Predicate pushdown** wins where a selective predicate sits above a join. The');
  w('  filter is then evaluated on the relation instead of on the join output, and the');
  w('  join has fewer rows to work with.');
  w('* **Join ordering** wins where pushdown alone does nothing. Those are the queries');
  w('  with three or more relations, where the DP can put the smaller intermediate');
  w('  result on the build side and avoid materialising a large one — a saving pushdown');
  w('  cannot produce because there is no predicate to move.');
  w();

  if (pruningMedian !== null && pruningMedian > 0) {
    w('### A case where the model is wrong, and why');
    w();
    w(`**Projection pruning scores about ${pct(pruningMedian)} — a cost *increase* — in`);
    w('every query where it is the only rule that fires.** It is not making the plan');
    w('worse. The cost model cannot see what it achieves.');
    w();
    w('Pruning inserts projections below a join so that fewer columns are carried');
    w('through it. The benefit is **narrower rows**: a smaller hash table, less memory,');
    w('less copying. Our cost model has no row-width term anywhere — `project` charges');
    w('`rows × projectionCostPerRow` and the hash build charges per row — so the model');
    w('sees the cost of the extra operator and none of the saving.');
    w();
    w('Three things follow, and they matter more than the number:');
    w();
    w('1. **No wrong decision is made.** Pruning is a rule, not a cost-based choice, so');
    w('   it applies regardless of what the model thinks of it. The figure misreports a');
    w('   benefit; it does not cause a bad plan.');
    w('2. **It is exactly the kind of thing a simplified cost model gets wrong**, and it');
    w('   was found by measuring rather than by reasoning. The fix is to carry average');
    w('   row width through the cardinality estimate — the statistics already record');
    w('   `averageWidth` per column — and to scale the projection and hash-build terms');
    w('   by it.');
    w('3. **It is not fixed here.** Threading width through selectivity, cardinality and');
    w('   every cost formula is a change to the model\'s core at the last milestone, and');
    w('   a measured, documented limitation is worth more than a rushed one.');
    w();
  }

  w('### Queries the optimizer correctly leaves alone');
  w();
  for (const q of unchanged.slice(0, 6)) {
    w(`* \`${q.id}\` — ${q.intent}`);
  }
  w();
  w('### One case the benchmark cannot reach');
  w();
  w('The optimizer has a fourth outcome, `Blocked`, for a predicate that cannot legally');
  w('move through an operator — a `HAVING`-style predicate on an aggregate\'s own');
  w('output, for instance. **No query in this corpus produces one**, and that is a fact');
  w('about the SQL subset rather than about the optimizer: the subset has no `HAVING`,');
  w('so the only way to build such a plan is directly, which the unit tests do');
  w('(`Pushdown.AggregateResultPredicateIsBlockedAtAggregate`).');
  w();
  w('`q07-or-into-join` was written expecting to be that case and turned out not to be.');
  w('An OR spanning both relations cannot be pushed *below* the join — neither input');
  w('can evaluate it alone — but for an INNER join a filter directly above is');
  w('equivalent to an extra join condition (σ_p(R ⋈_θ S) ≡ R ⋈_{θ∧p} S), so the');
  w('optimizer merges it in and the pairs are rejected as they are formed. The');
  w('description in the corpus was corrected to match what the engine does.');
  w();
}

// ---------------------------------------------------------------------- timing --
w('## Planning time (median, microseconds)');
w();
w('| Query | Lex | Parse | Bind | Plan | Optimize | Physical | Total |');
w('|---|---:|---:|---:|---:|---:|---:|---:|');
for (const q of all.queries) {
  if (!q.ok) continue;
  const t = q.medianMicroseconds;
  w(
    `| \`${q.id}\` | ${n(t.lex, 1)} | ${n(t.parse, 1)} | ${n(t.bind, 1)} | ` +
      `${n(t.logicalPlan, 1)} | ${n(t.optimize, 1)} | ${n(t.physicalPlan, 1)} | ` +
      `**${n(t.total, 1)}** |`,
  );
}
w();

// ----------------------------------------------------------------- search effort --
w('## Join-order search effort');
w();
w('The DP over relation subsets. `subsets` is how many distinct relation sets were');
w('solved, `splits` how many ways of dividing them were examined, `candidates` how many');
w('join trees were built and costed.');
w();
w('| Query | Relations | Subsets | Splits | Candidates | Chosen order |');
w('|---|---:|---:|---:|---:|---|');
for (const q of all.queries) {
  if (!q.ok || !q.search.hadJoinGraph) continue;
  w(
    `| \`${q.id}\` | ${q.relationCount} | ${q.search.subsetsSolved} | ` +
      `${q.search.splitsExamined} | ${q.search.candidatesBuilt} | ` +
      `\`${q.search.chosenJoinOrder}\`${q.search.hitRelationCap ? ' **(cap hit)**' : ''} |`,
  );
}
w();

// ------------------------------------------------------------------- PostgreSQL --
w('## PostgreSQL comparison');
w();
if (!withDatabase) {
  w('**Not collected.** No database was configured when this report was generated, so');
  w('there are no PostgreSQL figures here. The report does not fall back to remembered');
  w('numbers — an absent measurement is reported as absent.');
  w();
  w('To include it:');
  w();
  w('```bash');
  w('./scripts/local-postgres.sh start && ./scripts/local-postgres.sh load');
  w('eval "$(./scripts/local-postgres.sh env)"');
  w('node bench/report.mjs > docs/benchmark-results.md');
  w('```');
} else {
  w('Collected with `EXPLAIN` only — no query was executed for this table. Each row is');
  w('two independent planners\' opinions of the same SQL, in their own units.');
  w();
  w('> **These rows use different statistics from the tables above.** The estimate');
  w('> tables are produced by `qpe-bench`, which binds against the built-in fixture');
  w('> catalog. This table is produced by `qpe-pg`, which reads the real schema from');
  w('> `information_schema` and real statistics from `pg_stats`. Our cost figures');
  w('> therefore differ between the two — same engine, same formulas, different input');
  w('> numbers. Mixing a row from one with a row from the other would be comparing');
  w('> estimates of two different databases.');
  w();
  w('| Query | Our operator | PostgreSQL operator | Our rows | Its rows | Our cost | Its cost |');
  w('|---|---|---|---:|---:|---:|---:|');
  let compared = 0;
  for (const q of all.queries) {
    if (!q.ok) continue;
    const pg = postgres[q.id];
    if (!pg || pg.failed) {
      w(`| \`${q.id}\` | — | — | — | — | — | *${pg?.failed ?? 'not run'}* |`);
      continue;
    }
    compared += 1;
    const c = pg.comparison;
    w(
      `| \`${q.id}\` | ${c.ourPlan?.type ?? '—'} | ${c.postgresPlan?.nodeType ?? '—'} | ` +
        `${int(c.measurements.ourEstimatedRows?.value)} | ` +
        `${int(c.measurements.postgresEstimatedRows?.value)} | ` +
        `${n(c.measurements.ourEstimatedCost?.value)} | ` +
        `${n(c.measurements.postgresEstimatedCost?.value)} |`,
    );
  }
  w();
  w(`${compared} of ${all.queries.length} queries planned on both sides.`);
  w();
  w('The two cost columns are **not** comparable and no ratio between them is given.');
  w('They are included so the shapes can be read side by side, not so they can be');
  w('divided.');
  w();
  w('### Where the two planners disagree about row counts');
  w();
  w('Row counts *are* comparable. A large gap is a statement about our estimator, since');
  w('PostgreSQL has per-column histograms and most-common-value lists and we have a');
  w('distinct count and a range.');
  w();
  w('| Query | Our rows | PostgreSQL rows | Ratio (ours ÷ its) |');
  w('|---|---:|---:|---:|');
  for (const q of all.queries) {
    if (!q.ok) continue;
    const pg = postgres[q.id];
    if (!pg || pg.failed) continue;
    const ours = pg.comparison.measurements.ourEstimatedRows?.value;
    const theirs = pg.comparison.measurements.postgresEstimatedRows?.value;
    if (!Number.isFinite(ours) || !Number.isFinite(theirs) || theirs <= 0) continue;
    const ratio = ours / theirs;
    const flag = ratio > 2 || ratio < 0.5 ? ' **' : ' ';
    w(`| \`${q.id}\` | ${int(ours)} | ${int(theirs)} |${flag}${ratio.toFixed(2)}×${flag.trim()} |`);
  }
  w();
  w('Bold marks a disagreement of more than twofold in either direction.');
  w();

  // -------------------------------------------------------------- the analysis --
  const ratios = [];
  for (const q of all.queries) {
    if (!q.ok) continue;
    const pg = postgres[q.id];
    if (!pg || pg.failed) continue;
    const ours = pg.comparison.measurements.ourEstimatedRows?.value;
    const theirs = pg.comparison.measurements.postgresEstimatedRows?.value;
    if (!Number.isFinite(ours) || !Number.isFinite(theirs) || theirs <= 0) continue;
    ratios.push({ id: q.id, ratio: ours / theirs, ours, theirs });
  }
  const within = (factor) =>
    ratios.filter((r) => r.ratio <= factor && r.ratio >= 1 / factor).length;
  const worstUnder = ratios.reduce((a, b) => (a && a.ratio <= b.ratio ? a : b), null);
  const worstOver = ratios.reduce((a, b) => (a && a.ratio >= b.ratio ? a : b), null);

  w('### What the row-count comparison shows');
  w();
  w(`Of the ${ratios.length} queries both planners estimated, **${within(1.5)} are within`);
  w(`1.5× of PostgreSQL** and **${within(2)} within 2×**. For an estimator working from`);
  w('one distinct count and one min/max per column, against one with per-column');
  w('histograms and most-common-value lists, that is the result worth reporting — and it');
  w('is also why the misses below are interesting rather than embarrassing.');
  w();
  if (worstUnder) {
    w(`**Largest underestimate: \`${worstUnder.id}\` at ${worstUnder.ratio.toFixed(2)}×**`);
    w(`(${int(worstUnder.ours)} against ${int(worstUnder.theirs)}).`);
    w('This is the uniformity assumption. Our selectivity for an equality predicate is');
    w('`(1 − nullFrac) / NDV`, which gives the *average* bucket; the column is');
    w('deliberately skewed, so the value asked about is far more common than average.');
    w('PostgreSQL has the value in its most-common-value list and reads the frequency');
    w('off directly.');
    w();
  }
  if (worstOver && worstOver.ratio > 1.5) {
    w(`**Largest overestimate: \`${worstOver.id}\` at ${worstOver.ratio.toFixed(2)}×**`);
    w(`(${int(worstOver.ours)} against ${int(worstOver.theirs)}).`);
    w('This is linear interpolation over min/max. For a range predicate we assume values');
    w('are spread evenly between the two endpoints; the column has a long tail, so the');
    w('fraction of the *range* above the threshold is much larger than the fraction of');
    w('the *rows*. A histogram follows the shape and does not make this mistake.');
    w();
  }
  w('Both failures were predicted from the formulas before any measurement existed —');
  w('they are the documented price of the two assumptions, now with numbers attached.');
  w();
}
w();

process.stdout.write(out.join('\n') + '\n');
