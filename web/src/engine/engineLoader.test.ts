/**
 * The wrapper loading the REAL WebAssembly module.
 *
 * ### Why this test exists
 *
 * Every other test in this directory uses a stub engine, and the Node smoke test in
 * `ts/smoke-test.mjs` builds its own import table before instantiating. Both are right
 * for what they test, and between them they left one thing uncovered: `QueryEngine`'s
 * own WASI stubs.
 *
 * They were wrong. The wrapper hardcoded eleven stub names and the module imports
 * thirteen, so `WebAssembly.instantiate` failed with "Import #5
 * 'wasi_snapshot_preview1' 'fd_prestat_get': function import requires a callable" —
 * in a browser, on the very first load, with 51 smoke-test checks passing. A test that
 * supplies the import table cannot find a bug in the import table.
 *
 * So this one supplies nothing. It calls the public entry point with a path and lets
 * the wrapper do everything, which is what the browser does.
 *
 * It is skipped — not failed — when the module has not been built, because the
 * frontend suite must run on a machine with no wasm toolchain.
 */

import { existsSync } from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

import { describe, expect, test } from 'vitest';

import { QueryEngine } from '@engine/queryEngine';

const here = path.dirname(fileURLToPath(import.meta.url));
const wasmPath = path.resolve(here, '../../public/qpe.wasm');
const wasmUrl = `file://${wasmPath}`;

const describeIfBuilt = existsSync(wasmPath) ? describe : describe.skip;

describeIfBuilt('QueryEngine.load with the real module', () => {
  test('instantiates with the stubs it generates for itself', async () => {
    // No import table, no toolchain glue, no polyfill. Exactly what the browser does.
    const engine = await QueryEngine.load({ wasmUrl, toolchain: 'wasi' });
    const info = engine.info();

    expect(info.engineVersion).toMatch(/^\d+\.\d+\.\d+/);
    expect(info.contractVersion).toBe(1);
  }, 30000);

  test('analyzes a query and returns the published contract shape', async () => {
    const engine = await QueryEngine.load({ wasmUrl, toolchain: 'wasi' });
    const result = engine.analyzeQuery(
      'SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id WHERE u.age > 25',
    );

    expect(result.success).toBe(true);
    if (!result.success) return;

    expect(result.physicalPlan.type).toMatch(/^Physical/);
    expect(result.optimization.events.length).toBeGreaterThan(0);
    expect(result.costSummary.physicalNodeCount).toBeGreaterThan(0);
    // The caveat the whole UI rests on, straight from the engine.
    expect(result.costSummary.costUnits.toLowerCase()).toContain('cost unit');
  }, 30000);

  test('a query outside the subset fails with a diagnostic rather than throwing', async () => {
    const engine = await QueryEngine.load({ wasmUrl, toolchain: 'wasi' });
    const result = engine.analyzeQuery('SELECT u.name FROM users u LEFT JOIN orders o ON 1 = 1');

    expect(result.success).toBe(false);
    if (result.success) return;
    expect(result.error.message.length).toBeGreaterThan(0);
  }, 30000);

  test('the advisory policy check reaches the same gate the server uses', async () => {
    const engine = await QueryEngine.load({ wasmUrl, toolchain: 'wasi' });

    const refused = engine.checkPolicy('DROP TABLE users');
    expect(refused.allowed).toBe(false);
    expect(refused.message).toContain('Only read-only SELECT queries are currently supported.');
    // And it says, in the payload, that it is not the security control.
    expect(refused.advisoryOnly.length).toBeGreaterThan(0);

    const allowed = engine.checkPolicy('SELECT 1 FROM users');
    expect(allowed.allowed).toBe(true);
  }, 30000);

  test('a wrong URL fails with a message rather than hanging', async () => {
    await expect(
      QueryEngine.load({ wasmUrl: `file://${wasmPath}.missing`, toolchain: 'wasi' }),
    ).rejects.toThrow();
  }, 30000);
});
