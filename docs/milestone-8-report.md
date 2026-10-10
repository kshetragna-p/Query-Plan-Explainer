# Milestone 8 — Completion Record: React UI & Interactive Visualization

**Scope delivered:** a React + TypeScript + Vite frontend that loads the C++ engine as
WebAssembly and renders every stage of its output; an interactive plan graph built on
React Flow; original-versus-optimized comparison by stable node identity; an
optimization timeline driven by the engine's own events; a cost analysis view; a
PostgreSQL tab backed by a new server-side HTTP boundary; and the C++ JSON layer that
boundary needed.

**Scope explicitly not delivered:** the benchmarking framework and production
hardening. Those are Milestones 9 and 10, and §11 says what is left for them.

**Three statements up front, because they are what this milestone could most easily
have got wrong:**

1. **Nothing in this interface is a mock presented as a result.** Every node in every
   graph, every number in every panel and every sentence in the optimization timeline
   comes from the engine's JSON for the query the user typed. The one sample graph in
   the codebase is in a test stub, and it is never rendered by the app.

2. **The browser holds no credential and can reach no database.** The WebAssembly
   module exports five functions, none of which takes a host, a port or a password;
   `web/src/api/database.ts` is the only file that calls `fetch` and every URL in it is
   relative. The read-only gate stayed where it was, in C++, on the far side of the
   HTTP boundary.

3. **Our cost units and PostgreSQL's are still never combined.** No chart puts them on
   one axis, no field holds a ratio between them, and a test greps the rendered output
   for "speedup", "faster", "% improvement" and "cost ratio".

---

## 1. Files

### Added — C++ (the gap the frontend exposed)

| File | Lines | Purpose |
|---|---|---|
| `core/src/json/serialize_postgres.hpp` | 108 | JSON for the PostgreSQL side: measurements, errors, plans, statistics, comparisons |
| `core/src/json/serialize_postgres.cpp` | 383 | The serializers, including the rule that a `Measurement` is never a bare number |
| `tests/unit/serialize_postgres_test.cpp` | 390 | 15 tests |

### Added — the server-side boundary

| File | Lines | Purpose |
|---|---|---|
| `server/qpe-server.mjs` | 326 | The HTTP boundary. No dependencies; `node:http` and `execFile` |
| `server/qpe-server.test.mjs` | 326 | 22 tests, including the argv-safety and error-stripping properties |
| `server/README.md` | 94 | Why it shells out to `qpe-pg` instead of reimplementing anything |

### Added — the frontend

| File | Lines | Purpose |
|---|---|---|
| `web/index.html` | 36 | Entry document, with the theme applied before first paint |
| `web/vite.config.ts` | 68 | The `/api` proxy, the `@engine` alias, vendor chunking |
| `web/tsconfig.json` | 34 | `strict` + `noUncheckedIndexedAccess`, as in Milestone 7 |
| `web/vitest.setup.ts` | 56 | jsdom layout stubs and the React Flow mock |
| `web/src/main.tsx` | 24 | Mounts the app inside the engine provider |
| `web/src/App.tsx` | 243 | All shared state: SQL, tab, selection, analysis, database availability |
| `web/src/styles/theme.css` | 118 | Design tokens for both themes, including the operator palette |
| `web/src/styles/app.css` | 880 | Every rule in the app. No inline layout, no CSS framework |
| `web/src/api/types.ts` | 268 | The server's response shapes. No `any` |
| `web/src/api/database.ts` | 141 | The only module that calls `fetch` |
| `web/src/engine/EngineContext.tsx` | 118 | Loads `qpe.wasm` once; loading, ready and failed are all renderable |
| `web/src/engine/useAnalysis.ts` | 103 | Analysis state with the sequence number that drops stale results |
| `web/src/data/samples.ts` | 148 | Ten sample queries, each saying what to look for |
| `web/src/data/operators.ts` | 191 | Operator families, descriptions, and the unknown-operator case |
| `web/src/data/format.ts` | 120 | Formatting, and the rule that a missing number is never printed as one |
| `web/src/data/planGraph.ts` | 437 | Plan → React Flow nodes and edges, laid out with dagre |
| `web/src/data/planDiff.ts` | 219 | Original vs optimized, matched by node identity |
| `web/src/components/Header.tsx` | 158 | Brand, sample picker, two independent status pills, theme toggle |
| `web/src/components/SqlEditor.tsx` | 125 | CodeMirror 6, plus the plain textarea the component tests use |
| `web/src/components/QueryWorkspace.tsx` | 196 | Editor column: controls, sample description, engine diagnostics |
| `web/src/components/ResultsWorkspace.tsx` | 325 | The tab strip and the panel router |
| `web/src/components/PlanGraph.tsx` | 288 | The canvas, the node renderer, selection and relationship highlighting |
| `web/src/components/NodeDetailsPanel.tsx` | 342 | Everything the engine knows about one operator |
| `web/src/components/OptimizationTimeline.tsx` | 225 | The engine's events, verbatim |
| `web/src/components/PlanComparison.tsx` | 196 | Side-by-side trees with the differences marked |
| `web/src/components/CostAnalysisPanel.tsx` | 244 | The bar chart, the table, and why each operator was chosen |
| `web/src/components/PostgresPanel.tsx` | 672 | EXPLAIN, EXPLAIN ANALYZE, statistics, comparison, and every failure state |
| `web/src/components/OverviewPanel.tsx` | 136 | The first screen after Analyze |
| `web/src/components/JsonTree.tsx` | 172 | The AST, rendered structurally |
| `web/src/components/states.tsx` | 118 | Loading, empty, error, stat, tag, note |
| `web/src/test/fixtures.ts` | 222 | Real engine output, plus the deliberately broken shapes |
| `web/src/test/generate-fixtures.mjs` | 131 | Regenerates the fixtures from the real module |
| `web/src/test/reactFlowStub.tsx` | 104 | The canvas stand-in for jsdom, and why it exists |
| `web/e2e/browser-check.mjs` | 190 | 33 assertions in a real browser |
| `scripts/sync-wasm.sh` | 60 | Copies the built module into `web/public/`, with a staleness check |

Test files: `web/src/App.test.tsx` (26), `web/src/components/components.test.tsx` (34),
`web/src/components/PostgresPanel.test.tsx` (23), `web/src/data/planGraph.test.ts` (27),
`web/src/api/database.test.ts` (9), `web/src/engine/engineLoader.test.ts` (5).

### Modified

| File | Change | Why |
|---|---|---|
| `cli/pgtool.cpp` | A real `--json` mode: one JSON document on stdout, narration on stderr, for all seven commands | The server needs machine-readable output; scraping a text table would re-derive in TypeScript what C++ already knows |
| `ts/src/queryEngine.ts` | WASI stubs generated from `WebAssembly.Module.imports()`; `node:fs` import made bundler-invisible; the default module URL no longer looks like an asset import | §5. The first of these was a real bug |
| `ts/smoke-test.mjs` | Points at the new loader test and records why it cannot run here | The smoke test supplies its own import table, so it could not catch a bug in the wrapper's |
| `core/src/physical/physical_planner.cpp` | The logical→physical mapping is a function that returns from each case, rather than a switch assigning to a local | A clean build warned `'type' may be used uninitialized`. See below |
| `core/CMakeLists.txt`, `tests/CMakeLists.txt` | Register the new serializer and its tests | — |
| `Makefile` | `ui`, `ui-build`, `ui-test`, `api`, `e2e`, `wasm-sync` | — |
| `.gitignore` | `web/node_modules`, `web/dist`, `web/public/qpe.wasm`, `web/e2e/screenshots` | The module is a build artifact, not source |
| `README.md` | The whole web-interface chapter | — |

Nothing under `core/src/{sql,ast,binder,algebra,plan,opt,cost,physical,stats,db,compare}`
was modified. The optimizer could not have been bent toward the UI without touching one
of those.

---

## 2. Components implemented

| Component | Responsibility | The decision in it worth defending |
|---|---|---|
| `EngineProvider` | Loads `qpe.wasm` once and exposes loading / ready / failed | A failed load is a renderable state with a retry, not an exception. The module is 3 MB over a network |
| `useAnalysis` | Analysis state | A request sequence number, so a completion that is no longer the latest cannot commit. The engine is synchronous today; this makes moving it to a worker safe |
| `Header` | Identity, two status pills, sample picker, theme | Engine state and database state are **separate** pills. They are independent facts, and one light would conflate them |
| `SqlEditor` | CodeMirror 6 with SQL highlighting and line numbers | The value is owned by `App`, so switching tabs cannot lose the query |
| `QueryWorkspace` | Controls, sample description, engine diagnostics | A rejected query is a warning with a caret, not a red failure — the engine refusing `LEFT JOIN` is the engine working |
| `ResultsWorkspace` | Tab strip and panel routing | A tab whose data is missing is disabled with the reason in its tooltip, not hidden and not empty |
| `PlanGraph` | The canvas and the node renderer | Parent/child highlighting comes from the plan's own ids, never from screen position |
| `NodeDetailsPanel` | One operator, in full | Every absent field reads "Not available". An estimate is never labelled a measurement |
| `OptimizationTimeline` | The engine's events | No invented stages. The *Highlight nodes* button appears only when the event names a node |
| `PlanComparison` | Original vs optimized | Matched by node identifier, with the split-predicate limitation stated in the UI itself |
| `CostAnalysisPanel` | Per-operator cost | Bars show each operator's *own* cost, so a parent is not expensive by construction |
| `PostgresPanel` | Every database action | Executing actions are visually separated and gated behind a confirmation |
| `OverviewPanel` | The first screen | States that nothing was executed and no database was contacted |
| `JsonTree` | The AST | Structural: it does not know what a `SelectStatement` is, so a grammar addition appears instead of being dropped |
| `states.tsx` | Loading, empty, error, stat, tag, note | One implementation of "Not available", so it cannot be styled two ways |

---

## 3. The graph library, and why

**React Flow (`@xyflow/react` 12.12) for rendering; `@dagrejs/dagre` 1.1 for layout.**

The brief asked for React Flow to be evaluated. It fits, for a reason that is mostly
about what it saves rather than what it adds: zoom, pan, fit-to-view, node selection,
edge routing, a minimap and a controls widget are all behaviours that take weeks to get
right and one import to acquire. The brief also says not to implement graph algorithms a
library already supports, and that is the whole argument.

Dagre does layout because a plan is a tree and tree layout is a solved problem —
rank assignment and node ordering, with `rankdir: 'BT'` so the leaves sit at the bottom
and an arrow points the way rows actually travel.

What was written by hand, because no library could do it:

* The **adapter** (`data/planGraph.ts`) that turns the engine's plan JSON into nodes
  and edges. It is where "the picture came from the plan" is either true or not.
* The **node renderer**, because a plan node has to show operator, relation,
  expression, estimated rows, cost and estimate confidence in 240 pixels, and mark a
  defaulted estimate as different from a real one.
* The **relationship highlighting**, from the plan's own parent and child ids.

Alternatives considered and rejected: `d3-hierarchy` alone (layout but no interaction —
the interaction is most of the work); Cytoscape.js (a graph library for graphs, where
this is a tree, and its React integration is thinner); hand-rolled SVG (all of the above,
worse).

One consequence shows up in testing: React Flow pans with d3-zoom, which throws on
Testing Library's synthetic mouse events, and jsdom reports every element as 0×0 so the
canvas cannot lay anything out anyway. The canvas is therefore stubbed in jsdom and
verified in a real browser. §6 is explicit about which claims rest on which.

---

## 4. API integration

### Two boundaries, not one

```
browser ──in-process──▶ qpe.wasm            analysis: no network at all
browser ──HTTP /api──▶ node server ──execFile──▶ qpe-pg ──libpq──▶ PostgreSQL
```

The first needs no integration work beyond loading the module: `analyzeQuery` is a pure
function from string to string, so the UI calls it synchronously and holds no engine
state.

The second did not exist. Milestone 7 reached PostgreSQL only from a CLI, and a browser
cannot and must not do that. The gap and the smallest compatible solution:

**Gap 1 — no HTTP API.** `server/qpe-server.mjs`, with no dependencies, spawning
`qpe-pg` through `execFile` with an argv array. The reason it shells out rather than
reimplementing anything is that `qpe-pg` already holds the read-only gate, the session
settings, the statistics import, the catalog read and the comparison — all tested,
including against a live server. A TypeScript reimplementation of the SQL safety check
would be a *second* gate that could disagree with the first.

**Gap 2 — `qpe-pg` had no machine-readable output.** Its `--json` only dumped the raw
EXPLAIN blob. Now every command emits one JSON document on stdout with narration on
stderr, backed by `core/src/json/serialize_postgres.cpp` — free functions in `json/`,
reading the `db/` and `compare/` types, exactly as every other serializer in this
project since Milestone 2.

**Gap 3 — the wrapper could not load in a browser.** `fetchBytes` treated any
leading-slash URL as a filesystem path, so `/qpe.wasm` took the `node:fs` branch. Fixed
with an `isNode` guard. §5 covers the larger bug underneath it.

### What the server does itself

| Guard | Why |
|---|---|
| `execFile` with an argv array | SQL arrives as `argv[n]`; there is no shell to re-parse it, and no quoting rules to get wrong |
| 64 KB body cap, 20 s subprocess timeout with SIGKILL | A query is not an upload, and a legal-but-enormous `SELECT` is bounded on this side as well as by `statement_timeout` |
| `acknowledgeExecution: true` required for anything that runs the query | Makes "the user was told" a property of the request rather than of the UI's good intentions. **An intent check, not a security control** — the gate is what makes it safe |
| `databaseMessage` stripped unless `QPE_DEV_ERRORS=1` | PostgreSQL's own error text can name schemas, functions and internal queries |
| Loopback bind by default | Nothing here authenticates a caller |

A refused statement is HTTP 200 with `ok: false` and `stage: "policy"`. The gate
refusing your SQL is a correct answer to a reasonable question, not a server fault, and a
500 would tell the user something false.

### Client-side

`web/src/api/database.ts` is the only module that calls `fetch`. Every URL is relative,
so the frontend holds no host, port or credential and there is no base-URL setting to
repoint. Every failure — unreachable server, non-JSON response, unrecognised envelope,
policy refusal, database error — arrives as one shape with a `stage`, so a component has
one branch rather than five.

Stale responses are handled in two places: `useAnalysis` drops any completion whose
sequence number is no longer current, and the PostgreSQL panel disables its buttons for
the duration of a request.

---

## 5. Verified against real engine results

Everything below was observed in a browser, driven by `web/e2e/browser-check.mjs`
against a real `qpe.wasm` and a real PostgreSQL 16.15 with the seeded 752,000-row
database.

| Checked | Result |
|---|---|
| The module instantiates in a browser | Engine 0.7.0, contract v1 |
| Analyze builds the overview from engine output | 8 physical operators, 4 events, estimates from the fixture statistics |
| The plan graph draws the real plan | 8 nodes, operators `Seq Scan`, `Filter`, `Project`, `Hash Join` |
| Node selection fills the details panel | Cost breakdown with the engine's own formulas, `build on left`, the units caveat |
| Original vs optimized marks real differences | `[moved]` and `[added]` on the nodes the diff identified |
| The timeline lists engine events | `PredicatePushdown`, `ProjectionPruning`, with their reasons |
| Highlighting an event names its nodes | From `affectedNodes`, not inferred |
| Cost analysis charts per-operator cost | And states the units are internal to this model |
| The AST and algebra tabs render | `SelectStatement`; π, σ, ⋈ |
| The query survives tab switching | Unchanged after four tab changes |
| Comparison against the live database | Both cost figures, each with its own unit, no ratio between them |
| EXPLAIN ANALYZE behind a confirmation | Two steps, and the execution is announced afterwards |
| Estimated vs actual | See below |
| An unsupported query | Clean error with a caret; the SQL is kept |
| The light theme | Applies, and is remembered |
| 820px viewport | No horizontal overflow |
| Console | No errors in the whole session |

The measurement that matters most, from the skew sample, in the browser:

```
relation   ours                        postgres           our rows   pg rows   actual   our accuracy
u          PhysicalSeqScan (+filter)   Bitmap Heap Scan    1,649.11     8,635    8,660   0.19x (5.3x under)
```

That is the uniformity assumption failing on a deliberately skewed column, measured
against PostgreSQL's near-exact MCV-based estimate, displayed in a browser, with both
numbers labelled by source. Milestone 6 predicted it from the formula; Milestone 7 made
it measurable; this is the milestone where someone can see it without a terminal.

### Three defects the browser run found that nothing else could

1. **The WebAssembly module would not instantiate in a browser at all.**
   `QueryEngine`'s WASI stub table was hardcoded with eleven names; the module imports
   thirteen, and `WebAssembly.instantiate` failed with *"Import #5
   'wasi_snapshot_preview1' 'fd_prestat_get': function import requires a callable"*.
   All 51 smoke-test checks passed throughout, because the smoke test builds its own
   import table from `WebAssembly.Module.imports()` and therefore never exercised the
   wrapper's. **A test that supplies the thing under test cannot find a bug in it.**
   The fix generates the table the same way, so the two cannot disagree; the regression
   test is `web/src/engine/engineLoader.test.ts`, which loads the real module through
   the public entry point and supplies nothing.

2. **The committed `.wasm` was older than the engine.** It was built eight minutes
   before the last Milestone 7 change to `core/src/catalog/schema.cpp`, so it did not
   know about the `order_items` table, and the three-table sample failed to bind with
   *"Unknown table 'order_items'"*. The C++ suite could not catch this: it tests the
   sources, not the artifact. `scripts/sync-wasm.sh` now warns when any engine source is
   newer than the module.

3. **The header overflowed by 165px at 820px wide**, sliding the whole layout
   sideways. Fixed by letting it wrap and dropping the brand subtitle at that width.

---

## 6. Tests run, and their actual results

| Suite | Command | Result |
|---|---|---|
| C++ engine | `./build/tests/qpe_tests` | **695 passed** (680 + 15 new), 0 failed |
| C++ with a live database | included above | 24 `PostgresLive` tests against PostgreSQL 16.15 |
| Server boundary | `node --test server/qpe-server.test.mjs` | **22 passed**, 0 failed |
| Frontend | `cd web && npx vitest run` | **124 passed**, 0 failed, 0 unhandled errors |
| TypeScript | `cd web && npx tsc --noEmit` | clean, `strict` + `noUncheckedIndexedAccess` |
| WebAssembly C ABI | `node ts/smoke-test.mjs` | **51 passed**, 0 failed |
| Browser, end to end | `node web/e2e/browser-check.mjs` | **33 passed**, 0 failed |
| **Total** | | **925 automated checks** |

### What each suite can and cannot claim

This distinction is the reason the numbers above are split rather than summed into one
reassuring figure:

* **The C++ suite** tests the engine. It cannot test the artifact the browser loads —
  see §5, defect 2.
* **The server suite** runs the real binary through fake `qpe-pg` scripts for the error
  paths and the real one for the rest. It proves SQL reaches the subprocess as a single
  argv entry, that `databaseMessage` never survives the hop, and that
  `acknowledgeExecution` cannot be satisfied by a truthy value.
* **The frontend suite** mocks the engine and stubs React Flow's canvas. It is about
  what the UI does with a result. **Mocking is not evidence of integration**, and no
  claim in this report about integration rests on it.
* **The browser run** is the only thing that can speak for layout, for the module
  instantiating, and for the database round trip.

### Fixtures are generated, not written

`web/src/test/generate-fixtures.mjs` captures real output from the real module for six
queries. A hand-written fixture would encode what someone believed the engine emits and
would survive the first field rename that broke the app. The deliberately malformed
shapes in `fixtures.ts` are the exception — a node with no `cardinality`, an operator
name this build has never heard of, a 200-level plan, a 60-way join, an event naming no
node — because the whole point of those is to be things the engine would never produce.

### Test expectations that were wrong, and fixed as such

Four assertions failed because I had written them wrongly, not because the code was:
`innerText` reflects CSS `text-transform`, so three card labels render uppercase and my
case-sensitive regexes missed them; and the details panel's empty state lacked the test
id its populated state had, which was a genuine (if small) inconsistency in the
component, fixed there rather than worked around in the test.

---

## 7. Build status

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo && cmake --build build -j
```
Clean under `-Wall -Wextra -Werror=switch`. Zero warnings — after one was fixed that
only a **clean** build surfaced.

Verifying the archive from scratch produced
`physical_node.hpp:127: warning: 'type' may be used uninitialized`, pointing at the
logical→physical operator mapping in `physical_planner.cpp`. The incremental builds I
had been running never recompiled that translation unit, so it had been there since
Milestone 6 and I had reported "zero warnings" for two milestones without it being true
of a fresh checkout. The switch covers every enumerator and `-Werror=switch` keeps it
that way, so the local could not actually be read uninitialized — but a switch over an
enum can receive an out-of-range value, which is why GCC could not prove it. Rewriting
the mapping as a function that returns from each case leaves nothing to be
uninitialized. The regenerated fixtures are byte-identical, which is the evidence that
the change was behaviour-preserving.

The lesson is the same one §5 records about the stale `.wasm`: an incremental build and
a clean build are different things, and only one of them is what a reader of this
repository will run.

```bash
./scripts/build-wasm.sh          # wasi-sdk; Emscripten supported and preferred for browsers
```
Builds `wasm/dist/qpe.wasm`, 3.1 MB.

```bash
cd web && npm run build
```
```
dist/index.html                   1.29 kB │ gzip:   0.67 kB
dist/assets/index-*.css          31.9  kB │ gzip:   6.25 kB
dist/assets/index-*.js           82.2  kB │ gzip:  24.5  kB   the app
dist/assets/graph-*.js          367.3  kB │ gzip: 119.3  kB   React Flow + dagre
dist/assets/editor-*.js         443.5  kB │ gzip: 146.7  kB   CodeMirror
✓ built in 4.00s
```

Three vendor chunks because they change on different schedules; the app chunk is 82 kB
so a label change does not invalidate 900 kB of cache. The 3.1 MB module is fetched at
runtime from `public/`, not bundled — an earlier configuration shipped it twice, 6 MB to
do the job of 3, because `new URL('…qpe.wasm', import.meta.url)` written as a literal is
rewritten by the bundler into an asset import.

---

## 8. Known limitations

### Deliberate (scope)

| Limitation | Note |
|---|---|
| No benchmarking framework | Milestone 9 |
| No authentication on the server | It binds to loopback and is a developer tool. Milestone 10 |
| One process per database request | `execFile` per call. Fine for one developer, wrong for a deployment |
| No query history or saved queries | Out of scope |
| No streaming or pagination of result sets | `Run query` returns the whole set |
| Analysis runs on the main thread | A worker is the right answer for a very large plan; `useAnalysis` already drops stale results, which is the hard part |

### Architectural (scoped, with known fixes)

| Limitation | Fix |
|---|---|
| `web/src/api/types.ts` is hand-written from the C++ serializers | Generate it, or diff a golden document against the types in CI. Same weakness as the analysis contract, now in two places |
| The split-predicate case in the plan diff reads as one node moved and one added | Accurate but incomplete. The engine's event conveys the split; the UI points at it and says so |
| Statistics are imported per request | A long-running server needs invalidation |
| The editor's completion uses fixture table names | It must work with no server; a mismatch surfaces as a binder error with a position |
| Panning and zooming the graph are pointer-only | Node selection is keyboard-reachable; the canvas gestures are not |
| The jsdom suite cannot test layout | Stated rather than papered over. The browser run covers it |

---

## 9. Incomplete functionality

Nothing in §1 is half-built. Four things were considered and deliberately left out
rather than half-done:

1. **An Emscripten build verified in a browser.** The wasi module works in Chromium
   with the generated stubs, and `build-wasm.sh` supports both toolchains, but the
   Emscripten CDN is unreachable in this environment so that path remains untested.
   Emscripten is still the better choice for production, and this is the first thing to
   check on a machine that can install it.
2. **A keyboard-navigable graph canvas.** Node selection works from the tab strip and
   the details panel; pan and zoom do not. A half-working keyboard mode would be worse
   than none, since it would appear to be an alternative and would not be one.
3. **`EXPLAIN (BUFFERS)`.** The parser ignores unknown keys, so this is additive
   whenever the UI has somewhere to put it.
4. **A light-theme pass on the plan graph specifically.** Both themes are implemented
   and the light one was checked in the browser; the operator palette was chosen for
   the dark one first, and the light variants are correct but less considered.

---

## 10. Running the application

```bash
# Once
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo && cmake --build build -j
./scripts/build-wasm.sh && ./scripts/sync-wasm.sh
cd web && npm install && cd ..

# The database (optional — the UI works without it)
./scripts/local-postgres.sh start && ./scripts/local-postgres.sh load
eval "$(./scripts/local-postgres.sh env)"
node server/qpe-server.mjs            # http://127.0.0.1:5174

# The frontend
cd web && npm run dev                 # http://127.0.0.1:5173
```

Or, with the Makefile: `make build wasm wasm-sync`, then `make pg-start pg-load`,
`make api`, `make ui`.

Everything at once, including the checks:

```bash
make verify-all        # C++, server, frontend, TypeScript, WebAssembly
make e2e               # the browser run (needs all three processes up)
```

**Without a database**, skip the middle block. The engine loads, every query plans, and
seven of the eight tabs are unaffected; the PostgreSQL tab explains what is missing and
offers to re-check.

---

## 11. What remains for Milestone 9

The brief reserves benchmarking for Milestone 9. What this milestone leaves it:

* **The measurement it needs already exists.** `PlanComparer` produces estimated and
  actual row counts per relation, and `Measurement` makes it impossible to combine the
  two cost models by accident. A benchmark is a loop over queries collecting those, not
  a new mechanism.
* **A query corpus.** The ten samples are chosen to demonstrate mechanisms, not to
  measure anything. A benchmark needs a corpus with known shapes and a seeded database
  it can rely on — the latter exists and is deterministic.
* **The honest metric.** The only cross-system number this project may report is
  estimated rows ÷ actual rows. A benchmark that reported "our planner is 1.6× faster"
  would be exactly the claim six milestones of work have been arranged to prevent.
  What it *can* report: estimation accuracy per predicate kind, where the uniformity
  and independence assumptions break, and how plan shape diverges as the relation count
  grows.
* **Performance of the engine itself** — parse, plan and optimize time per query — is
  measurable today and is not measured. That is a genuine gap and the natural first
  Milestone 9 task.

Milestone 10's hardening list starts with the two things §8 names: a connection pool or
a long-lived server process instead of `execFile` per request, and generated API types
so a C++ rename is a build failure rather than a runtime `undefined`.

---

## Interview-ready summary

> Milestone 8 put a React interface on a from-scratch query optimizer without letting
> the interface become the source of truth for anything. The C++ engine compiles to
> WebAssembly and runs in the browser; the UI draws its JSON and computes nothing of its
> own. PostgreSQL stays behind a server-side process that is the only thing holding a
> credential, and it reaches the database by shelling out to the Milestone 7 CLI —
> because reimplementing the read-only gate in TypeScript would have created a second
> gate that could disagree with the first.
>
> Two things I would talk about. First, the browser end-to-end run found three defects
> nothing else could, and the most interesting one is why: the WebAssembly wrapper's
> WASI stub list was missing two imports, so the module would not instantiate in a
> browser at all — while 51 smoke-test checks passed, because the smoke test built its
> own import table and therefore never exercised the wrapper's. A test that supplies the
> thing under test cannot find a bug in it. The fix generates the table from the
> module's own imports so the two cannot disagree.
>
> Second, the plan comparison matches nodes by the identifier the engine assigns, which
> survives a rewrite — so "this filter moved below the join" is something the two plans
> say rather than an inference from where things are drawn. Where that matching is
> incomplete, in the split-predicate case, the interface says so on screen instead of
> presenting a tidier story than the data supports.
