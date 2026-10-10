#!/usr/bin/env node
/**
 * Regenerate the test fixtures from the real engine.
 *
 *     node src/test/generate-fixtures.mjs
 *
 * ### Why generated rather than written by hand
 *
 * A hand-written fixture encodes what I *believe* the engine emits. The component
 * tests would then pass against a belief, and the first field rename would leave them
 * passing while the app broke. These are the engine's actual output for real queries,
 * captured from the same WebAssembly module the browser loads.
 *
 * The cost is that a contract change requires re-running this. That is the right cost:
 * it makes the change visible in a diff instead of invisible in a green suite.
 *
 * The deliberately malformed fixtures further down are the exception — they are
 * written by hand, because the whole point of them is to be shapes the engine would
 * never produce.
 */

import { mkdir, readFile, writeFile } from 'node:fs/promises';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const repoRoot = path.resolve(here, '../../..');
const outputDir = path.join(here, 'fixtures');
const wasmPath = path.join(repoRoot, 'wasm', 'dist', 'qpe.wasm');

const QUERIES = {
  // The predicate-pushdown sample: a join, two filters that move, two projections the
  // pruner adds. The richest small plan the engine produces.
  join: 'SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id ' +
        'WHERE u.age > 25 AND o.amount > 100',
  // One scan, one projection. The smallest successful plan.
  scan: 'SELECT name FROM users',
  // Aggregate and sort: blocking operators, so startup cost equals total cost.
  aggregate: 'SELECT u.city, COUNT(*) FROM users u GROUP BY u.city',
  // Three relations, so the join-order DP has a real decision to make.
  threeTable:
    'SELECT u.name, p.name, i.quantity FROM users u ' +
    'JOIN orders o ON u.id = o.user_id ' +
    'JOIN order_items i ON i.order_id = o.id ' +
    'JOIN products p ON p.id = i.product_id WHERE u.age > 40',
  // Outside the frozen subset: a failure with diagnostics.
  unsupported: 'SELECT u.name FROM users u LEFT JOIN orders o ON u.id = o.user_id',
  // A column that does not exist: a binder error rather than a parse error.
  unknownColumn: 'SELECT u.nope FROM users u',
};

async function loadEngine() {
  const bytes = await readFile(wasmPath);
  const module = await WebAssembly.compile(bytes);

  // Stubs generated from the module's own imports, for the reason recorded in
  // ts/smoke-test.mjs: a hand-written list drifts and then fails to instantiate.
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
    const bytes8 = new Uint8Array(e.memory.buffer);
    let end = pointer;
    while (bytes8[end] !== 0) end += 1;
    return decoder.decode(bytes8.subarray(pointer, end));
  };

  return (sql) => {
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
  };
}

const analyze = await loadEngine();
await mkdir(outputDir, { recursive: true });

for (const [name, sql] of Object.entries(QUERIES)) {
  const result = analyze(sql);
  const file = path.join(outputDir, `analysis-${name}.json`);
  await writeFile(file, `${JSON.stringify(result, null, 2)}\n`);
  const shape = result.success
    ? `${result.costSummary.physicalNodeCount} physical nodes, ${result.optimization.events.length} events`
    : `failure: ${result.error.type}`;
  console.log(`${path.relative(repoRoot, file)}  —  ${shape}`);
}

console.log('\nFixtures regenerated from the real engine.');
