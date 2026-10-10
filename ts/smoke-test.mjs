#!/usr/bin/env node
/**
 * WebAssembly smoke test.
 *
 * Loads the module the way a frontend would, runs the Milestone 7 worked example, and
 * checks that every stage the contract promises is actually present and well-formed.
 *
 *   node ts/smoke-test.mjs
 *
 * ### Why plain Node and not a test framework
 *
 * This runs *before* any frontend exists, and its job is to answer one question: does
 * the boundary work at all? A framework would add a dependency and a config file to
 * discover and report tests that a `for` loop reports just as clearly. The C++ side
 * already has 500-odd GoogleTest cases covering the engine's behaviour, including the
 * C ABI itself; this checks the part those cannot — the actual wasm module, loaded from
 * disk, called across the boundary, with its JSON parsed by a JavaScript runtime.
 *
 * Exits non-zero on the first failure, so `make test` and CI fail loudly.
 */

import { readFile } from 'node:fs/promises';
import { fileURLToPath } from 'node:url';
import { dirname, join } from 'node:path';

const here = dirname(fileURLToPath(import.meta.url));
const repoRoot = join(here, '..');
const wasmPath = join(repoRoot, 'wasm', 'dist', 'qpe.wasm');

let passed = 0;
let failed = 0;

function check(description, condition, detail = '') {
  if (condition) {
    passed++;
    console.log(`  ok   ${description}`);
  } else {
    failed++;
    console.log(`  FAIL ${description}${detail ? `\n       ${detail}` : ''}`);
  }
}

function section(title) {
  console.log(`\n${title}`);
}

// --------------------------------------------------------------------- loading --

/**
 * Instantiate the standalone wasi module.
 *
 * Mirrors `ts/src/queryEngine.ts` rather than importing it, because importing a .ts file
 * from plain Node needs a loader and the point of this script is to have no build step.
 * The duplication is about twenty lines and is checked by the typecheck step running
 * over the real wrapper.
 */
async function loadEngine() {
  let bytes;
  try {
    bytes = await readFile(wasmPath);
  } catch {
    console.error(
      `Could not read ${wasmPath}\n` +
        `Build the module first:  ./scripts/build-wasm.sh\n` +
        `(The C++ test suite covers the same C ABI natively and does not need it.)`,
    );
    process.exit(2);
  }

  const module = await WebAssembly.compile(bytes);

  // Build the WASI import table from the MODULE'S OWN declared imports.
  //
  // A standalone wasi module links libc, and libc references the whole WASI
  // preview1 surface — 43 functions — whether or not the program calls any of them.
  // Our engine calls none: it opens no file, reads no clock, takes no argument and
  // makes no socket. So every import can be a stub, and generating them from
  // `WebAssembly.Module.imports()` is better than hand-listing them: the list cannot
  // drift out of date, and it works unchanged in Node and in a browser with no
  // dependency on a WASI polyfill.
  //
  // Stubs return 52 (ENOSYS, "function not supported"), which is a defined WASI
  // errno — so if the engine ever did reach one, it would get a clean failure rather
  // than a plausible-looking zero.
  const ENOSYS = 52;
  const imports = {};
  for (const descriptor of WebAssembly.Module.imports(module)) {
    imports[descriptor.module] ??= {};
    if (descriptor.kind !== 'function') continue;
    if (descriptor.name === 'proc_exit') {
      // What abort() becomes. It must raise something visible: returning would let
      // the module carry on in an undefined state.
      imports[descriptor.module][descriptor.name] = (code) => {
        throw new Error(`engine aborted, exit code ${code}`);
      };
    } else {
      imports[descriptor.module][descriptor.name] = () => ENOSYS;
    }
  }

  const instance = await WebAssembly.instantiate(module, imports);
  const e = instance.exports;

  const encoder = new TextEncoder();
  const decoder = new TextDecoder();

  const writeString = (text) => {
    const data = encoder.encode(text);
    const pointer = e.malloc(data.length + 1);
    if (pointer === 0) throw new Error('malloc failed');
    const view = new Uint8Array(e.memory.buffer, pointer, data.length + 1);
    view.set(data);
    view[data.length] = 0;
    return pointer;
  };

  const readString = (pointer) => {
    if (pointer === 0) return '';
    // A fresh view every time: growing the module's memory detaches the old buffer.
    const bytes = new Uint8Array(e.memory.buffer);
    let end = pointer;
    while (bytes[end] !== 0) end++;
    return decoder.decode(bytes.subarray(pointer, end));
  };

  return {
    analyze(sql, options = {}) {
      const sqlPointer = writeString(sql);
      const optionsPointer = writeString(JSON.stringify(options));
      const resultPointer = e.qpe_analyze_query(sqlPointer, optionsPointer);
      const json = readString(resultPointer);
      e.qpe_free(resultPointer);
      e.free(sqlPointer);
      e.free(optionsPointer);
      return JSON.parse(json);
    },
    checkPolicy(sql) {
      const sqlPointer = writeString(sql);
      const resultPointer = e.qpe_check_policy(sqlPointer);
      const json = readString(resultPointer);
      e.qpe_free(resultPointer);
      e.free(sqlPointer);
      return JSON.parse(json);
    },
    engineVersion: () => readString(e.qpe_engine_version()),
    contractVersion: () => e.qpe_contract_version(),
    memoryBytes: () => e.memory.buffer.byteLength,
  };
}

// ----------------------------------------------------------------------- main ---

const engine = await loadEngine();

section('Module');
check('engine version is reported', /^\d+\.\d+\.\d+$/.test(engine.engineVersion()),
  `got "${engine.engineVersion()}"`);
check('contract version is 1', engine.contractVersion() === 1,
  `got ${engine.contractVersion()}`);

// ---- the Milestone 7 worked example ----
section('Worked example: SELECT u.name, o.amount FROM users u JOIN orders o ...');

const sql = `SELECT u.name, o.amount
             FROM users u
             JOIN orders o ON u.id = o.user_id
             WHERE u.age > 25
             AND o.amount > 100`;

const result = engine.analyze(sql, { includeTokens: true, includeEnumerationTrace: true });

check('analysis succeeded', result.success === true,
  result.success ? '' : JSON.stringify(result.error));

if (!result.success) {
  console.error('\nThe worked example failed; the remaining checks cannot run.');
  process.exit(1);
}

check('tokens present when requested', Array.isArray(result.tokens) && result.tokens.length > 10,
  `got ${result.tokens?.length} tokens`);
check('AST present', typeof result.ast === 'object' && result.ast !== null);
check('relational algebra present',
  typeof result.relationalAlgebra?.notation === 'string' &&
  result.relationalAlgebra.notation.length > 0,
  result.relationalAlgebra?.notation);
check('logical plan present', result.logicalPlan?.type === 'LogicalProject',
  result.logicalPlan?.type);
check('optimized plan present', typeof result.optimizedPlan?.type === 'string');
check('physical plan present', typeof result.physicalPlan?.type === 'string',
  result.physicalPlan?.type);
check('cost summary present', typeof result.costSummary?.estimatedTotalCost === 'number',
  String(result.costSummary?.estimatedTotalCost));

// ---- the pipeline actually ran, not just produced shapes ----
section('The optimizer did its work');

const outcomes = new Set((result.optimization?.events ?? []).map((e) => e.outcome));
check('predicate pushdown fired', outcomes.has('Pushed'),
  `outcomes: ${[...outcomes].join(', ')}`);
check('projection pruning fired', outcomes.has('ColumnsPruned'));
check('the optimizer reached a fixpoint', result.optimization?.summary?.reachedFixpoint === true);
check('the optimizer did not fall back', result.optimization?.summary?.fellBack === false);
check('no validation errors', (result.optimization?.summary?.validationErrors ?? []).length === 0,
  JSON.stringify(result.optimization?.summary?.validationErrors));
check('validationErrors is present in the contract',
  Array.isArray(result.optimization?.summary?.validationErrors));
check('costs are real, not placeholders', result.optimization?.summary?.costEstimatesAreReal === true);
check('every event explains itself',
  (result.optimization?.events ?? []).every((e) => e.reason && e.reason.length > 20));

section('Physical planning chose an operator by cost');

const joins = [];
(function walk(node) {
  if (!node) return;
  if (node.type === 'PhysicalHashJoin' || node.type === 'PhysicalNestedLoopJoin') {
    joins.push(node);
  }
  (node.children ?? []).forEach(walk);
})(result.physicalPlan);

check('exactly one join in the physical plan', joins.length === 1, `found ${joins.length}`);
check('a hash join was selected', joins[0]?.type === 'PhysicalHashJoin', joins[0]?.type);
check('the rejected alternative was kept', (joins[0]?.rejectedAlternatives ?? []).length === 1);
check('the rejected alternative cost more',
  joins[0]?.rejectedAlternatives?.[0]?.cost?.totalCost > joins[0]?.cost?.totalCost,
  `chosen ${joins[0]?.cost?.totalCost} vs rejected ` +
    `${joins[0]?.rejectedAlternatives?.[0]?.cost?.totalCost}`);
check('a selection event was emitted',
  (result.physicalOperatorSelection ?? []).length === 1);
check('the selection event names both candidates',
  /PhysicalHashJoin/.test(result.physicalOperatorSelection?.[0]?.reason ?? '') &&
  /PhysicalNestedLoopJoin/.test(result.physicalOperatorSelection?.[0]?.reason ?? ''));

section('Estimates carry their provenance');

check('cardinality has a confidence', typeof result.physicalPlan?.cardinality?.confidence === 'string',
  result.physicalPlan?.cardinality?.confidence);
check('cardinality has a derivation',
  typeof result.physicalPlan?.cardinality?.derivation === 'string');
check('cost carries a units caveat',
  /cost units/.test(result.physicalPlan?.cost?.units ?? ''),
  result.physicalPlan?.cost?.units);
check('cost is never presented as time',
  !/millisecond|second/i.test(result.physicalPlan?.cost?.units ?? ''));
check('the fixture statistics are declared as such',
  result.costSummary?.usingSampleStatistics === true);
check('a warning says the statistics are the fixture',
  (result.warnings ?? []).some((w) => /sample statistics/i.test(w)),
  JSON.stringify(result.warnings));
check('every physical node has a cost breakdown',
  (function every(node) {
    if (!node) return false;
    if (!Array.isArray(node.costBreakdown) || node.costBreakdown.length === 0) return false;
    return (node.children ?? []).every(every);
  })(result.physicalPlan));

// ---- errors ----
section('Errors are structured, not thrown');

const parseError = engine.analyze('SELECT FROM users');
check('a parse error reports success: false', parseError.success === false);
check('a parse error is categorized ParseError', parseError.error?.type === 'ParseError',
  parseError.error?.type);
check('a parse error carries a line and column',
  typeof parseError.error?.line === 'number' && typeof parseError.error?.column === 'number',
  `${parseError.error?.line}:${parseError.error?.column}`);
check('a parse error lists all diagnostics', Array.isArray(parseError.diagnostics));
check('a diagnostic includes a rendered caret',
  /\^/.test(parseError.diagnostics?.[0]?.rendered ?? ''));

const semanticError = engine.analyze('SELECT nosuchcolumn FROM users');
check('an unknown column is a SemanticError', semanticError.error?.type === 'SemanticError',
  semanticError.error?.type);

const unsupported = engine.analyze('DROP TABLE users');
check('DROP is refused as UnsupportedQuery', unsupported.error?.type === 'UnsupportedQuery',
  unsupported.error?.type);
check('the refusal message is the documented one',
  /Only read-only SELECT queries are currently supported/.test(unsupported.error?.message ?? ''),
  unsupported.error?.message);

const empty = engine.analyze('');
check('an empty query fails cleanly', empty.success === false);

// A query that is valid SQL but outside the frozen subset.
const outsideSubset = engine.analyze('SELECT * FROM users UNION SELECT * FROM orders');
check('a query outside the subset fails without crashing', outsideSubset.success === false,
  JSON.stringify(outsideSubset.error?.type));

section('The advisory policy check');

const verdict = engine.checkPolicy('DELETE FROM users');
check('DELETE is not allowed', verdict.allowed === false);
check('DELETE is classified as a data modification', verdict.kind === 'data modification',
  verdict.kind);
check('the verdict says it is advisory only', /advisory|editor feedback/i.test(verdict.advisoryOnly ?? ''));

const analyzeVerdict = engine.checkPolicy('EXPLAIN ANALYZE SELECT 1 FROM users');
check('EXPLAIN ANALYZE is flagged as executing the query',
  analyzeVerdict.executesQuery === true);

const selectVerdict = engine.checkPolicy('SELECT name FROM users WHERE age > 20');
check('a plain SELECT is allowed', selectVerdict.allowed === true);
check('a plain SELECT does not execute anything', selectVerdict.executesQuery === false);

// ---- robustness ----
section('Robustness');

const before = engine.memoryBytes();
for (let i = 0; i < 300; i++) {
  const r = engine.analyze('SELECT u.name FROM users u WHERE u.age > ' + i);
  if (!r.success) {
    check(`iteration ${i} succeeded`, false, JSON.stringify(r.error));
    break;
  }
}
const after = engine.memoryBytes();
// The module holds no state between calls, so repeated analysis must not grow memory
// without bound. Some growth is normal (the allocator keeps its arenas), so this checks
// for a runaway rather than for zero.
check('300 analyses do not grow memory unboundedly', after <= before * 2,
  `${before} -> ${after} bytes`);

const deepQuery =
  'SELECT u.name FROM users u WHERE ' +
  Array.from({ length: 200 }, (_, i) => `u.age > ${i}`).join(' AND ');
const deep = engine.analyze(deepQuery);
check('a 200-conjunct predicate is handled', deep.success === true,
  JSON.stringify(deep.error));

const unicode = engine.analyze("SELECT u.name FROM users u WHERE u.city = 'Zürich'");
check('a non-ASCII literal round-trips', unicode.success === true);
check('the non-ASCII literal survives serialization',
  JSON.stringify(unicode).includes('Zürich'));

// ---- the wrapper's own loader ----
//
// Everything above instantiates the module with an import table THIS FILE builds. That
// is the right way to test the C ABI, and it is exactly why it could not catch a bug in
// `QueryEngine`'s own WASI stubs: the test was supplying the thing under test. It did
// not catch one, either — the wrapper hardcoded eleven stub names, was missing
// `fd_prestat_get` and `fd_prestat_dir_name`, and so failed to instantiate in a
// browser while all 51 checks here passed.
//
// The wrapper's loader is therefore tested in `web/src/engine/engineLoader.test.ts`,
// which runs under Vitest and can import TypeScript directly. Node cannot import
// `queryEngine.ts` here without a build step, and adding one to this file would make
// the C-ABI smoke test depend on a TypeScript toolchain it otherwise does not need.

// ---- summary ----
console.log(`\n${'='.repeat(64)}`);
console.log(`${passed} passed, ${failed} failed`);

if (failed === 0) {
  const p = result.physicalPlan;
  console.log(`\nWorked example result:`);
  console.log(`  plan root ......... ${p.type}`);
  console.log(`  estimated rows .... ${p.cardinality.estimatedRows}`);
  console.log(`  estimated cost .... ${p.cost.totalCost} cost units`);
  console.log(`  confidence ........ ${p.cardinality.confidence}`);
  console.log(`  join selected ..... ${joins[0].type} (build on ${joins[0].buildSide})`);
  console.log(`  alternative ....... ${joins[0].rejectedAlternatives[0].type} at ` +
              `${joins[0].rejectedAlternatives[0].cost.totalCost}`);
  console.log(`  events ............ ${result.optimization.events.length}`);
  console.log(`  module memory ..... ${(after / 1048576).toFixed(1)} MiB`);
}

process.exit(failed === 0 ? 0 : 1);
