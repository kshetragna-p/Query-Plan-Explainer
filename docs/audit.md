# Repository audit

The Milestone 9 starting point: what is implemented, what is partial, what was never
verified, and what is actually wrong. Written before any Milestone 9/10 work so the
claims below are about the inherited state, with the findings and their fixes recorded
underneath each one.

Re-runnable evidence: `node tools/pipeline-audit.mjs`.

---

## 1. What is implemented

Measured, not estimated — `find … | wc -l` over the tree:

| Area | Lines | Status |
|---|---|---|
| `core/src/sql` — lexer, parser | 1,259 | Complete for the frozen subset |
| `core/src/ast` | 695 | Complete |
| `core/src/binder` | 1,094 | Complete |
| `core/src/algebra` | 316 | Complete |
| `core/src/plan` — logical planner, validator | 944 | Complete |
| `core/src/opt` — rules, join graph, DP enumerator | 2,497 | Complete for INNER joins |
| `core/src/stats` | 526 | Complete |
| `core/src/cost` — selectivity, cardinality, cost model | 2,024 | Complete, simplified by design |
| `core/src/physical` | 932 | Complete for the 8 operators |
| `core/src/db` — adapter, gate, EXPLAIN, statistics, catalog | 2,798 | Complete |
| `core/src/compare` | 724 | Complete |
| `core/src/api`, `core/src/json` | 2,390 | Complete |
| `cli` — `qpe`, `qpe-pg` | 994 | Complete |
| `wasm` — the C ABI | 267 | Complete |
| `server` — the HTTP boundary | 755 | Complete |
| `web/src` — the React interface | 5,416 | Complete |
| `tests/unit` | 10,170 | 699 cases |

## 2. Partially implemented, and honest about it

| Feature | State |
|---|---|
| Outer joins | **Not supported.** Rejected at the parser with a position and a hint, never silently mis-planned. The pushdown rule is INNER-only by construction |
| Index scans, merge joins | Not modelled. The cost model has no access-path concept, so a plan comparison against PostgreSQL legitimately differs in shape when PostgreSQL uses an index |
| Interesting orders | Not modelled. One plan per relation subset, so no sort-enabling join order is ever chosen |
| Query execution | **The engine does not execute queries.** It plans them. Execution and actual row counts come from PostgreSQL alone, and §3 is about keeping that distinction visible |
| Multi-column statistics | Not modelled. The independence assumption applies everywhere |
| Emscripten build | Supported in `scripts/build-wasm.sh`, unverified here — the CDN is unreachable in this environment, so the wasi build is what ships |

## 3. Correctness: what is tested, and what is not

This is the part that matters most for an honest claim.

**Tested, with the mechanism named:**

| Property | How |
|---|---|
| Rewrites preserve results | A differential test *executes* the original and optimized plans with a test-only reference evaluator over 2,100 randomly generated queries per run and demands identical results |
| The optimizer has no silent bugs | Mutation testing: 39 deliberately planted bugs, 37 caught, 2 documented as provably unreachable clamps |
| Plans are structurally valid | `PlanValidator` runs on every rewrite; a rule that produces an invalid plan causes a fallback to the original, reported as `fellBack` |
| Cross-stage agreement | `tools/pipeline-audit.mjs` — 618 invariants over 11 queries |
| The boundary cannot be bypassed | 33 `SqlPolicy` tests, 11 destructive statements refused against a live database with row counts unchanged |

**Not verified, and not claimed:**

* The engine's own results against PostgreSQL's, for the simple reason that the engine
  has no executor outside the test harness. What *is* compared is plan shape and
  cardinality, which is what §6 of the benchmark report measures.
* Any claim that our plans are faster. No such measurement exists, and the cost types
  are arranged so that it cannot be fabricated.

## 4. Build and test commands that exist

| Command | What it does |
|---|---|
| `cmake -S . -B build && cmake --build build -j` | The engine, both CLIs, the tests |
| `./build/tests/qpe_tests` | 699 cases |
| `node --test server/qpe-server.test.mjs` | 22 cases |
| `cd web && npm test` | 126 cases |
| `node ts/smoke-test.mjs` | 51 checks against the real module |
| `node web/e2e/browser-check.mjs` | 33 assertions in a browser |
| `node tools/pipeline-audit.mjs` | 618 cross-stage invariants |
| `./scripts/build-wasm.sh`, `./scripts/sync-wasm.sh` | The WebAssembly module |
| `./scripts/local-postgres.sh {start,load,env}` | A real database without Docker |
| `make verify`, `make verify-all`, `make check-secrets` | Grouped |

## 5. Findings

Ordered by severity. Every one was fixed; the fix is named.

### F1 — A negative operator cost was displayed as a cost (medium)

`tools/pipeline-audit.mjs`, on its first run, flagged two queries where a node cost
*less* than its child and reported a negative `operatorOnlyCost`:

```
[sort-limit] #4 costs at least as much as its child #3 — 18609.67 < 18859.64
[everything] #11 reports its own cost non-negatively — operatorOnlyCost −1.2375
```

**The model was right and the assertion was wrong.** A `LIMIT` stops its child early,
so it legitimately costs less than running that child to completion — PostgreSQL's
`EXPLAIN` shows exactly this shape. The real defect was in the interface: the cost
chart scaled bars by a signed maximum, so a negative value was drawn at the minimum
width with an unexplained `−249.97` beside it, and the details panel read
`THIS OPERATOR ALONE: −249.97`, which looks like a bug rather than like information.

Fixed in three places:
* The audit invariant is now stated precisely — a LIMIT must cost at least its child's
  startup and at most its child's total — rather than relaxed to `>= 0`.
* Four C++ tests (`PhysicalPlanner.CostIsMonotonicUpTheTreeExceptThroughALimit` and
  friends) pin it, including that **only** a LIMIT may report a negative own cost; any
  other operator doing so would mean the cost model had lost a child's contribution.
* The UI now draws work avoided in a distinct colour, labels it `avoided`, and the
  details panel says *Work this operator avoids* with a sentence explaining why.

### F2 — The CLI banner had been wrong for two milestones (low)

`qpe --help` announced "Milestone 6" while the engine was at Milestone 8, and
`engineVersion()` returned a hardcoded `0.7.0` that three `package.json` files
disagreed with.

Fixed by making `qpe::engineVersion()` the single source — the CLI banner, the
WebAssembly export and every serialized document now read it from one place — and
removing milestone numbers from banners entirely. A number nobody has to remember to
update is the only kind that stays correct.

### F3 — Inherited from the Milestone 8 verification, recorded here for completeness

* The committed `.wasm` predated a schema change, so a sample query failed to bind.
  `scripts/sync-wasm.sh` now warns when any engine source is newer than the module.
* `QueryEngine`'s WASI stub table was hardcoded and incomplete, so the module would
  not instantiate in a browser. It is now generated from `WebAssembly.Module.imports()`.
* A `may be used uninitialized` warning appeared only in a *clean* build, so two
  milestones had reported "zero warnings" without it being true of a fresh checkout.

## 6. The pipeline, traced

`SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id WHERE u.age > 25 AND o.amount > 100`

| Stage | Output | Checked against |
|---|---|---|
| Lexer | 28 tokens, each with a source location | — |
| Parser | `SelectStatement` with 2 select items, 1 join, 1 `AND` predicate | Locations index into the source |
| Binder | 2 relations, every column resolved to `(relation, columnIndex)` | Catalog |
| Algebra | `π_{u.name,o.amount}(σ_{…}(users ⋈ orders))` | — |
| Logical plan | 5 nodes: Project → Filter → Join → Scan, Scan | Schema propagates to the root |
| Optimizer | 4 events; 8 nodes after pushdown and pruning | **No relation, predicate or output column lost** (audit) |
| Join order | 2 relations, so no reordering is possible — reported as such | — |
| Estimation | 980,196 rows at the root, `from statistics` | Summary equals the root (audit) |
| Physical plan | 8 nodes, hash join with the build on the left | Every `logicalNodeId` exists (audit) |
| JSON | One document, contract v1 | Parsed by the engine's own parser |
| Browser | 8 nodes drawn, same figures | 33 browser assertions |

The invariants that make this a check rather than a description are in
`tools/pipeline-audit.mjs`: summary counts equal the plans', the headline figures equal
the physical root's, costs are monotonic up the tree except through a LIMIT, the
summary confidence is the *worst* node's rather than the best, every optimizer event
names a node that exists, and no field anywhere offers a cross-system ratio.

## 7. Risks that remain

| Risk | Mitigation, or why it is accepted |
|---|---|
| The API types in `web/src/api/types.ts` are hand-written from the C++ serializers | A rename surfaces at runtime, not at build time. Generating them is the fix and is not done |
| One process per database request | Fine for a developer tool, documented as unsuitable for deployment |
| The engine has no executor | Stated everywhere it matters. Nothing claims a measured speedup |
| jsdom cannot test layout | The browser run covers it; the division of labour is written down rather than implied |
