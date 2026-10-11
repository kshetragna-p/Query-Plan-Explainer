# Archive manifest — Query Plan Explainer & Mini Query Optimizer

Archive: `query-plan-explainer-complete.zip`
Contents: the complete working source tree at commit `45c07de`, Milestones 1–10.

Everything below was listed by walking this archive's own contents, not transcribed.

---

## 1. What this is

A miniature but technically substantial SQL query optimizer. A C++17 engine lexes,
parses, binds, converts to relational algebra, builds a logical plan, applies
rule-based rewrites, estimates cardinality and cost, and selects physical operators.
The same engine is compiled to WebAssembly and driven from a React + TypeScript
interface, and its estimates are compared side by side with PostgreSQL's `EXPLAIN`.

**The engine plans queries; it does not execute them.** No number anywhere in this
project is a measured speedup. See `docs/benchmark-results.md` §Methodology.

Start here: **`README.md`** → **`ARCHITECTURE.md`** → `docs/internals/`.

---

## 2. Top-level layout

| Path | Files | Size | What it holds |
|---|---:|---:|---|
| `core/` | 114 | 960K | The engine: lexer, parser, AST, binder, relational algebra, logical planner, optimizer rules, join enumerator, statistics, cost model, physical planner, JSON serialization, PostgreSQL adapter, C API |
| `cli/` | 3 | 56K | `qpe` (analysis, every stage) and `qpe-pg` (PostgreSQL comparison) |
| `tests/` | 36 | 560K | 707 GoogleTest cases, including differential, property and live-database suites |
| `bench/` | 4 | 68K | The 20-query benchmark harness and the report generator |
| `tools/` | 1 | 24K | `pipeline-audit.mjs` — 618 cross-stage invariants against the real `.wasm` |
| `ts/` | 6 | 72K | The TypeScript wrapper over the WebAssembly C ABI, plus its smoke test |
| `wasm/` | 5 | 3.2M | The C ABI shim, its CMake, and the **built `qpe.wasm`** (see §4) |
| `web/` | 50 | 4.2M | The React + TypeScript + Vite interface, its tests, and the browser end-to-end check |
| `server/` | 3 | 44K | The Node HTTP boundary between the browser and PostgreSQL, and its tests |
| `db/` | 3 | 24K | `schema.sql`, `seed.sql`, `readonly-role.sql` |
| `docs/` | 24 | 1.4M | Internals chapters, benchmark results, audit, SQL subset, milestone reports, screenshots |
| `scripts/` | 3 | 24K | `build-wasm.sh`, `sync-wasm.sh`, `local-postgres.sh` |
| `.github/` | 1 | 20K | The CI workflow, 7 jobs |
| `third_party/` | 245 | 4.5M | GoogleTest, vendored so the C++ build needs no network |
| `.git/` | — | 7.0M | Full history, every milestone commit from Milestone 2 onward |

## 3. Files at the top level

| File | Purpose |
|---|---|
| `README.md` | Entry point: what it does, how to run it, what the numbers mean, what it cannot do |
| `ARCHITECTURE.md` | Component and pipeline diagrams, the 7 algorithms with complexity, the design-decision trade-off table |
| `INTERVIEW_GUIDE.md` | Sections A–H: explanations, trade-offs, algorithm Q&A, rejected alternatives, 8 measured failure cases, demo script, resume bullets |
| `SECURITY.md` | Threat model and the three read-only layers, with the verified refusal table |
| `MANIFEST.md` | This file |
| `CMakeLists.txt` | Top-level build. `QPE_BUILD_BENCH` is off by default |
| `Makefile` | Every developer command. Run `make` for the list |
| `docker-compose.yml` | The documented PostgreSQL setup |
| `.env.example` | Every environment variable, with empty password placeholders |
| `.gitignore` | What is deliberately not committed, with reasons |

## 4. Generated artifacts that ARE included, and why

Two files are build output rather than source, and are shipped anyway because the
documented workflow depends on them:

| Path | Size | Why it is here |
|---|---:|---|
| `wasm/dist/qpe.wasm` | 3.1 MiB | The engine compiled to WebAssembly. Rebuilding it needs **wasi-sdk**, which is a large external toolchain. Shipping it means the web interface runs from this archive with nothing but Node and npm |
| `web/public/qpe.wasm` | 3.1 MiB | The same bytes, where Vite serves them from. Written by `scripts/sync-wasm.sh` |

Each has a `build-info.json` beside it recording the toolchain and build timestamp.

**Both are reproducible from source in this archive:**

```bash
./scripts/build-wasm.sh     # needs wasi-sdk at /opt/wasi-sdk (or WASI_SDK_PATH)
./scripts/sync-wasm.sh      # copies the result into web/public/
node ts/smoke-test.mjs      # 51 checks against whatever module is there
```

`scripts/sync-wasm.sh` warns if the engine sources are newer than the module, which is
how a stale `.wasm` was caught in Milestone 8.

The committed web test fixtures (`web/src/test/fixtures/*.json`) are also generated —
by `node web/src/test/generate-fixtures.mjs`, from the real engine — and are committed
on purpose so the frontend tests run without a wasm build.

## 5. What is deliberately NOT included

| Excluded | Why | How to get it |
|---|---|---|
| `node_modules/` (web and ts) | Generated, large, platform-specific. Both **lockfiles are included**, which is what makes the install reproduce the exact toolchain that was verified | `cd web && npm ci` (and `cd ts && npm ci`) |
| `build/`, `build-asan/`, `build-wasm-wasi/` | CMake output | `cmake -S . -B build && cmake --build build` |
| `web/dist/` | Vite production output | `cd web && npm run build` |
| `web/e2e/screenshots/` | Scratch output of the browser run. The curated ones under `docs/screenshots/` **are** included | `node web/e2e/browser-check.mjs` |
| `.env` | Never existed in this repository and is gitignored | `cp .env.example .env`, then fill it in |
| Any credential, key, certificate or token | None has ever been committed — verified against the full git history | — |

## 6. Source scale

| Language | Lines |
|---|---:|
| C++ engine and CLI (`core/`, `cli/`) | 17,945 total; 12,524 non-blank non-comment |
| C++ tests (`tests/`) | 11,445 |
| TypeScript and TSX (`web/src/`, `ts/`) | 8,482 |
| CSS | 1,241 |
| Markdown documentation | 10,678 |

The comment-to-code ratio in `core/` is deliberate: the engine is meant to be read.

## 7. Where the verification lives

| Suite | Count | Command |
|---|---:|---|
| C++ | 707 | `./build/tests/qpe_tests` |
| Frontend | 126 | `cd web && npm test` |
| HTTP boundary | 22 | `node --test server/qpe-server.test.mjs` |
| WebAssembly C ABI | 51 | `node ts/smoke-test.mjs` |
| Browser, end to end | 33 | `node web/e2e/browser-check.mjs` |
| Cross-stage invariants | 618 | `make audit` |

Plus 2,100 generated queries per differential run and mutation testing over 39 planted
bugs. `docs/milestone-9-10-report.md` §4 has the actual measured results.

## 8. Setup, shortest path

```bash
unzip query-plan-explainer-complete.zip
cd query-plan-explainer

# Engine and tests — needs only a C++17 compiler and CMake. No network, no database.
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build -j"$(nproc)"
./build/tests/qpe_tests          # 682 pass, 25 skip (the live-database tests)

# The interface — needs Node. Uses the shipped .wasm, so no wasi-sdk required.
cd web && npm ci && npm test && npm run build && npx vite preview --port 4173
```

`README.md` §3 and `docs/milestone-9-10-report.md` §10 have the full sequence, including
the database and the browser run.

---

## 9. Verification of this archive

This archive was extracted into an empty directory and the documented workflow was run
there. Every row is the actual result of the command named, run from the extracted copy
— not from the working repository it was packaged from.

| Check | Command (run inside the extracted archive) | Result |
|---|---|---|
| Checksum | `sha256sum -c SHA256SUMS.txt` | **OK** |
| Git history survived | `git log --oneline` | **Full history present**, back to the Milestone 2 commit; working tree clean in the extracted copy |
| Build from scratch | `cmake -S . -B build && cmake --build build` | **Clean**, 0 warnings, 0 errors |
| C++ suite, no database | `./build/tests/qpe_tests` with `PG*` unset | **682 pass, 25 skip, 0 fail** |
| `make verify` on a bare machine | `make verify` | **Green** — compiler and CMake only, no database, no Node, no network |
| C++ suite, live database | `./build/tests/qpe_tests` | **707 / 707 pass** |
| Sanitizers | `make sanitize` | **707 / 707 pass**, 0 ASan reports, 0 UBSan reports |
| Shipped `.wasm` works | `node ts/smoke-test.mjs` | **51 / 51 pass** — with no wasi-sdk installed |
| Cross-stage audit | `make audit` | **618 invariants, all hold** |
| **`.wasm` is reproducible from the shipped source** | `./scripts/build-wasm.sh` then `md5sum` | **Byte-identical** to the shipped artifact (`8cc2e9a0cc914fc2fcdc9b32d882ff15`) |
| Frontend install from the lockfile | `cd web && npm ci` | **Succeeds** |
| Frontend type-check, tests, build | `npx tsc --noEmit && npx vitest run && npx vite build` | **Clean; 126 / 126 pass; build succeeds** |
| HTTP boundary | `node --test server/qpe-server.test.mjs` | **22 / 22 pass** |
| Browser, end to end | `node web/e2e/browser-check.mjs` | **33 / 33 pass** — real Chromium, the shipped `.wasm`, real PostgreSQL, real `EXPLAIN ANALYZE` |
| Read-only gate, layer 1 | `--gtest_filter='PostgresLive.DestructiveStatementsAreRefusedAndTheDataSurvives'` | **Pass** — 11 statements refused, row count asserted unchanged |
| Secrets | `make check-secrets` | **5 / 5 ok** |
| Benchmark harness | `make bench` | **Runs; 20 queries planned on every table** |
| CLI | `./build/cli/qpe --sql '…' --physical` | **Produces a costed physical plan** |

The byte-identical `.wasm` rebuild is the strongest claim here: the generated artifact
shipped in §4 is exactly what this archive's own source produces, so including it is a
convenience rather than a dependency.

**A note on ordering, so the table above is not read as more than it is.** The run
recorded above was performed on an archive built one commit earlier — the only
difference between that archive and this one is this file. After adding it, the
checksum, git integrity, from-scratch build, both C++ suite runs, the WebAssembly smoke
test, the cross-stage audit and the secret check were **re-run against the final
artifact** and reproduced the results shown. The sanitizer run, `npm ci`, the frontend
suite and the browser check were not repeated, because the C++, TypeScript and
WebAssembly inputs to those are bit-identical between the two archives; the commands are
in the table and reproduce on demand.

### What could not be verified, and why

| Not verified | Reason |
|---|---|
| **The Docker Compose path** (`make db-up`, `make db-load`) | No Docker daemon is available in the packaging environment. `docker-compose.yml` and the Make targets are correct by inspection and expand correctly under `make -n`, but were not executed. All database verification above went through `scripts/local-postgres.sh`, which creates an equivalent cluster from the same `db/*.sql` files. **`make db-load` gained the `readonly-role.sql` step at the packaging commit and that specific line has never been executed** |
| **GitHub Actions** | This repository has no remote, so `.github/workflows/ci.yml` has never run as CI. It is valid YAML with 7 correctly-shaped jobs, and every command inside it was run by hand, but the workflow as a workflow is untested |
| **Browsers other than Chromium, and any OS other than Linux** | Only Chromium on Linux was exercised |
| **Any deployment** | Nothing has been deployed. Nothing is known about behaviour behind a proxy, under TLS, or with concurrent users |

### Prerequisites for a full reproduction

| Needed for | Prerequisite |
|---|---|
| Engine, CLI, tests | A C++17 compiler and CMake ≥ 3.16. Nothing else — GoogleTest is vendored |
| The live-database tests (25 of 707) | A reachable PostgreSQL. `make pg-start pg-load` builds one locally with no Docker and no password |
| The web interface | Node ≥ 18 and npm. The shipped `.wasm` means **no wasi-sdk is required** |
| Rebuilding the `.wasm` | wasi-sdk at `/opt/wasi-sdk`, or `WASI_SDK_PATH` pointing at it |
| The browser end-to-end check | A Chromium binary. `CHROMIUM=/path/to/chrome` overrides the default lookup |
| `make bench-report`'s PostgreSQL columns | A reachable PostgreSQL. Without one, those tables are omitted rather than faked |
