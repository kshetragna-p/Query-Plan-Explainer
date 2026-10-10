# The web interface

*Part of the Query Plan Explainer internals. [Back to the README](../../README.md) · [Architecture](../../ARCHITECTURE.md)*

---

## The web interface

A React frontend that runs the C++ engine in the browser as WebAssembly, draws the
plans it produces, and — through a small server-side process — puts them beside
PostgreSQL's.

![The Query Plan Explainer showing a physical plan, with the selected hash join's cost breakdown](../screenshots/physical-plan.png)

*The physical plan for the predicate-pushdown sample, with the hash join selected. Every
figure on screen came from the engine running in the browser; the screenshots in
`docs/screenshots/` are captured by the end-to-end run, not mocked up.*

<details>
<summary>More of the interface</summary>

![Original and optimized plans side by side, with the differences marked](../screenshots/plan-comparison.png)

*Original beside optimized. Nodes are matched by the identifier the engine assigns, which
survives a rewrite, so `[moved]` is something the two plans say rather than an inference
from where things are drawn.*

![The optimization timeline, listing each rule application with the engine's own explanation](../screenshots/optimization-timeline.png)

*The optimization timeline. Every entry is an event the engine emitted, with its own
`reason` string shown verbatim.*

![Our estimates beside PostgreSQL's, with actual row counts from EXPLAIN ANALYZE](../screenshots/estimated-vs-actual.png)

*Our estimates beside PostgreSQL's, after EXPLAIN ANALYZE. The two cost figures are
labelled with their own units and never combined; the accuracy column is estimated rows ÷
actual rows, the one quantity both systems measure the same way.*

</details>

### What it shows

Eight views over one analysis, each fed by the engine's own JSON:

| Tab | What it is |
|---|---|
| Overview | Estimated rows and cost, what the optimizer did, and how much of it rests on real statistics |
| AST | The parser's output, rendered structurally — source locations included, collapsed by default |
| Relational algebra | The bound query as π, σ, ⋈, γ, τ, in notation and as a tree |
| Logical plan | The plan before optimization, as an interactive graph |
| Optimized plan | Original beside optimized, with every difference marked |
| Physical plan | The chosen operators, with per-node cost breakdowns and the rejected alternatives |
| Optimization | Every rule application in order, with the engine's own explanation |
| Cost analysis | Per-operator cost, the confidence of each estimate, and why each operator was chosen |
| PostgreSQL | EXPLAIN, EXPLAIN ANALYZE, statistics import, and the side-by-side comparison |

### Running it

Three processes, and the only one that needs a database is the middle one.

```bash
# 1. Build the engine and copy it where the frontend can fetch it
./scripts/build-wasm.sh
./scripts/sync-wasm.sh

# 2. The database API — the only process that holds a credential (optional)
eval "$(./scripts/local-postgres.sh env)"      # or: set -a; . ./.env; set +a
node server/qpe-server.mjs                      # http://127.0.0.1:5174

# 3. The frontend
cd web
npm install
npm run dev                                     # http://127.0.0.1:5173
```

Or `make ui` for the frontend and `make api` for the server.

**The database is optional.** Without step 2, the engine still loads, every query still
parses, plans, optimizes and costs, and seven of the eight tabs work exactly as they
do with a database. The PostgreSQL tab says what is missing and offers to re-check.
That is not a graceful-degradation nicety; it is what the architecture is for.

For a production-style build:

```bash
cd web
npm run build          # type-check, then bundle into web/dist
npm run preview        # serve it on http://127.0.0.1:4173
```

### Architecture

```
  ┌─────────────────────── the browser ───────────────────────┐
  │                                                           │
  │   React + TypeScript                                      │
  │        │                                                  │
  │        ├── QueryEngine (ts/src/queryEngine.ts)            │
  │        │        │                                         │
  │        │        └── qpe.wasm  ← the same core/src as the  │
  │        │             (C ABI)     native build and CLI     │
  │        │                                                  │
  │        └── fetch('/api/...')  ─── no credential, no libpq,│
  │                 │                 no socket, by construction
  └─────────────────┼─────────────────────────────────────────┘
                    │  (Vite proxies /api in dev)
  ┌─────────────────▼───────── the server ────────────────────┐
  │   server/qpe-server.mjs                                   │
  │        │  execFile, argv array, no shell                  │
  │        └── build/cli/qpe-pg --json                        │
  │                 │  read-only gate, session settings,      │
  │                 │  statistics, catalog, comparison        │
  │                 └── libpq ──▶ PostgreSQL                  │
  └───────────────────────────────────────────────────────────┘
```

Three properties of that drawing are the design, not an accident of it:

* **Analysis never leaves the browser.** No query you type is sent anywhere unless you
  press a button on the PostgreSQL tab. The module has no network access of any kind —
  there is no function in `wasm/qpe_api.h` that takes a host, a port or a credential.
* **The frontend has no database configuration.** `web/src/api/database.ts` is the only
  file that calls `fetch`, and every URL in it is relative. There is no base-URL
  setting, so there is no knob a future change could point at a database.
* **There is exactly one read-only gate**, in C++, and the server calls through it.
  A second gate written in TypeScript would be a second gate that could disagree with
  the first, and the disagreement would be found in production.

[`SECURITY.md`](../../SECURITY.md) has the full argument; [`server/README.md`](../../server/README.md)
covers the HTTP boundary specifically.

### The plan graph

[React Flow](https://reactflow.dev) draws it and [dagre](https://github.com/dagrejs/dagre)
lays it out. The choice was between that and writing a tree layout plus zoom, pan,
fit-view, selection and edge routing by hand, which would have been a worse version of
something two libraries already do.

Everything in the graph comes from the plan JSON. There is no sample graph anywhere in
the rendering path — if the engine returns a two-node plan, the graph has two nodes,
and the empty state is an empty state rather than a decorative example.

A few details that are deliberate:

* **Rows flow upward.** `rankdir: 'BT'`, leaves at the bottom, so an arrow points the
  way rows actually travel — the way every plan printer in this project and every
  database textbook draws it.
* **Selecting a node outlines its parent and children**, found through the plan's own
  parent and child ids. Two nodes are related because the plan says so, never because
  they happen to be drawn near each other.
* **A defaulted estimate is labelled.** A number derived from a documented default
  looks exactly like one derived from real statistics and means something very
  different, so the node carries a badge and the details panel a coloured tag.
* **An unknown operator keeps its name.** Index scans and merge joins are on the
  roadmap; when one arrives, this build will draw it grey and label it
  `PhysicalIndexScan` rather than crash or quietly mislabel it as something else.

### Original versus optimized

The two plans are matched **by the node identifier the engine assigns**, which survives
a rewrite. For the predicate-pushdown sample the original plan is

```
5 LogicalProject
  4 LogicalFilter
    3 LogicalJoin
      1 LogicalScan(users)
      2 LogicalScan(orders)
```

and the optimized plan is

```
5 LogicalProject
  3 LogicalJoin
    7 LogicalProject      ← new, from column pruning
      4 LogicalFilter     ← the SAME node, now below the join
        1 LogicalScan(users)
    8 LogicalProject      ← new
      6 LogicalFilter     ← new: the conjunct that went to the other side
        2 LogicalScan(orders)
```

Nodes 1, 2, 3, 4 and 5 are the same nodes in both. So "node 4 moved from above the
join to below it" is something the plans *say*. It is not inferred from two nodes being
drawn in similar places, which would be a claim the UI is not entitled to make.

**The limitation, stated rather than hidden.** A predicate that is *split* across both
join inputs appears as one node that moved (4) and one that was added (6), because that
is literally what the two plans contain. It is accurate and it does not convey "this
filter was split in two". The Optimization tab does convey that, through the engine's
own event for the rewrite, which is why the comparison view points at it instead of
reconstructing the sentence itself.

### The optimization timeline

Every entry is an event the engine emitted, in its order, with its `rule`, `outcome`,
`reason`, `before` and `after` strings shown verbatim. The `reason` is composed by the
C++ side from the structural facts of each rewrite — reassembling an explanation in
TypeScript would be a second, worse explanation that could contradict the first.

There are deliberately **no invented stages**. A timeline that began "query parsed →
logical plan generated" would read better and would be describing events the engine
does not emit. What the view shows instead is a header of facts the engine does
report — passes, whether a fixpoint was reached, which rules fired, how many predicates
were blocked — and then the events.

Clicking *Highlight nodes* marks the nodes that event names, in every plan graph. The
button only appears when the event actually names a node; one that highlighted nothing
would be a lie about the data.

### Cost analysis

A horizontal bar chart of per-operator cost, where each bar is the operator's **own**
cost — its cumulative cost minus its children's — so a parent does not look expensive
merely for sitting above expensive children. Beside it, the full table: estimated rows,
own cost, startup cost, cumulative cost and the confidence of each estimate.

What this view does **not** contain, and will not:

* No chart with our cost and PostgreSQL's on one axis. The two scales are unrelated;
  drawing them together would make a meaningless comparison look like a finding.
* No percentage improvement, no speedup, no cost ratio. The `Measurement` type in C++
  makes `ourCost / postgresCost` impossible to write, the serialized form carries no
  such field, and a test greps the rendered output for the words.

The one division the UI performs is estimated rows ÷ actual rows, and only because both
are row counts measured in the same unit by both systems. 1.0 is a perfect estimate;
`0.19x (5.3x under)` is the uniformity assumption failing on a skewed column.

### Sample queries

Ten, each stating what to look for rather than what it will prove:

| Sample | Demonstrates |
|---|---|
| 1. Simple scan | The smallest plan: one scan under one projection |
| 2. Filter on one table | Selectivity from column statistics, and the confidence marker |
| 3. Predicate pushdown across a join | Each filter moving to the table it constrains |
| 4. Projection pruning | Projections inserted below the join so it carries fewer columns |
| 5. Three-table join | The join-order DP with a real decision, and the build-side choice |
| 6. GROUP BY and aggregation | A blocking operator: startup cost equal to total cost |
| 7. ORDER BY with LIMIT | Why a LIMIT above a Sort cannot avoid the sort |
| 8. OR across two columns | A predicate the optimizer reports as Blocked, and the OR selectivity formula |
| 9. Where the estimator is wrong | A skewed column: run EXPLAIN ANALYZE to see the error measured |
| 10. Outside the supported subset | What a clean failure looks like |

None of them claims a result. Pressing Analyze runs the real engine, and if the output
disagrees with the description then the description is what is wrong.

### Testing the frontend

```bash
cd web
npm run typecheck    # tsc --noEmit, strict + noUncheckedIndexedAccess
npm test             # 124 Vitest tests
```

The fixtures the component tests run against are **real engine output**, captured by
`web/src/test/generate-fixtures.mjs` from the same WebAssembly module the browser
loads. Re-run it after a contract change; the diff is the point. A hand-written fixture
would encode what someone believed the engine emits, and would keep the tests green
through the first field rename that broke the app.

Two things are deliberately **not** covered by that suite, because jsdom cannot cover
them honestly: it reports every element as 0x0, so the graph canvas cannot lay anything
out, and React Flow is replaced by a stub that renders the nodes and nothing else
(`web/src/test/reactFlowStub.tsx` explains why at length). Layout, zoom, the real
WebAssembly module instantiating in a browser and the database round trip are covered
by the end-to-end run instead:

```bash
# needs: the module built and synced, the API server running, the preview serving
node web/e2e/browser-check.mjs
```

33 assertions against a real Chromium, a real `qpe.wasm` and a real PostgreSQL. It
earned its place on the first run by finding three defects nothing else had: the
wrapper's WASI stub list was missing two imports, so the module would not instantiate
in a browser at all; the committed `.wasm` predated a schema change, so a sample query
failed to bind; and the header overflowed by 165px at 820px wide.

### Known limitations of the interface

| Limitation | Note |
|---|---|
| The API types are hand-written from the C++ serializers | Same weakness as the analysis contract. A rename surfaces at runtime, not at build time. Generating them is the fix |
| One process per database request | The server spawns `qpe-pg` per call. Fine for a developer tool, not for a deployment — Milestone 9/10 |
| No streaming or pagination of query results | `Run query` returns a whole result set |
| Statistics are imported per request | A long-running server would need invalidation |
| The editor's completion uses the fixture table names | It must work with no server; a mismatch shows up as a binder error with a position |
| No saved queries or history | Deliberately out of scope |
| The graph is pointer-driven | Node selection is keyboard-reachable through the tab strip and details panel, but panning and zooming are not |
