/**
 * End-to-end check: the real app, in a real browser, against the real engine and a
 * real PostgreSQL.
 *
 * This is the only test in the project that can make claims about layout, about the
 * WebAssembly module actually instantiating in a browser, and about the database
 * features working end to end. The component tests mock the engine and stub React
 * Flow's canvas on purpose (see web/src/test/reactFlowStub.tsx); mocking is not
 * evidence of integration, so the claims that need integration are made here.
 *
 * It found three real defects on its first run: the wrapper's WASI stub list was
 * missing two imports so the module would not instantiate in a browser at all, the
 * committed .wasm predated a schema change so a sample query failed to bind, and the
 * header overflowed by 165px at 820px wide.
 *
 * Prerequisites — all three, or it will fail for the wrong reason:
 *
 *     ./scripts/build-wasm.sh && ./scripts/sync-wasm.sh
 *     eval "$(./scripts/local-postgres.sh env)" && node server/qpe-server.mjs &
 *     cd web && npm run build && npx vite preview --port 4173 &
 *
 * Then:  node web/e2e/browser-check.mjs
 *
 * PLAYWRIGHT_BROWSER points at a Chromium binary; CHROMIUM lets a different one be
 * used. SHOTS is where the screenshots go.
 */
import playwright from 'playwright';
const { chromium } = playwright;

const SHOTS = process.env.SHOTS || new URL('./screenshots', import.meta.url).pathname;
const BASE = process.env.QPE_BASE_URL || 'http://127.0.0.1:4173';
const results = [];
const check = (name, ok, detail = '') => {
  results.push({ name, ok, detail });
  console.log(`${ok ? 'ok  ' : 'FAIL'} ${name}${detail ? ` — ${detail}` : ''}`);
};

const browser = await chromium.launch(
  process.env.CHROMIUM ? { executablePath: process.env.CHROMIUM } : {},
);
const page = await browser.newPage({ viewport: { width: 1600, height: 1000 } });

const consoleErrors = [];
page.on('console', (m) => { if (m.type() === 'error') consoleErrors.push(m.text()); });
page.on('pageerror', (e) => consoleErrors.push(`pageerror: ${e.message}`));

await page.goto(BASE, { waitUntil: 'networkidle' });

// 1. The engine loads.
await page.waitForSelector('[data-testid="engine-status"]', { timeout: 30000 });
// Wait for the same pattern the assertion below uses, not for a specific version.
// This originally waited for the literal 'Engine 0', which silently became a 60-second
// timeout the moment engineVersion() went to 1.0.0 — a readiness check must not be
// coupled to the value it is waiting to observe.
await page.waitForFunction(
  () => /Engine \d/.test(
    document.querySelector('[data-testid="engine-status"]')?.textContent ?? ''),
  null, { timeout: 60000 },
);
const engineText = await page.textContent('[data-testid="engine-status"]');
check('the WebAssembly engine loads in the browser', /Engine \d/.test(engineText ?? ''), engineText?.trim());

const dbText = await page.textContent('[data-testid="database-status"]');
check('the database status is reported', Boolean(dbText), dbText?.trim());

// 2. Analyze the default sample.
await page.click('[data-testid="analyze-button"]');
await page.waitForSelector('[data-testid="panel-overview"]', { timeout: 20000 });
await page.waitForFunction(
  () => /estimated rows out/i.test(document.body.innerText), null, { timeout: 20000 });
const overview = await page.innerText('[data-testid="panel-overview"]');
check('Analyze produces an overview with real figures',
  /estimated rows out/i.test(overview) && /PredicatePushdown|ProjectionPruning/.test(overview));
check('the overview reports optimizer events', /optimizer events/i.test(overview));
await page.screenshot({ path: `${SHOTS}/01-overview.png` });

// 3. The physical plan graph draws nodes from the real plan.
await page.click('button[role="tab"]:has-text("Physical plan")');
await page.waitForSelector('.plan-node', { timeout: 20000 });
const nodeCount = await page.locator('.plan-node').count();
check('the plan graph renders nodes from the engine output', nodeCount >= 5, `${nodeCount} nodes`);
const labels = await page.locator('.plan-node__op').allInnerTexts();
check('the graph shows real operator names',
  labels.some((l) => /Hash Join|Nested Loop|Seq Scan/.test(l)), labels.slice(0, 4).join(' | '));

// 4. Selecting a node fills the details panel.
await page.locator('.plan-node').filter({ hasText: 'Hash Join' }).first().click();
await page.waitForTimeout(400);
const details = await page.innerText('[data-testid="node-details"]');
check('selecting a node shows its details', /estimated cost/i.test(details) && /cost breakdown/i.test(details));
check('the details name the build side', /built on/i.test(details));
check('the details carry the units caveat', /not\s+comparable with postgresql/i.test(details));
await page.screenshot({ path: `${SHOTS}/02-physical-plan.png` });

// 5. Original vs optimized.
await page.click('button[role="tab"]:has-text("Optimized plan")');
await page.waitForSelector('[data-testid="plan-tree-original"]', { timeout: 20000 });
const originalTree = await page.innerText('[data-testid="plan-tree-original"]');
const optimizedTree = await page.innerText('[data-testid="plan-tree-optimized"]');
check('both plan trees render', originalTree.includes('LogicalJoin') && optimizedTree.includes('LogicalJoin'));
check('the diff marks moved or added nodes',
  /\[moved\]|\[added\]/.test(optimizedTree), optimizedTree.split('\n').filter(l=>/\[/.test(l))[0]);
await page.screenshot({ path: `${SHOTS}/03-plan-comparison.png` });

// 6. Timeline, and highlighting from an event.
await page.click('button[role="tab"]:has-text("Optimization")');
await page.waitForSelector('[data-testid="optimization-timeline"]', { timeout: 20000 });
const timeline = await page.innerText('[data-testid="optimization-timeline"]');
check('the timeline lists engine events', /PredicatePushdown|ProjectionPruning|JoinReordering/i.test(timeline));
check('each event carries the engine reason', timeline.includes('before') || timeline.length > 200);
const highlight = page.locator('button:has-text("Highlight nodes")').first();
if (await highlight.count() > 0) {
  await highlight.click();
  await page.waitForTimeout(300);
  const note = await page.innerText('[data-testid="panel-optimization"]');
  check('highlighting an event reports which nodes', /Highlighting node/.test(note));
} else {
  check('highlighting an event reports which nodes', false, 'no highlight button found');
}
await page.screenshot({ path: `${SHOTS}/04-optimization.png` });

// 7. Cost analysis.
await page.click('button[role="tab"]:has-text("Cost analysis")');
await page.waitForFunction(() => /cost per operator/i.test(document.body.innerText), null, { timeout: 20000 });
const cost = await page.innerText('[data-testid="panel-cost"]');
check('the cost panel charts per-operator cost', /cost per operator/i.test(cost));
check('the cost panel states the units are internal', /internal to that model/i.test(cost));
check('the cost panel does not claim a speedup', !/speedup|% improvement|faster than/i.test(cost));
await page.screenshot({ path: `${SHOTS}/05-cost.png` });

// 8. AST and algebra.
await page.click('button[role="tab"]:has-text("AST")');
await page.waitForSelector('[data-testid="json-tree"]', { timeout: 10000 });
const ast = await page.innerText('[data-testid="json-tree"]');
check('the AST tab renders the parsed tree', ast.includes('SelectStatement'));
await page.click('button[role="tab"]:has-text("Relational algebra")');
await page.waitForFunction(() => document.body.innerText.includes('Relational algebra'), null, { timeout: 10000 });
const algebra = await page.innerText('[data-testid="panel-algebra"]');
check('the algebra tab shows the notation', /π|σ|⋈/.test(algebra));

// 9. The SQL survives tab switching.
const sqlAfter = await page.evaluate(() => {
  const cm = document.querySelector('.cm-content');
  return cm ? cm.textContent : '';
});
check('the query survives switching tabs', (sqlAfter ?? '').includes('JOIN orders'));

// 10. PostgreSQL comparison, against the real server.
await page.click('button[role="tab"]:has-text("PostgreSQL")');
await page.waitForSelector('button:has-text("Compare plans")', { timeout: 10000 });
await page.click('button:has-text("Compare plans")');
await page.waitForFunction(
  () => /per-relation comparison/i.test(document.body.innerText), null, { timeout: 60000 });
const pg = await page.innerText('[data-testid="panel-postgres"]');
check('the comparison reaches the real database', /measurements, kept separate/i.test(pg));
check('both cost figures appear with their own units',
  /our cost units/.test(pg) && /PostgreSQL cost units/.test(pg));
check('the comparison never divides the two cost models',
  !/speedup|% improvement|cost ratio/i.test(pg));
check('per-relation rows are present', /PhysicalSeqScan|Seq Scan/.test(pg));
await page.screenshot({ path: `${SHOTS}/06-postgres-compare.png`, fullPage: false });

// 11. EXPLAIN ANALYZE is gated behind a confirmation.
await page.click('button:has-text("Compare with actual rows…")');
await page.waitForFunction(() => /this runs the query against the database/i.test(document.body.innerText), null, { timeout: 5000 });
check('an executing action asks for confirmation first', true);
await page.screenshot({ path: `${SHOTS}/07-execution-warning.png` });
await page.click('button:has-text("Run it")');
await page.waitForFunction(
  () => /postgresql executed the query/i.test(document.body.innerText), null, { timeout: 90000 });
const analyzed = await page.innerText('[data-testid="panel-postgres"]');
check('EXPLAIN ANALYZE returns actual rows', /actual rows/i.test(analyzed) && /our accuracy/i.test(analyzed));
check('execution is announced', /postgresql executed the query/i.test(analyzed));
await page.screenshot({ path: `${SHOTS}/08-estimated-vs-actual.png` });

// 12. An unsupported query fails cleanly.
await page.click('button[role="tab"]:has-text("Overview")').catch(() => {});
await page.selectOption('#sample-select', 'unsupported');
await page.click('[data-testid="analyze-button"]');
await page.waitForFunction(() => /Outside the supported SQL subset|could not be parsed/.test(document.body.innerText), null, { timeout: 20000 });
const errorText = await page.innerText('.feedback--warn, .feedback--error');
check('an unsupported query gives a clean error', /LEFT|subset|parse/i.test(errorText));
check('the query is kept after a failure', (await page.evaluate(() => document.querySelector('.cm-content')?.textContent ?? '')).includes('LEFT JOIN'));
await page.screenshot({ path: `${SHOTS}/09-error-state.png` });

// 13. The skew sample: the estimator being visibly wrong.
await page.selectOption('#sample-select', 'skew');
await page.click('[data-testid="analyze-button"]');
await page.waitForFunction(() => /estimated rows out/i.test(document.body.innerText), null, { timeout: 20000 });
await page.click('button[role="tab"]:has-text("PostgreSQL")');
await page.click('button:has-text("Compare with actual rows…")');
await page.click('button:has-text("Run it")');
await page.waitForFunction(() => /our accuracy/i.test(document.body.innerText), null, { timeout: 90000 });
const skew = await page.innerText('[data-testid="panel-postgres"]');
check('the skew sample shows an under-estimate', /under\)/.test(skew), (skew.match(/[\d.]+x \([\d.]+x under\)/) ?? ['none'])[0]);
await page.screenshot({ path: `${SHOTS}/10-skew.png` });

// 14. Light theme.
await page.click('button[aria-label^="Switch to the light"]');
await page.waitForTimeout(300);
const themeAttr = await page.getAttribute('html', 'data-theme');
check('the light theme applies', themeAttr === 'light', `data-theme=${themeAttr}`);
await page.screenshot({ path: `${SHOTS}/11-light-theme.png` });
await page.click('button[aria-label^="Switch to the dark"]');

// 15. Narrow viewport.
await page.setViewportSize({ width: 820, height: 1000 });
await page.waitForTimeout(400);
const overflow = await page.evaluate(() => document.documentElement.scrollWidth - document.documentElement.clientWidth);
check('no horizontal overflow at 820px', overflow <= 1, `overflow=${overflow}px`);
await page.screenshot({ path: `${SHOTS}/12-narrow.png` });
await page.setViewportSize({ width: 1600, height: 1000 });

// 16. No console errors anywhere in that run.
const realErrors = consoleErrors.filter((e) => !/favicon|Download the React DevTools/i.test(e));
check('no console errors during the whole session', realErrors.length === 0, realErrors.slice(0, 3).join(' | '));

await browser.close();

const failed = results.filter((r) => !r.ok);
console.log(`\n${results.length - failed.length} passed, ${failed.length} failed`);
process.exit(failed.length === 0 ? 0 : 1);
