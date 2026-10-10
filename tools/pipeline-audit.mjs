#!/usr/bin/env node
/**
 * Cross-stage consistency audit.
 *
 *     node tools/pipeline-audit.mjs
 *
 * ### What this is for, and why it is not a unit test
 *
 * Every stage of the pipeline has unit tests. What none of them can check is whether
 * the stages *agree with each other*: the binder's schema matching the planner's, the
 * physical plan's node count matching the number the cost summary reports, the
 * optimizer's events referring to nodes that exist. Those are properties of the whole
 * serialized document — the exact document the browser renders — and a disagreement
 * between two of them is how a UI ends up displaying a cost that contradicts the plan
 * beside it.
 *
 * So this runs the real WebAssembly module over a set of queries and asserts the
 * invariants that must hold *across* stages. It reads the same JSON the frontend reads,
 * through the same C ABI, so an invariant that holds here holds for the UI.
 *
 * The invariants are deliberately the ones that would be invisible in isolation. "The
 * cost summary says 8 physical nodes" is only wrong when the plan has 7, and only the
 * document knows both numbers.
 *
 * Exit code 0 when every invariant holds, 1 otherwise.
 */

import { readFile } from 'node:fs/promises';
import path from 'node:path';
import process from 'node:process';
import { fileURLToPath } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const repoRoot = path.resolve(here, '..');
const wasmPath = process.env.QPE_WASM ?? path.join(repoRoot, 'wasm', 'dist', 'qpe.wasm');

// ------------------------------------------------------------------ the queries --

/**
 * Chosen to exercise every operator and every rule, not to be realistic. A query that
 * exercises nothing is still worth including — "the optimizer correctly did nothing"
 * is an invariant too.
 */
const QUERIES = [
  ['scan', 'SELECT name FROM users'],
  ['filter', 'SELECT name FROM users WHERE age > 30'],
  ['filter-and', "SELECT name FROM users WHERE age > 30 AND city = 'city_1'"],
  ['filter-or', "SELECT name FROM users WHERE age > 30 OR city = 'city_1'"],
  [
    'join-pushdown',
    'SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id ' +
      'WHERE u.age > 25 AND o.amount > 100',
  ],
  [
    'join-no-pushdown',
    'SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id ' +
      "WHERE u.city = 'city_0' OR o.status = 'paid'",
  ],
  [
    'three-way',
    'SELECT u.name, p.name, i.quantity FROM users u ' +
      'JOIN orders o ON u.id = o.user_id ' +
      'JOIN order_items i ON i.order_id = o.id ' +
      'JOIN products p ON p.id = i.product_id WHERE u.age > 40',
  ],
  ['aggregate', 'SELECT u.city, COUNT(*) FROM users u GROUP BY u.city'],
  ['sort-limit', 'SELECT name, age FROM users ORDER BY age DESC LIMIT 10'],
  [
    'everything',
    'SELECT u.city, COUNT(*) FROM users u JOIN orders o ON u.id = o.user_id ' +
      "WHERE o.status = 'paid' AND u.age > 20 GROUP BY u.city ORDER BY u.city LIMIT 5",
  ],
  ['self-join', 'SELECT a.name, b.name FROM users a JOIN users b ON a.id = b.id'],
];

// ------------------------------------------------------------------- the engine --

async function loadEngine() {
  const bytes = await readFile(wasmPath);
  const module = await WebAssembly.compile(bytes);

  const ENOSYS = 52;
  const imports = {};
  for (const descriptor of WebAssembly.Module.imports(module)) {
    imports[descriptor.module] ??= {};
    if (descriptor.kind !== 'function') continue;
    imports[descriptor.module][descriptor.name] =
      descriptor.name === 'proc_exit'
        ? (code) => {
            throw new Error(`engine aborted, exit code ${code}`);
          }
        : () => ENOSYS;
  }

  const instance = await WebAssembly.instantiate(module, imports);
  const e = instance.exports;
  const encoder = new TextEncoder();
  const decoder = new TextDecoder();

  const write = (text) => {
    const data = encoder.encode(text);
    const pointer = e.malloc(data.length + 1);
    const view = new Uint8Array(e.memory.buffer, pointer, data.length + 1);
    view.set(data);
    view[data.length] = 0;
    return pointer;
  };

  const read = (pointer) => {
    const all = new Uint8Array(e.memory.buffer);
    let end = pointer;
    while (all[end] !== 0) end += 1;
    return decoder.decode(all.subarray(pointer, end));
  };

  return {
    analyze(sql) {
      const sqlPointer = write(sql);
      const optionsPointer = write(
        JSON.stringify({ includeRelationalAlgebra: true, includeCostBreakdown: true }),
      );
      const resultPointer = e.qpe_analyze_query(sqlPointer, optionsPointer);
      const json = read(resultPointer);
      e.qpe_free(resultPointer);
      e.free(sqlPointer);
      e.free(optionsPointer);
      return JSON.parse(json);
    },
    contractVersion: () => e.qpe_contract_version(),
    engineVersion: () => read(e.qpe_engine_version()),
  };
}

// ----------------------------------------------------------------- the checking --

let checks = 0;
const failures = [];

function check(label, condition, detail = '') {
  checks += 1;
  if (!condition) failures.push(`${label}${detail ? ` — ${detail}` : ''}`);
}

/** Walk any plan tree, logical or physical. */
function walk(node, visit) {
  if (!node) return;
  visit(node);
  for (const child of node.children ?? []) walk(child, visit);
}

function collect(node) {
  const out = [];
  walk(node, (n) => out.push(n));
  return out;
}

/** Every relation id a plan's nodes claim to cover. */
function relationsOf(root) {
  const relations = new Set();
  walk(root, (node) => {
    for (const relation of node.relations ?? []) relations.add(relation);
  });
  return relations;
}

/** Every column reference inside a bound expression, as `relation.columnIndex`. */
function columnsIn(expression, out = new Set()) {
  if (!expression || typeof expression !== 'object') return out;
  if (expression.type === 'ColumnRef') {
    out.add(`${expression.relation}.${expression.columnIndex}`);
  }
  for (const key of ['left', 'right', 'operand']) {
    if (expression[key]) columnsIn(expression[key], out);
  }
  for (const argument of expression.arguments ?? []) columnsIn(argument, out);
  return out;
}

/** Every predicate's rendered form, so a lost conjunct is visible. */
function predicatesOf(root) {
  const found = [];
  walk(root, (node) => {
    if (node.predicate?.display) found.push(node.predicate.display);
    if (node.condition?.display) found.push(node.condition.display);
  });
  return found;
}

/**
 * Split a rendered conjunction into its conjuncts.
 *
 * Crude on purpose: the engine renders `(a AND b)` with parentheses around each side,
 * and the audit only needs to know that no *atom* vanished, not to re-parse SQL.
 */
function conjuncts(display) {
  return display
    .split(/\sAND\s/)
    .map((part) => part.replace(/^[()\s]+|[()\s]+$/g, ''))
    .filter(Boolean);
}

function auditOne(name, sql, result) {
  const at = (label) => `[${name}] ${label}`;

  check(at('analysis succeeds'), result.success === true, result.success ? '' : result.error?.message);
  if (!result.success) return;

  const { logicalPlan, optimization, optimizedPlan, physicalPlan, costSummary } = result;

  // ---------------------------------------------------- the document is complete --
  check(at('has a logical plan'), Boolean(logicalPlan));
  check(at('has an optimized plan'), Boolean(optimizedPlan));
  check(at('has a physical plan'), Boolean(physicalPlan));
  check(at('has a cost summary'), Boolean(costSummary));
  check(
    at('the optimization block repeats the same optimized plan'),
    JSON.stringify(optimization.optimizedPlan) === JSON.stringify(optimizedPlan),
    'optimization.optimizedPlan and the top-level optimizedPlan must be the same tree',
  );
  check(
    at('the optimization block repeats the same original plan'),
    JSON.stringify(optimization.originalPlan) === JSON.stringify(logicalPlan),
    'optimization.originalPlan and logicalPlan must be the same tree',
  );

  const logicalNodes = collect(optimizedPlan);
  const physicalNodes = collect(physicalPlan);

  // ----------------------------------------- the counts the UI shows are the real ones --
  check(
    at('costSummary.logicalNodeCount matches the plan'),
    costSummary.logicalNodeCount === logicalNodes.length,
    `summary says ${costSummary.logicalNodeCount}, plan has ${logicalNodes.length}`,
  );
  check(
    at('costSummary.physicalNodeCount matches the plan'),
    costSummary.physicalNodeCount === physicalNodes.length,
    `summary says ${costSummary.physicalNodeCount}, plan has ${physicalNodes.length}`,
  );

  // --------------------------------- the headline figures match the plan's own root --
  check(
    at('costSummary rows match the physical root'),
    costSummary.estimatedRows === physicalPlan.cardinality.estimatedRows,
    `summary ${costSummary.estimatedRows} vs root ${physicalPlan.cardinality.estimatedRows}`,
  );
  check(
    at('costSummary total cost matches the physical root'),
    costSummary.estimatedTotalCost === physicalPlan.cost.totalCost,
    `summary ${costSummary.estimatedTotalCost} vs root ${physicalPlan.cost.totalCost}`,
  );
  check(
    at('costSummary startup cost matches the physical root'),
    costSummary.estimatedStartupCost === physicalPlan.cost.startupCost,
  );

  // ------------------------------------------- physical and logical plans line up --
  const logicalIds = new Set(logicalNodes.map((node) => node.id));
  for (const node of physicalNodes) {
    check(
      at(`physical #${node.id} implements a logical node that exists`),
      logicalIds.has(node.logicalNodeId),
      `logicalNodeId ${node.logicalNodeId} is not in the optimized plan`,
    );
  }
  check(
    at('the two roots describe the same output'),
    JSON.stringify(physicalPlan.outputSchema) === JSON.stringify(optimizedPlan.outputSchema),
    'the physical root must produce exactly the logical root\'s schema',
  );

  // ------------------------------------------------------ costs are monotonic up --
  //
  // With one exception, and it is a real one rather than a concession: a LIMIT can
  // stop its child early, so its total cost is legitimately LOWER than the cost of
  // running that child to completion. PostgreSQL's own EXPLAIN shows exactly this.
  // The invariant for a LIMIT is therefore an interval — it must cost at least the
  // child's startup (which is unavoidable) and at most the child's total (which is
  // what running it to completion would cost).
  //
  // The first version of this audit asserted plain monotonicity and flagged two
  // queries. The model was right and the invariant was wrong; stating it precisely
  // is the fix, and weakening it to `>= 0` would have thrown away the check.
  for (const node of physicalNodes) {
    const stopsChildEarly = node.type === 'PhysicalLimit';
    for (const child of node.children ?? []) {
      if (stopsChildEarly) {
        check(
          at(`#${node.id} (LIMIT) costs at least its child's startup`),
          node.cost.totalCost >= child.cost.startupCost - 1e-9,
          `${node.cost.totalCost} < child startup ${child.cost.startupCost}`,
        );
        check(
          at(`#${node.id} (LIMIT) costs no more than running its child fully`),
          node.cost.totalCost <= child.cost.totalCost + 1e-9,
          `${node.cost.totalCost} > child total ${child.cost.totalCost}`,
        );
      } else {
        check(
          at(`#${node.id} costs at least as much as its child #${child.id}`),
          node.cost.totalCost >= child.cost.totalCost - 1e-9,
          `${node.cost.totalCost} < ${child.cost.totalCost}`,
        );
      }
    }
    check(
      at(`#${node.id} startup cost does not exceed its total`),
      node.cost.startupCost <= node.cost.totalCost + 1e-9,
      `startup ${node.cost.startupCost} > total ${node.cost.totalCost}`,
    );
    check(
      at(`#${node.id} estimates at least one row`),
      node.cardinality.estimatedRows >= 1 - 1e-9,
      `rows ${node.cardinality.estimatedRows}`,
    );
    // `operatorOnlyCost` is cumulative minus the children's, so for a LIMIT it is
    // negative — and that negative number is informative: it is the work the limit
    // avoids. Any OTHER operator going negative would mean the cost model had lost
    // track of a child's contribution, which is why this is checked per operator
    // kind rather than globally relaxed.
    if (stopsChildEarly) {
      check(
        at(`#${node.id} (LIMIT) reports the work it avoids`),
        node.operatorOnlyCost <= 1e-6,
        `a limit that avoids no work should report ~0, got ${node.operatorOnlyCost}`,
      );
    } else {
      check(
        at(`#${node.id} reports its own cost non-negatively`),
        node.operatorOnlyCost >= -1e-6,
        `operatorOnlyCost ${node.operatorOnlyCost}`,
      );
    }
  }

  // ---------------------------------------- optimization preserved what it must --
  const before = relationsOf(logicalPlan);
  const after = relationsOf(optimizedPlan);
  check(
    at('no relation was dropped by optimization'),
    [...before].every((relation) => after.has(relation)),
    `before ${[...before]} after ${[...after]}`,
  );

  const predicatesBefore = predicatesOf(logicalPlan).flatMap(conjuncts);
  const predicatesAfter = new Set(predicatesOf(optimizedPlan).flatMap(conjuncts));
  for (const predicate of predicatesBefore) {
    check(
      at(`predicate survived optimization: ${predicate}`),
      predicatesAfter.has(predicate),
      `present before, absent after`,
    );
  }

  check(
    at('the output schema is unchanged by optimization'),
    JSON.stringify(logicalPlan.outputSchema) === JSON.stringify(optimizedPlan.outputSchema),
    'an optimizer may not change what the query returns',
  );

  // ----------------------------------- every event refers to a node that exists --
  const allIds = new Set([...logicalIds, ...collect(logicalPlan).map((node) => node.id)]);
  for (const event of optimization.events) {
    for (const id of event.affectedNodes ?? []) {
      check(
        at(`event ${event.sequence} (${event.rule}) names a real node`),
        allIds.has(id),
        `affectedNodes includes ${id}, which is in neither plan`,
      );
    }
    check(
      at(`event ${event.sequence} explains itself`),
      typeof event.reason === 'string' && event.reason.length > 0,
      'an event with no reason cannot be displayed honestly',
    );
  }

  // ------------------------------------------------- pruning kept what is needed --
  // Every column the root projects must still be produced by the optimized plan.
  const rootColumns = new Set(
    (optimizedPlan.projections ?? []).flatMap((p) => [...columnsIn(p)]),
  );
  const producedAnywhere = new Set();
  walk(optimizedPlan, (node) => {
    for (const column of node.outputSchema ?? []) {
      producedAnywhere.add(`${column.relation}.${column.columnIndex}`);
    }
  });
  for (const column of rootColumns) {
    check(
      at(`pruning kept output column ${column}`),
      producedAnywhere.has(column),
      'the root projects a column no node produces',
    );
  }

  // ------------------------------------------------------------- confidence ------
  const confidences = new Set(physicalNodes.map((node) => node.cardinality.confidence));
  check(
    at('every estimate carries a confidence'),
    [...confidences].every((c) =>
      ['from statistics', 'partially defaulted', 'defaulted'].includes(c),
    ),
    `saw ${[...confidences]}`,
  );
  // The summary must be the WORST of them, never the best.
  const rank = { 'from statistics': 0, 'partially defaulted': 1, defaulted: 2 };
  const worst = [...confidences].reduce((a, b) => (rank[a] >= rank[b] ? a : b));
  check(
    at('the summary confidence is the worst node confidence'),
    costSummary.confidence === worst,
    `summary ${costSummary.confidence}, worst node ${worst}`,
  );

  // ---------------------------------------------------------- the units caveat ---
  check(
    at('every cost object carries its units'),
    physicalNodes.every((node) => typeof node.cost.units === 'string' && node.cost.units.length > 0),
  );
  check(
    at('no field anywhere offers a cross-system ratio'),
    !/speedup|costRatio|timesFaster|percentFaster/i.test(JSON.stringify(result)),
  );
}

// ------------------------------------------------------------------------- main --

const engine = await loadEngine();
console.log(`Engine ${engine.engineVersion()}, contract v${engine.contractVersion()}`);
console.log(`Module: ${path.relative(repoRoot, wasmPath)}\n`);

for (const [name, sql] of QUERIES) {
  const result = engine.analyze(sql);
  auditOne(name, sql, result);
  const shape = result.success
    ? `${result.costSummary.physicalNodeCount} physical nodes, ` +
      `${result.optimization.events.length} events, ` +
      `${result.costSummary.estimatedRows.toFixed(0)} rows`
    : `FAILED: ${result.error.type}`;
  console.log(`  ${name.padEnd(18)} ${shape}`);
}

console.log(`\n${checks} invariants checked across ${QUERIES.length} queries`);

if (failures.length === 0) {
  console.log('All cross-stage invariants hold.');
  process.exit(0);
}

console.log(`\n${failures.length} FAILED:`);
for (const failure of failures) console.log(`  ${failure}`);
process.exit(1);
