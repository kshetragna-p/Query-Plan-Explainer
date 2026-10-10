# The WebAssembly boundary

*Part of the Query Plan Explainer internals. [Back to the README](../../README.md) · [Architecture](../../ARCHITECTURE.md)*

---

## WebAssembly

### Why WASM at all

The alternative is a server that parses SQL. WASM is better here for three reasons:

1. **The analysis is a pure function.** Parse, plan, optimize, estimate — no I/O, no state,
   no database. Pushing it to the client removes a network round trip from every keystroke
   and lets the editor show a plan as the user types.
2. **It is the same code.** A JavaScript reimplementation of the optimizer would be a second
   thing to keep correct, and the two would drift. The module is compiled from
   `core/src/`, the same sources the C++ tests exercise.
3. **It keeps the trust boundary clean.** The analysis half has no credentials and needs
   none; shipping it to the browser makes that structural rather than conventional.

### How the WebAssembly build is wired

```
                      core/src/   (the engine: parser, planner, optimizer, cost model)
                     /                                   \
                    /                                     \
          native build                                 wasm build
     ┌──────────────────────┐                   ┌──────────────────────┐
     │ qpe      (analysis)  │                   │ qpe.wasm             │
     │ qpe-pg   (database)  │                   │   exports:           │
     │ qpe_wasm_api (lib)   │                   │     qpe_analyze_query│
     │   └─ linked into     │                   │     qpe_check_policy │
     │      the test suite  │                   │     qpe_free         │
     └──────────────────────┘                   └──────────┬───────────┘
                                                            │
                                                  ts/src/queryEngine.ts
                                                            │
                                                  web/  (the React interface)
```

One core, two builds. `wasm/qpe_api.cpp` is compiled by **both**: there is no
`engine_wasm.cpp`, no second implementation, and no `#ifdef __EMSCRIPTEN__` in the boundary
source. The native target exists precisely so the C ABI can be tested by the ordinary C++
suite — a boundary that can only be exercised through a browser is a boundary that does not
get tested.

### The serialization boundary

```c
const char* qpe_analyze_query(const char* sql, const char* optionsJson);
void        qpe_free(const char* result);
const char* qpe_check_policy(const char* sql);
const char* qpe_engine_version(void);
int         qpe_contract_version(void);
```

JSON in, JSON out. That is the whole surface.

**Why a C ABI rather than Embind.** Embind can expose C++ classes to JavaScript directly,
and that is the wrong thing here:

* *Lifetime across a language boundary.* An Embind-exposed `PhysicalNode` is a JavaScript
  handle to C++ memory that JavaScript must remember to `.delete()`. Forget one and it
  leaks; use one after deleting its owner and the module traps. A JSON string is copied out
  and the C++ side owns nothing afterwards.
* *Coupling.* An exposed class makes every field name part of the frontend's API. Renaming
  a private member would break a React component. With JSON, the serializers in
  `core/src/json/` are the only contract — and they have been the documented wire format
  since Milestone 2.
* *Toolchain independence.* Embind is Emscripten-specific. A plain C ABI compiles under
  Emscripten, under wasi-sdk, and natively.

**Why one coarse call rather than many fine ones.** Each crossing costs a JS-to-wasm
transition plus copies in and out of linear memory. A fine-grained API — `getTokenCount()`,
`getPlanNode(i)`, `getCost()` — turns a 40-node plan into hundreds of crossings, and forces
the module to keep engine state alive between them, which reintroduces the lifetime problem
above.

One call means one parse, one optimization, one serialization, and **no state between calls
at all**. The module is a pure function from string to string, so it cannot leak, needs no
teardown, and is safe to call concurrently from several workers. A test runs 50 interleaved
analyses and asserts byte-identical output for the same input.

The cost: a caller wanting only the AST still pays to build the physical plan. The
`optionsJson` flags trim the genuinely large parts (`includeTokens`,
`includeEnumerationTrace`), and the honest note is that the fixed cost is small — the
engine plans a query in well under a millisecond and the JSON is tens of kilobytes.

### Building the module

```bash
./scripts/build-wasm.sh              # auto-detect a toolchain
./scripts/build-wasm.sh emscripten   # force Emscripten
./scripts/build-wasm.sh wasi         # force wasi-sdk
```

**Emscripten is the right choice for the browser** and the one to use if available. It
emits a JavaScript loader beside the `.wasm` that handles instantiation, memory growth and
string marshalling, and the result works in every browser with no further glue.

**wasi-sdk** is the fallback: a standalone `wasm32-wasi` module with no JavaScript at all,
which Node instantiates directly and a browser runs with a small shim. It is also proof
that the boundary is a plain C ABI rather than something Emscripten-shaped — the same
`qpe_api.cpp` compiles under both and under the native compiler.

One wrinkle, and it is a decision from Milestone 2 paying off. wasi-sdk ships a `libc++abi`
built **without exception support**, so `__cxa_throw` does not exist to link against.
Architecture Decision 3 says the engine does not use exceptions — and it did not, until
Milestone 7 reached for `std::stoi` in four places and needed `try`/`catch` around it. Those
were the only `try` blocks in `core/`, and they were the entire reason the module would not
link. Replacing them with `strtod`/`strtoll`-based parsing (`core/src/common/parse_number.hpp`)
made the engine exception-free as documented, and the wasm build needs no special case. The
module is compiled `-fno-exceptions`, which turns the standard library's own internal
throws into `abort()` — the right behaviour where a 4 GB allocation failure is not
recoverable anyway.

### TypeScript wrapper

```typescript
import { QueryEngine } from './ts/src/queryEngine.js';

const engine = await QueryEngine.load();
const result = engine.analyzeQuery('SELECT name FROM users WHERE age > 20');

if (result.success) {
  console.log(result.physicalPlan.cost.totalCost);   // typed
  console.log(result.costSummary.confidence);        // 'from statistics' | ...
} else {
  console.log(result.error.type, result.error.line); // narrowed to the failure case
}
```

`ts/src/contract.ts` is the whole interface — hand-written rather than generated, because
generating it would couple the two again in a different direction: a field would appear in
the contract because a member exists, not because the frontend needs it.

`QueryAnalysisResult` is a **discriminated union** on `success`, so the compiler enforces
that the error case is handled. That is the reason the contract is not `any`: the one thing
a frontend must never do is read `result.physicalPlan` without checking whether the analysis
succeeded.

`tsconfig.json` runs `strict` plus `noUncheckedIndexedAccess`. Those flags caught four real
errors in the wrapper on their first run, including a `Uint8Array<ArrayBufferLike>` that
could have been a `SharedArrayBuffer`.

### Smoke test

```bash
make wasm && make wasm-smoke
```

```
51 passed, 0 failed

Worked example result:
  plan root ......... PhysicalProject
  estimated rows .... 980196
  estimated cost .... 49311.73 cost units
  confidence ........ from statistics
  join selected ..... PhysicalHashJoin (build on left)
  alternative ....... PhysicalNestedLoopJoin at 2.64e+09
  module memory ..... 32.0 MiB
```

It checks every stage the contract promises, that pushdown and pruning actually fired, that
the join was chosen by cost with the loser recorded, that estimates carry their provenance,
that errors are structured rather than thrown, and that 300 repeated analyses do not grow
memory.

It found a real bug on its first run: the TypeScript contract flattened
`optimization.summary` onto `optimization`, because I wrote it from memory rather than from
the serializer. That is exactly what a smoke test across a real boundary is for.

### Analysis and execution are separate

| | Analysis | Execution |
|---|---|---|
| Where | Browser, in WASM | Server, in `qpe-pg` |
| Entry point | `analyzeQuery(sql)` | `POST /api/database/...` → `qpe-pg` |
| Needs a database | No | Yes |
| Holds credentials | No | Yes |
| Side effects | None | `EXPLAIN ANALYZE` executes |

The browser WASM module must never own a PostgreSQL connection. It has no sockets, so it
cannot — the design makes the rule unnecessary rather than relying on it. The interface
built in Milestone 8 reaches the database through `server/qpe-server.mjs`, which runs the
policy gate by calling through `qpe-pg` rather than trusting the browser's advisory
check — an endpoint that trusted that check would be trusting its own client.
[SECURITY.md](../../SECURITY.md) has the full argument.

---
