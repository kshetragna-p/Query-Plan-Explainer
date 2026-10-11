# Milestones 9 + 10 — Completion Record: Testing, Benchmarking, Production Polish and Interview Readiness

**Scope delivered:** a repository audit; a cross-stage invariant auditor; a 20-query
benchmark harness with per-rule attribution; a real third security layer for read-only
access; four defect fixes with regression tests; a CI pipeline that needs no credentials;
and a documentation set rebuilt for a reader who has never seen the project.

**What this milestone is *not*:** new engine features. The only `core/` changes are two
defect fixes and one API addition the benchmark needed. The architecture is unchanged.

**Three statements up front, because they are what this milestone could most easily have
got wrong:**

1. **No test was weakened to get a green suite.** Two things disagreed during this
   milestone and in both cases the *test* was wrong and was made stricter, not looser.
   The LIMIT cost invariant was restated precisely rather than relaxed (§6.3), and the
   read-only-role assertion was widened to accept the *two different* refusals PostgreSQL
   genuinely produces, with a comment saying why both are the layer working (§6.6).

2. **Every number in this report came out of a command run in this environment**, and
   §4 gives the command for each. Where a figure moves between runs, §5.4 says so and
   says why. Where something could not be verified, §8 says so with the label
   `BLOCKED` or `NOT CONFIGURED` rather than a silent omission.

3. **The read-only gate is now three layers, and the third one exists.** It was
   documented in Milestone 7 and never created. That is a security claim that was not
   true, which is worse than a missing feature, and §7 is the record of fixing it.

---

## 1. Summary of changes

| Area | What changed | Why |
|---|---|---|
| Verification | New cross-stage auditor (`tools/pipeline-audit.mjs`), 618 invariants over 11 queries against the real WebAssembly module | Unit tests see one stage each; the defects that survived to Milestone 9 were all at the *seams* between stages |
| Benchmarking | New harness (`bench/`), 20-query corpus, per-rule attribution, generated report | A claim about which optimization helps needs a measurement per rule, not a narrative |
| Security | `db/readonly-role.sql` creates the `qpe_ro` role; 3 live tests that deliberately bypass layers 1 and 2 | Layer 3 was documented but did not exist |
| Robustness | Parser depth guard; diagnostic line cropping | Both were crashes or near-crashes in the browser, where the engine is WebAssembly |
| Correctness | Physical planner's uninitialized-switch path removed | A clean-build-only warning, i.e. a real uninitialized read |
| Interface | Negative own-cost rendered as "avoided" rather than a bare minus sign | Found by the auditor; the model was right and the display was wrong |
| CI | `.github/workflows/ci.yml`, 7 jobs | Basic tests must not depend on a credential or a live server |
| Documentation | README and ARCHITECTURE rewritten; 8 internals chapters split out; pre-implementation design preserved as `docs/original-design.md`; new `INTERVIEW_GUIDE.md` | The old README was 2,859 lines, which is a reference manual, not an entry point |
| Developer commands | `make audit`, `make bench`, `make bench-report`; `audit` wired into `make verify` and `make verify-all` | The most valuable check in the project was reachable only by knowing a script path |
| Versioning | `engineVersion()` is the single source of truth, 1.0.0; `ts/` and `web/` manifests aligned | Three components reported three different versions |

---

## 2. Files created

### Verification and benchmarking

| File | Lines | Purpose |
|---|---|---|
| `tools/pipeline-audit.mjs` | 452 | 618 cross-stage invariants over 11 queries, against the real `.wasm` |
| `bench/benchmark.cpp` | 755 | The harness: 20-query corpus, stage timing, per-rule attribution, `--runs/--json/--no-stats/--only/--rules` |
| `bench/report.mjs` | 498 | Generates `docs/benchmark-results.md`, including the analysis prose, from the measured data |
| `bench/README.md` | 74 | Methodology and what the numbers are not |
| `bench/CMakeLists.txt` | 8 | Behind `QPE_BUILD_BENCH`, off by default |

### Security

| File | Lines | Purpose |
|---|---|---|
| `db/readonly-role.sql` | 54 | Creates `qpe_ro`: `LOGIN NOINHERIT`, `REVOKE ALL` then `GRANT CONNECT/USAGE/SELECT`, `ALTER DEFAULT PRIVILEGES`, `REVOKE CREATE ON SCHEMA public` |

### Continuous integration

| File | Lines | Purpose |
|---|---|---|
| `.github/workflows/ci.yml` | 238 | 7 jobs: engine, sanitizers, database, server, frontend, wasm, secrets |

### Documentation

Three of these replace existing files in place rather than being new paths —
`ARCHITECTURE.md` and `README.md` were rewritten, and `docs/original-design.md` holds the
old `ARCHITECTURE.md` unchanged apart from a note saying what it is.

| File | Lines | Purpose |
|---|---|---|
| `docs/audit.md` | 165 | The repository audit that opened this milestone, with findings F1–F3 |
| `INTERVIEW_GUIDE.md` | 528 | Sections A–H: explanations, trade-offs, algorithm Q&A, rejected alternatives, measured failure cases, demo script, resume bullets, likely follow-ups |
| `ARCHITECTURE.md` | 325 | Rewritten: component and pipeline diagrams, the 7 algorithms with complexity, the trade-off table, what would change at scale |
| `README.md` | 541 | Rewritten as an entry point, 20 sections |
| `docs/benchmark-results.md` | 342 | Generated; never hand-edited |
| `docs/original-design.md` | 1,312 | The pre-implementation plan, preserved with a note saying what it is |
| `docs/internals/*.md` | 2,463 | 8 chapters split out of the old README: pipeline, pushdown, pruning, join ordering, cost model, PostgreSQL, WebAssembly, web interface |
| `docs/milestone-9-10-report.md` | this file | |

## 2b. Files modified

| File | Change |
|---|---|
| `core/src/sql/parser.hpp` / `.cpp` | `depth_`, `kMaxExpressionDepth = 256`, an RAII `DepthGuard`, and the check at the top of `parseExpression` |
| `core/src/common/diagnostic.cpp` | Long source lines cropped to a 160-character window around the caret, with `...` marking each cut side; caret width clamped to the window |
| `core/src/opt/optimizer.hpp` | `setCostEstimator()`, so the benchmark can build partial rule sets |
| `core/src/api/analyze.cpp` | `engineVersion()` returns `1.0.0` and is documented as the single source of truth |
| `cli/main.cpp`, `cli/pgtool.cpp` | De-staled banners; `main.cpp` reads `qpe::engineVersion()` |
| `tests/unit/error_test.cpp` | +81 lines: 5 pathological-input regression tests |
| `tests/unit/physical_planner_test.cpp` | +99 lines: 4 plan-level cost invariant tests |
| `tests/unit/postgres_live_test.cpp` | +131 lines: 3 read-only-role tests using `connectReadOnlyRole()` and `executeInternal` to bypass layers 1 and 2 |
| `web/src/components/CostAnalysisPanel.tsx`, `NodeDetailsPanel.tsx` | Negative own-cost rendered as "avoided" / "Work this operator avoids" |
| `web/src/components/components.test.tsx` | +41 lines: 2 tests for the negative-cost display |
| `web/e2e/browser-check.mjs` | The engine-readiness wait no longer hardcodes a version prefix (§6.7) |
| `scripts/local-postgres.sh` | `load` now runs `readonly-role.sql`; new `env-readonly` command |
| `SECURITY.md` | Layer 3 rewritten with the verified refusal table |
| `Makefile` | `audit`, `bench`, `bench-report`; `audit` added to `verify` and `verify-all`; help text |
| `CMakeLists.txt` | `QPE_BUILD_BENCH` option and `add_subdirectory(bench)` |
| `ts/package.json`, `web/package.json` (+ lockfiles) | Version aligned to 1.0.0 |
| `web/src/test/fixtures/*.json` | Regenerated from the rebuilt engine — byte-identical, which is the evidence that the `core/` fixes changed no output |

Two fixes an earlier draft of this report claimed are **not** part of this milestone, and
`git log` is why the claim was removed: the physical planner's uninitialized-switch fix
(`soleImplementationOf`) and `scripts/sync-wasm.sh`'s staleness warning both landed in
commit `a8eacc4`, Milestone 8. They are recorded in
[`docs/milestone-8-report.md`](milestone-8-report.md), where they belong.

**50 files changed, 8,903 insertions, 4,059 deletions.** The deletions are almost entirely
the old README moving into `docs/internals/` and `docs/original-design.md`.

---

## 3. Exact commands

Run in this order from the repository root.

```bash
# 1. Database (no Docker needed; uses a local cluster on port 5433)
make pg-start
make pg-load                                   # schema, seed data, and the qpe_ro role
eval "$(./scripts/local-postgres.sh env)"

# 2. Native engine, CLI, tests
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo -DQPE_BUILD_BENCH=ON
cmake --build build -j"$(nproc)"
./build/tests/qpe_tests                        # whole suite
./build/tests/qpe_tests --gtest_filter='PostgresLive.*'
./build/tests/qpe_tests --gtest_filter='-PostgresLive.*'

# 3. Sanitizers
make sanitize                                  # ASan + UBSan, Debug, whole suite

# 4. WebAssembly
./scripts/build-wasm.sh
./scripts/sync-wasm.sh
node ts/smoke-test.mjs                         # C ABI across the boundary
make audit                                     # 618 cross-stage invariants

# 5. HTTP boundary and frontend
node --test server/qpe-server.test.mjs
cd web && npx tsc --noEmit && npx vitest run && npx vite build && cd ..

# 6. Browser, end to end (needs all three processes up)
node server/qpe-server.mjs &
(cd web && npx vite preview --port 4173 &)
node web/e2e/browser-check.mjs

# 7. Security and benchmarks
make check-secrets
make demo-safety
make bench
make bench-report                              # regenerates docs/benchmark-results.md

# Or the two aggregates
make verify                                    # C++ and secrets; compiler and CMake only
make verify-all                                # everything except the browser run
```

---

## 4. Actual results

Every row below is the output of the command named, run in this environment on
2026-10-10, against a live PostgreSQL 16 cluster.

| Check | Command | Result |
|---|---|---|
| Native build | `cmake --build build -j$(nproc)` | **Clean.** 0 warnings, 0 errors, with `-Wall -Wextra -Werror=switch` |
| C++ suite, with database | `./build/tests/qpe_tests` | **707 / 707 pass**, 50 suites, 2.3 s |
| C++ suite, no database | same, with `PG*` unset | **682 pass, 25 skipped, 0 failed** |
| Live-database suite only | `--gtest_filter='PostgresLive.*'` | **27 / 27 pass** |
| Sanitizers | `make sanitize` | **707 / 707 pass**, 44.8 s, **0 ASan reports, 0 UBSan reports** |
| Differential (execution) testing | inside the suite | 1,500 + 600 = **2,100 generated queries per run**; 12,885 result rows compared; optimized and unoptimized plans returned identical results every time |
| WebAssembly build | `./scripts/build-wasm.sh` | **Succeeds**, 3.1 MiB module, wasi-sdk |
| C ABI smoke test | `node ts/smoke-test.mjs` | **51 / 51 pass** |
| Cross-stage audit | `make audit` | **618 invariants across 11 queries, all hold** |
| Frontend type-check | `npx tsc --noEmit` | **Clean.** `strict` + `noUncheckedIndexedAccess`, 0 uses of `any` |
| Frontend tests | `npx vitest run` | **126 / 126 pass**, 6 files |
| Frontend production build | `npx vite build` | **Succeeds.** 336 modules; 84 kB app + 367 kB graph + 443 kB editor (25 / 119 / 147 kB gzipped) |
| HTTP boundary | `node --test server/qpe-server.test.mjs` | **22 / 22 pass**, 5 suites |
| Browser, end to end | `node web/e2e/browser-check.mjs` | **33 / 33 pass** — real Chromium, real `.wasm`, real PostgreSQL, real `EXPLAIN ANALYZE` |
| Read-only gate, layer 1 | `./build/tests/qpe_tests --gtest_filter='PostgresLive.DestructiveStatementsAreRefusedAndTheDataSurvives'` | **11 / 11 destructive statements refused** as `RejectedByPolicy`, with `count(*)` on `users` asserted unchanged in the same test |
| Read-only gate, layer 3 | `--gtest_filter='PostgresLive.PostgresItselfRefusesAWriteFromTheReadOnlyRole'` | **5 / 5 writes refused by PostgreSQL itself** when connected as `qpe_ro` through `executeInternal`, bypassing layers 1 and 2 |
| Read-only gate, demonstration | `make demo-safety` | **6 / 6 refused**, each printing the rule that refused it. This is a presentation subset of the 11 above, not a separate result |
| Secrets | `make check-secrets` | **5 / 5 ok** |
| Aggregate | `make verify-all` | **Green** |
| Documentation links | 52 markdown files scanned | **0 broken relative links** |
| Mermaid diagrams | rendered with `mmdc` 11.14.0 | **3 / 3 render** |
| CI workflow | parsed as YAML | **Valid.** 7 jobs, 1 service container |
| Hygiene | grep sweep over project sources | 0 `TODO`/`FIXME`/`HACK`, 0 `any`, 0 absolute paths, 2 `console.log` — both in the fixture generator, which is supposed to print |

**Test totals: 707 C++ + 126 frontend + 22 server + 51 smoke + 33 browser = 939 assertions
in named tests, plus 618 audited invariants and 2,100 generated queries per run.**

---

## 5. Benchmark results

Full tables: [`docs/benchmark-results.md`](benchmark-results.md). Methodology:
[`bench/README.md`](../bench/README.md).

### 5.1 The one thing to say first

**The engine plans queries; it does not execute them.** So there is no execution time
here and no speedup. Two kinds of number appear and are kept apart on purpose:

* **Measured planning time** — wall-clock microseconds per stage, steady clock, median
  of 200 repetitions. Real measurements of real work.
* **Estimated cost** — this engine's cost model applied to the plan before optimization
  and after, over the same statistics. One model's opinion of two plans in one set of
  units. It says what the optimizer *believes*, not what a database would *do*.

The baseline is the unoptimized logical plan put through the **same physical planner**.
Comparing an unoptimized logical estimate with an optimized physical one would be
comparing two different quantities and calling the difference an improvement.

### 5.2 What the measurements showed

| Finding | Evidence |
|---|---|
| Predicate pushdown carries two-relation joins | −24.9% on `q08` with pushdown alone |
| Join ordering carries three and four relations | −37.1% on `q10` with join-ordering alone, where pushdown alone does nothing (+0.0%) |
| **Projection pruning scores as a cost *increase*** | A consistent ≈ +6% |
| Estimation accuracy | 15 of 20 row estimates within 1.5× of PostgreSQL's, 17 within 2× |
| The two known misses are the two known assumptions | ≈0.19× on a deliberately skewed column; ≈1.87× on a long-tailed one |
| The join-order DP dominates optimizer time | ≈537 µs with reordering, ≈55 µs without, on four relations (`Release`); ~90% share. Total planning still under a millisecond |
| The relation cap works | ≈37 ms at 12 relations (261,625 splits examined), ≈7 ms at 13, where the enumerator emits `Blocked` with its reason and keeps the written order |

### 5.3 The projection-pruning result, which is a genuine finding against my own model

Pruning measures as a **+6% cost increase** on every query where it fires. That is not a
bug in pruning; it is a gap in the cost model. The model has **no row-width term**, so it
charges for the projection operators pruning inserts and cannot see the narrower rows they
produce. No wrong decision follows — pruning is a rule, applied unconditionally, not a
cost-based choice — but the figure misreports a real benefit, and the fix is a width term
in the cost model rather than a change to the rule.

I found this by building per-rule attribution and then reading the table, after having
written a narrative that said the gains came from pushdown. The narrative was wrong for
three- and four-relation queries. The report generator now computes the attribution per
query from the data, so the prose cannot drift from the numbers again.

### 5.4 Limitations of these measurements

* **Our figures are deterministic.** The seed data is a pure function of the row number
  with no `random()` anywhere, the fixture catalog is checked in, and the estimator and
  cost model are pure arithmetic — so every cost and row count in our columns reproduces
  exactly on a fresh clone.
* **PostgreSQL's row estimates are not.** They come from `pg_stats`, which `ANALYZE`
  builds from a *random sample*. `q18-skew` has been seen at both 8,708 and 8,727 rows
  across two loads of byte-identical data. The comparison ratios are good to two
  significant figures and no further; quote them as "roughly a fifth" and "nearly twice".
* **Planning times are the least reproducible numbers here.** Shared machine, cache
  effects, and build type all move them — `Release` versus `Debug` is an order of
  magnitude. Treat the *ordering* of the stages as the finding.
* **No cell divides our cost by PostgreSQL's.** The `Measurement` type has no arithmetic
  operators, so the ratio is not merely absent from the output; it is unwritable.
* **The corpus deliberately includes queries the optimizer cannot improve** (`q20`, and
  the `+0.0%` cells throughout). A benchmark containing only improvable queries is a
  flattering benchmark.
* **One optimizer outcome is unreachable from the corpus.** `Blocked` on predicate
  pushdown requires a `HAVING` clause, which the SQL subset does not support, so no query
  can produce it. The report says this rather than leaving a gap.

---

## 6. Bugs discovered and fixed

Each has a root cause, a focused fix, and a regression test. None was found by reading
the code; every one was found by a check built in this milestone.

### 6.1 Parser segfault on deeply nested parentheses

**Found by:** probing pathological input. **Severity:** crash.
50,000 nested parentheses killed the process with `rc=139`. The expression grammar
recursed once per level with nothing bounding it, so depth was limited only by the C
stack. The risk had been noted in Milestone 5 and left unaddressed.

**Root cause:** no depth bound in `parseExpression`.
**Fix:** a `depth_` counter, `kMaxExpressionDepth = 256`, and an RAII `DepthGuard` so the
counter cannot leak on an early return.
**Why it matters most in the browser:** in WebAssembly a stack overflow is a *trap* that
kills the module instance, costing the user their session, not just their query.
**Regression tests (3):** 50,000 levels is an error with a hint, not a signal; 200 levels
still parses; a 200-term `AND` chain still parses — the Pratt loop absorbs those
iteratively, so a guard in the wrong function would have broken generated `WHERE` clauses.

### 6.2 A diagnostic that printed a 100,000-character line

**Found by:** the same probe. **Severity:** unusable output, and a browser cost.
An error on a very long single-line query printed the whole line, burying the message and
shipping every byte through the JSON boundary.

**Root cause:** the caret renderer emitted the full source line unconditionally.
**Fix:** crop to a 160-character window around the offending column, mark each cut side
with `...`, and clamp the caret width to the window.
**Regression tests (2):** a 5,000-character line produces a diagnostic under 1 kB that
still contains a caret and a visible `...`; a short line is *not* cropped, which protects
the existing caret-alignment test.

**Evidence that §6.1 and §6.2 changed no analysis output:** the six web fixtures were
regenerated from the rebuilt engine and came back **byte-identical**. A depth guard and a
diagnostic crop should be invisible to every well-formed query, and that is the check that
says so rather than the assumption.

### 6.3 A negative operator cost shown as an unexplained minus sign

**Found by:** `tools/pipeline-audit.mjs`, on its first run. **Severity:** presentation.
The auditor flagged `#4 costs at least as much as its child #3 — 18609.67 < 18859.64`.

**Root cause: my invariant was wrong, not the model.** A `LIMIT` legitimately costs less
than its child, because it stops the child early — PostgreSQL's `EXPLAIN` shows exactly
the same shape. The engine was right. Two things still needed fixing:

* The invariant was **restated precisely rather than relaxed**: through a node that stops
  its child early, cost must be at least the child's *startup* cost and at most the
  child's *total*. That is a stronger statement than the one it replaced, and it is now
  also four C++ plan-level tests so the property lives with the code.
* The interface rendered the resulting negative own-cost as a bare `−249.97`, which reads
  as a bug. It now reads "avoided" / "Work this operator avoids", with 2 frontend tests.

This is the clearest argument for the auditor's existence: no unit test could have found
it, because every stage was individually correct.

### 6.4 A benchmark narrative that over-claimed

**Found by:** per-rule attribution contradicting my own prose. **Severity:** a false claim
in documentation.
I had written that the gains came from predicate pushdown. With rules enabled one at a
time, `q10` and `q11` showed pushdown alone at **+0.0%** and **−5.6%** while join-ordering
alone showed **−37%**.

**Fix:** the report generator now computes the attribution per query from the measured
data and names the responsible rule in a column, so the prose cannot drift again.

### 6.5 A corpus query described as doing nothing when it does something

**Found by:** reading the engine's own event output against my corpus comments.
I had labelled `q07` a `Blocked` no-op. The engine actually merges the `OR` predicate into
the `INNER JOIN` condition — valid because σ_p(R ⋈_θ S) ≡ R ⋈_{θ∧p} S.

**Fix:** corpus entry corrected and renamed `q07-or-into-join`; documented separately that
`Blocked` is unreachable from the SQL subset (§5.4).

### 6.6 A read-only-role test that asserted the wrong refusal

**Found by:** running the new layer-3 tests against the real server.
The test asserted `"permission denied"`, but `DROP TABLE` from a non-owner gives
`"must be owner of table orders"`.

**Fix:** accept either, with a comment explaining that **both** are layer 3 working —
PostgreSQL has two distinct refusal paths and pinning one would make the test brittle
without making it stricter. The test still fails if the statement *succeeds*, which is the
property that matters.

### 6.7 An end-to-end check that waited for a version string

**Found by:** re-running the browser check after the version bump. **Severity:** a check
that would silently stop checking.
`browser-check.mjs` waited for the engine status to contain the literal `'Engine 0'`. The
moment `engineVersion()` went to `1.0.0`, that became a 60-second timeout and a hard
failure — and, had the timeout been shorter or the check `try`-wrapped, it would have
become a check that quietly passed without verifying anything.

**Root cause:** a readiness wait coupled to the value it was waiting to observe.
**Fix:** wait on the same version-agnostic pattern the assertion on the next line uses
(`/Engine \d/`), with a comment recording why.

### 6.8 Stale figures in documentation

**Found by:** re-measuring every quoted number against a fresh run. **Severity:** false
precision.
Six figures across `README.md`, `ARCHITECTURE.md`, `INTERVIEW_GUIDE.md` and
`docs/internals/postgresql.md` no longer matched the engine: the long-tail ratio
(1.86× → ≈1.87×), the join-DP split (479/535 µs → ≈537/55 µs in `Release`), the relation
cap timing (8 ms → ≈7 ms), and the live-database test count (24 → 27).

**A seventh was worse than stale — it was untraceable.** Both this report and `README.md`
claimed "13 / 13 destructive statements refused". No command in the repository produces
13. `make demo-safety` prints **6**; the layer-1 live test covers **11** and asserts
`count(*)` unchanged in the same test; the layer-3 test covers **5** writes refused by
PostgreSQL itself. The figure was a number I had carried forward without a source, which
is the exact failure the milestone rules name, and it was caught only by trying to
re-derive it from a command. All three figures are now stated separately with the command
that produces each, and the demonstration subset is labelled as a subset rather than a
fourth result.

**Fix:** all re-measured and corrected; the claims now name the command and the build type
that produced them, and `docs/benchmark-results.md` gained a *Which of these numbers are
reproducible* section (§5.4) so the next reader knows which digits to trust. The
Milestone 7 report was **left as written** — it is a record of what was true then, and
editing it would be falsifying history.

---

### 6.9 `make verify` broken on a fresh clone by this milestone's own change

**Found by:** extracting the release archive into an empty directory and running the
documented commands, rather than assuming they still worked. **Severity:** a fresh clone
could not run the project's own entry-level verification.

Wiring `audit` into `make verify` (§1, *Developer commands*) looked like an improvement and
was a regression. `verify` is contracted to run with nothing but a C++ compiler and CMake;
`audit` needs `wasm/dist/qpe.wasm`, which needs the wasi-sdk toolchain and is not in the
repository. On a clean checkout `make verify` printed *"No module yet"* and exited 1.

**Root cause:** a target was added to an aggregate whose stated precondition it does not
meet.
**Fix:** `audit` removed from `verify` and left in `verify-all`, which already requires the
module through `ts-test` → `wasm-smoke`. The Makefile now carries a comment saying why,
`make help` says `audit` needs `make wasm` first, and `verify`'s closing message names the
toolchain as well as the database.
**Verified:** `make verify` is green on a fresh extraction of the delivered archive (§10).

This one is worth stating plainly because the mistake was mine and it was made *while
tidying up*. An aggregate target is a promise about preconditions, and adding a step to it
changes the promise. It was caught only because the clean-checkout claim in §10 was
actually executed instead of written.

## 7. Security: making a documented layer real

Milestone 7's documentation described three layers of read-only enforcement. Only two
existed. **A security claim that is not true is worse than a missing feature**, because it
stops anyone looking.

| Layer | What it is | Status |
|---|---|---|
| 1. `SqlPolicy` | A fail-closed *allowlist* of statement kinds, over the project's own parser — not a blocklist of bad words. Comments and string literals are blanked before classification (`stripCommentsAndBlankLiterals`), so `SELECT 1; /*x*/ DROP` cannot smuggle a second statement past it | Was already real. **11 / 11** destructive statements refused as `RejectedByPolicy`, with the row count asserted unchanged in the same test; `make demo-safety` prints 6 of them with the rule that refused each |
| 2. `default_transaction_read_only` | Set on the session, so even a statement that got past layer 1 cannot write | Was already real |
| 3. A database role with no write privilege | **Created in this milestone.** `db/readonly-role.sql`: `qpe_ro` with `LOGIN NOINHERIT`, `REVOKE ALL` then `GRANT CONNECT`, `USAGE`, `SELECT`, `ALTER DEFAULT PRIVILEGES` for future tables, and `REVOKE CREATE ON SCHEMA public` | **Now real and tested** |

The three layer-3 tests connect **as `qpe_ro` and call `executeInternal`**, deliberately
bypassing layers 1 and 2, so they prove the database itself refuses the write rather than
re-testing the gate above it. The third test confirms the *owning* role can still write,
so the grants are not merely broken for everyone.

`scripts/local-postgres.sh load` now runs the role script, and `env-readonly` prints the
variables for connecting as it.

### Standing security properties, re-verified

| Property | Evidence |
|---|---|
| Secrets come from the environment, never committed | `make check-secrets` 5 / 5; `.env` untracked |
| The browser holds no credential | No password assignment in any C++ or TypeScript source |
| Browser code never connects to PostgreSQL | No frontend source references `libpq`, `postgres://` or `PGPASSWORD`; `web/src/api/database.ts` is the only file calling `fetch` and every URL in it is relative |
| The WebAssembly boundary cannot reach a database | The module exports five functions, none taking a host, port or password; no `PQconnect` or `libpq-fe.h` under `wasm/` |
| Raw database exceptions are not exposed | The HTTP boundary maps them to typed errors; 22 server tests cover the mapping |
| `EXPLAIN ANALYZE` is accurately described and confirmed first | The interface requires explicit confirmation because it *executes* the query; the browser check asserts both the warning and the confirmation step |
| PostgreSQL's `Actual Rows` is handled correctly | It is **per loop**, so it is multiplied by `Actual Loops`. This is the single most common way to misread `EXPLAIN ANALYZE` |
| CI needs no credentials | 6 of 7 jobs need no database; the `database` job uses a `postgres:16` service container it creates itself |

---

## 8. Verification checklist

Organized by verification area, with the label applied per check.

| # | Check | Verdict | Evidence / why |
|---|---|---|---|
| 1 | Engine builds clean from scratch | **PASS** | 0 warnings with `-Wall -Wextra -Werror=switch`, verified from a fresh archive extraction (§10) |
| 2 | Full C++ suite passes | **PASS** | 707 / 707 with a database; 682 pass + 25 skip without one |
| 3 | No memory or UB errors | **PASS** | ASan + UBSan, 707 / 707, zero reports |
| 4 | WebAssembly module builds and works | **PASS** | 51 / 51 C ABI checks; instantiates in real Chromium |
| 5 | Cross-stage consistency | **PASS** | 618 invariants over 11 queries, all hold |
| 6 | Frontend type-checks, tests and builds | **PASS** | `tsc` clean, 126 / 126, production build succeeds, 0 uses of `any` |
| 7 | HTTP boundary behaves | **PASS** | 22 / 22 |
| 8 | End-to-end in a real browser | **PASS** | 33 / 33 against real wasm + real PostgreSQL, including `EXPLAIN ANALYZE` |
| 9 | Live PostgreSQL integration | **PASS** | 27 / 27 live tests; estimated-versus-actual comparison verified in the browser |
| 10 | Read-only enforcement is a real boundary | **PASS** | Three layers, layer 3 created and tested this milestone. Layer 1 refuses 11 / 11 destructive statements with the row count asserted unchanged; layer 3 refuses 5 / 5 writes at the server when the application gate is bypassed |
| 11 | No credentials in the repository or the browser | **PASS** | `make check-secrets` 5 / 5 |
| 12 | Benchmarks measured, with methodology and limits stated | **PASS** | 20-query corpus, per-rule attribution, reproducibility section; **no speedup claimed, because nothing is executed** |
| 13 | Documentation accurate and navigable | **PASS** | 0 broken relative links across 52 files; 3 / 3 Mermaid diagrams render; every quoted figure re-measured this milestone |
| 14 | CI pipeline defined and credential-free | **NOT CONFIGURED** (as a *running* pipeline) | The workflow is valid YAML with 7 correctly-shaped jobs, and every command in it was run by hand here. But **no run has executed on GitHub Actions**, because this repository has no remote. The jobs are unverified *as CI* until a first push |
| — | Index-aware access paths, interesting orders, a real executor | **Out of scope, by design** | §9 |

Nothing is marked **FAIL** or **BLOCKED**. One item is **NOT CONFIGURED** and the reason
is stated rather than papered over: the CI workflow's *contents* are verified, its
*execution* is not, and those are different claims.

---

## 9. Remaining limitations and unverified integrations

Honest list. Each is a design boundary, not an oversight, except where noted.

**Unverified as configured**

* **GitHub Actions has never run.** See checklist item 14. Every command in the workflow
  was run by hand in this environment; the workflow as a workflow is untested.
* **Docker Compose path is untested here.** `docker-compose.yml` exists and is the
  documented default, but no Docker daemon is available in this environment, so all
  database verification went through `scripts/local-postgres.sh`. The two paths create the
  same schema from the same SQL files, but the Compose path is unexercised.
* **One browser, one platform.** Chromium on Linux. No Firefox, Safari, Windows or macOS
  run exists.
* **No deployment has happened.** The frontend builds to static assets and the API is a
  Node process; neither has been deployed anywhere, so nothing is known about behaviour
  behind a real proxy, with TLS, or under concurrent load.

**Engine limitations, by design**

* **No access-path modelling.** No index scans, so no index-versus-scan decision and no
  cheap `LIMIT` path. On `ORDER BY age DESC LIMIT 10` PostgreSQL walks an index and stops
  after 10 rows; this engine sorts 50,000. The plans legitimately differ in shape.
* **No interesting orders.** This is the limitation the join-order DP's *validity* rests
  on: Selinger's optimal substructure holds here only because no sub-plan can be chosen
  for a sort order it provides to a parent. Adding sort-aware operators without adding
  interesting orders to the DP state would make the DP unsound, not merely imprecise.
* **No row-width term in the cost model.** Measured consequence: projection pruning
  scores as a +6% cost increase (§5.3).
* **Single-column statistics only.** No histograms, so range selectivity interpolates
  linearly (≈1.87× on a long tail); no multi-column statistics, so conjunctions assume
  independence; no most-common-value list, so skew is underestimated (≈0.19×).
* **No hash spilling, no parallelism, no cost of memory pressure.**
* **Join-order search capped at 12 relations.** Above that the written order is kept and
  the engine says so with a `Blocked` event carrying its reason. A cap is deterministic,
  which a time budget would not be.
* **SQL subset.** No subqueries, no `HAVING`, no window functions, no `UNION`, no
  `OUTER JOIN` in the optimizer's pushdown rules (only `INNER`, because pushing a
  predicate through an outer join is not semantics-preserving).
* **There is no executor.** The engine plans; PostgreSQL executes. That is why no number
  in this project is a speedup.

---

## 10. Clean-checkout instructions

**Actually executed**, not transcribed: the delivered archive was extracted into an empty
directory and these commands were run there. Steps 1 and the `make verify` aggregate were
run twice — the first run is what found §6.9 — and the results below are from the second,
after the fix. The build was clean (0 warnings) and the suite reported exactly the counts
shown.

```bash
# Prerequisites: a C++17 compiler, CMake ≥ 3.16, Node ≥ 18.
# GoogleTest is vendored under third_party/, so the C++ build needs no network.

# 1. Engine and tests — no database, no Node, no network
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build -j"$(nproc)"
./build/tests/qpe_tests            # 682 pass, 25 skip (the live-database tests)

# 2. Add a database (either path)
make pg-start && make pg-load      # local cluster, port 5433, no Docker
# or: cp .env.example .env && make db-up && make db-load
eval "$(./scripts/local-postgres.sh env)"
./build/tests/qpe_tests            # now 707 pass

# 3. WebAssembly (needs wasi-sdk; see docs/internals/webassembly.md)
./scripts/build-wasm.sh && ./scripts/sync-wasm.sh
node ts/smoke-test.mjs && make audit

# 4. The web interface
cd web && npm install && npm test && npm run build && cd ..
node server/qpe-server.mjs &       # the database API
(cd web && npx vite preview --port 4173 &)
node web/e2e/browser-check.mjs     # 33 checks in a real browser

# Or just:
make verify                        # C++ and secrets; needs only a compiler and CMake
make verify-all                    # everything except the browser run (needs wasm + database)
```

**No step requires a credential.** The local cluster uses trust authentication over a Unix
socket on a non-default port with no TCP listener at all, which is why no password appears
anywhere in the scripts.

---

## 11. Documentation

| Document | Path | For |
|---|---|---|
| Entry point | [`README.md`](../README.md) | Someone who has never seen the project: what it does, how to run it, what the numbers mean, what it cannot do |
| Architecture | [`ARCHITECTURE.md`](../ARCHITECTURE.md) | Component and pipeline diagrams, the 7 algorithms with complexity, the design-decision trade-off table, what would change at scale |
| Interview guide | [`INTERVIEW_GUIDE.md`](../INTERVIEW_GUIDE.md) | Sections A–H: 60-second and 3-minute explanations, trade-offs, algorithm Q&A, rejected alternatives, 8 measured failure cases, a 5-minute demo script, resume bullets, likely follow-ups |
| Security | [`SECURITY.md`](../SECURITY.md) | The three layers, the threat model, the refusal table |
| Audit | [`docs/audit.md`](audit.md) | The repository audit that opened this milestone |
| Benchmarks | [`docs/benchmark-results.md`](benchmark-results.md) | Generated; never hand-edited |
| Methodology | [`bench/README.md`](../bench/README.md) | What the benchmark measures and what it does not |
| Internals | [`docs/internals/`](internals/) | 8 chapters: pipeline, pushdown, pruning, join ordering, cost model, PostgreSQL, WebAssembly, web interface |
| SQL subset | [`docs/sql-subset.md`](sql-subset.md) | Exactly what the parser accepts |
| Original design | [`docs/original-design.md`](original-design.md) | The pre-implementation plan, preserved as project history |
| Milestone records | `docs/milestone-*-report.md` | What was true at each milestone, left unedited |

---

## 12. Resume bullets

These are the canonical three, reproduced from
[`INTERVIEW_GUIDE.md`](../INTERVIEW_GUIDE.md) §G so the two cannot drift. Every figure is
traceable to a command in §3.

> **Query Plan Explainer — SQL query optimizer** · C++17, WebAssembly, React/TypeScript,
> PostgreSQL
>
> * Built a SQL query optimizer from scratch in C++17 — hand-written lexer and parser,
>   binder, relational algebra, logical planner, predicate pushdown, projection pruning,
>   and cost-based join ordering via dynamic programming over relation subsets (O(3ⁿ),
>   capped at 12 relations) — with cardinality estimation and a configurable cost model
>   driving physical operator selection.
>
> * Verified correctness with 707 unit tests plus differential testing that executes
>   original and optimized plans over 2,100 generated queries per run and requires
>   identical results, and mutation testing over 39 planted bugs (37 caught, 2 documented
>   as unreachable); benchmarked the estimator against PostgreSQL on a 752,000-row
>   database, with 15 of 20 row estimates within 1.5× and the two known misses measured
>   and attributed to the uniformity and independence assumptions.
>
> * Shipped it as an interactive tool: the same C++ compiled to WebAssembly behind a
>   five-function C ABI for in-browser analysis, a React interface rendering the plan
>   graph, optimizer timeline and cost breakdown, and a read-only server boundary with
>   three independent layers — verified by tests that bypass the application's own gate
>   and confirm PostgreSQL itself refuses the write.

A shorter variant, for a one-page resume:

> * SQL query optimizer in C++17: parser, binder, relational algebra, rule-based
>   rewrites and cost-based join ordering (DP over relation subsets), with cardinality
>   estimation and physical operator selection.
> * 707 unit tests, differential testing over 2,100 generated queries per run, mutation
>   testing over 39 planted bugs; estimator benchmarked against PostgreSQL with 15 of 20
>   estimates within 1.5×.
> * Compiled to WebAssembly for in-browser analysis with a React interface, plus a
>   three-layer read-only database boundary verified against a live server.

**Figures behind these bullets, with their sources:**

| Figure | Measured value | Command |
|---|---:|---|
| C++ in the engine and CLI | 12,524 code lines (non-blank, non-comment) of 18,060 total | `find core/src cli -name '*.cpp' -o -name '*.hpp'` |
| Unit tests | 707 | `./build/tests/qpe_tests` |
| Generated queries per differential run | 2,100 | reported by the property tests in the suite |
| Result rows compared per run | 12,885 | reported by the property tests in the suite |
| Database size | 752,000 rows across 4 tables | `select sum(n_live_tup) from pg_stat_user_tables` |
| Estimates within 1.5× of PostgreSQL | 15 of 20 | `make bench-report` |
| WebAssembly module | 3.1 MiB, 5 exported functions | `./scripts/build-wasm.sh`, `node ts/smoke-test.mjs` |

## 13. Is this ready to demonstrate?

**Yes, with one caveat.** The honest assessment, in the terms an interviewer would use.

**What makes it a strong portfolio project**

* **It is about a hard subject and it goes deep enough to be interesting.** DP join
  ordering over subset bitmasks, selectivity estimation, a startup-versus-total cost model
  with blocking and pipelined operators — these are database-internals topics, not a CRUD
  app with a nice frontend.
* **The claims are falsifiable and the numbers are measured.** Every figure in the README
  names the command that produced it. The project states where its own model is wrong
  (§5.3, §9) with numbers attached. That is unusual and it is the thing most likely to
  impress: candidates who can say precisely how their own work fails are rare.
* **It demonstrates engineering judgment, not just coding.** `Result<T>` instead of
  exceptions because wasi-sdk's libc++abi has none. A `Measurement` type with no
  arithmetic operators, so that dividing our cost by PostgreSQL's is not merely
  discouraged but *unwritable*. `std::optional` throughout the statistics so that "absent"
  can never be read as "zero". A relation cap instead of a time budget, because
  determinism matters more than squeezing one more relation.
* **The testing is the standout.** Differential testing against a real database,
  mutation testing, and cross-stage invariant auditing is a testing strategy, not a test
  suite. The best story in the project is a *testing* story: the WASI stub list was
  hardcoded, so the smoke test supplied its own import table and therefore could not
  detect that the wrapper's table was missing two imports — the module would not
  instantiate in a browser at all while 51 checks reported green. **A test that supplies
  the thing under test cannot find a bug in it.** That one sentence is worth more in an
  interview than any feature.

**The caveat, and it is real**

The engine does not execute queries, so **nothing in this project is a measured speedup**,
and an interviewer skimming for "made it 3× faster" will not find it. This has to be said
first, in the candidate's own words, before anyone asks — "I built a planner, not an
executor; the cost numbers are one model's opinion and I can show you exactly where that
opinion is wrong." Said first, it reads as rigour. Discovered by the interviewer after a
confident performance claim, it reads as not understanding one's own work.

**Where it would be pressed, and whether it holds**

| Likely probe | Holds? |
|---|---|
| "Your optimizer is simpler than a real one — what's missing?" | Yes. §9 is that answer, ordered by importance, with the interesting-orders point showing *why* the DP is sound as built |
| "How do you know the optimizer doesn't change results?" | Yes. Differential testing executes both plans and compares rows |
| "How do you know your tests are any good?" | Yes. Mutation testing, plus the WASI story above |
| "Why is cardinality estimation hard?" | Yes, with ≈0.19× and ≈1.87× measured and each traced to a specific formula |
| "This number moved when I re-ran it." | Yes. §5.4 says which digits are stable and why |
| "Walk me through a query." | Yes. §F of the interview guide is a 5-minute script over ten real samples |

**Honest gaps in readiness, not in the code:** CI has never run (checklist 14), nothing is
deployed, and only one browser on one platform has been exercised. For an internship
interview none of those is disqualifying, but claiming "full CI/CD" would be false.

**Verdict: ready to demonstrate.** The engineering is well past internship level and the
verification is past most professional projects. The one thing that would move it further
is a deployed URL an interviewer can click, and the one thing that would sink it is
overselling the cost numbers as performance.
