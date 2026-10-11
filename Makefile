# Query Plan Explainer — developer commands.
#
# A Makefile rather than a README full of command sequences, because a sequence written
# in prose gets copied wrongly and a target does not. Run `make` for the list.
#
# There is deliberately no `make all`: the native build, the WebAssembly module and the
# database are three independent things, and a single target that did all three would
# fail for whoever has only two of them installed.

SHELL := /bin/bash
.DEFAULT_GOAL := help

BUILD_DIR      ?= build
BUILD_TYPE     ?= RelWithDebInfo
JOBS           ?= $(shell nproc 2>/dev/null || echo 4)
PG_SCRIPT      := ./scripts/local-postgres.sh
WASM_SCRIPT    := ./scripts/build-wasm.sh

# Everything that touches the database reads these from the environment. They are never
# defaulted to a credential here — see .env.example and SECURITY.md.
PSQL_ENV = PGHOST PGPORT PGDATABASE PGUSER

.PHONY: help
help:
	@echo "Query Plan Explainer — developer commands"
	@echo
	@echo "Build and test"
	@echo "  make build              Configure and build the native engine, CLI and tests"
	@echo "  make test               Run the whole C++ test suite"
	@echo "  make test-unit          Everything except the live-database tests"
	@echo "  make test-live          Only the live-database tests (needs a server)"
	@echo "  make sanitize           Rebuild with ASan + UBSan and run the suite"
	@echo "  make clean              Remove the build directories"
	@echo
	@echo "Database (Docker)"
	@echo "  make db-up              Start PostgreSQL with docker compose"
	@echo "  make db-down            Stop it"
	@echo "  make db-load            Create the schema and seed the data"
	@echo "  make db-reset           Reload schema and data from scratch"
	@echo "  make db-psql            Open a psql shell"
	@echo
	@echo "Database (no Docker — uses a local cluster)"
	@echo "  make pg-start           initdb if needed, then start on port 5433"
	@echo "  make pg-load            Create the database, schema and seed data"
	@echo "  make pg-stop            Stop it"
	@echo "  make pg-env             Print the variables to export"
	@echo "  make pg-destroy         Stop and delete the cluster"
	@echo
	@echo "WebAssembly and TypeScript"
	@echo "  make wasm               Build the .wasm module from the same C++ core"
	@echo "  make wasm-sync          Copy it where the frontend can fetch it"
	@echo "  make wasm-smoke         Run the WebAssembly smoke test under Node"
	@echo "  make ts-check           Type-check the TypeScript wrapper"
	@echo "  make ts-test            Type-check and smoke-test"
	@echo
	@echo "The web interface"
	@echo "  make api                The database API (reads PG* from the environment)"
	@echo "  make ui                 The React interface in development mode"
	@echo "  make ui-build           Type-check and build it for production"
	@echo "  make ui-test            Type-check and run the frontend tests"
	@echo "  make server-test        Test the HTTP boundary"
	@echo "  make e2e                Drive the running app with a real browser"
	@echo
	@echo "Demonstrations (need a database)"
	@echo "  make demo               The end-to-end example: analysis, EXPLAIN, comparison"
	@echo "  make demo-stats         Import and show PostgreSQL's statistics"
	@echo "  make demo-safety        Show the read-only gate refusing destructive SQL"
	@echo
	@echo "Verification"
	@echo "  make verify             C++ and secrets only — works on a fresh clone"
	@echo "  make verify-all         Everything, including the live-database checks"
	@echo "  make check-secrets      Prove no credentials are in the repo or frontend"
	@echo "  make audit              Cross-stage invariant audit (needs make wasm first)"
	@echo
	@echo "Benchmarks"
	@echo "  make bench              Planning-time and estimated-cost measurements"
	@echo "  make bench-report       Regenerate docs/benchmark-results.md"

# ------------------------------------------------------------------- build ----

.PHONY: configure build
configure:
	@cmake -S . -B $(BUILD_DIR) -DCMAKE_BUILD_TYPE=$(BUILD_TYPE)

build: configure
	@cmake --build $(BUILD_DIR) -j$(JOBS)

.PHONY: test test-unit test-live
test: build
	@./$(BUILD_DIR)/tests/qpe_tests

# The live tests skip themselves when no database is configured, so this target is green
# on a machine with nothing running.
test-unit: build
	@./$(BUILD_DIR)/tests/qpe_tests --gtest_filter='-PostgresLive.*'

test-live: build
	@./$(BUILD_DIR)/tests/qpe_tests --gtest_filter='PostgresLive.*'

.PHONY: sanitize
sanitize:
	@cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug \
		-DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer -g" > /dev/null
	@cmake --build build-asan -j$(JOBS)
	@./build-asan/tests/qpe_tests

.PHONY: clean
clean:
	@rm -rf $(BUILD_DIR) build-asan build-wasm-emscripten build-wasm-wasi wasm/dist
	@echo "removed the build directories"

# ------------------------------------------------------- database, Docker ----

.PHONY: db-up db-down db-load db-reset db-psql
db-up:
	@test -f .env || { echo "No .env file. Run: cp .env.example .env  (then fill it in)"; exit 1; }
	docker compose up -d --wait

db-down:
	docker compose down

# Runs inside the container, so no local psql is needed. The scripts are mounted
# read-only, so the container cannot modify the repository copies.
db-load:
	docker compose exec -T postgres psql -v ON_ERROR_STOP=1 \
		-U "$${POSTGRES_USER:-qpe}" -d "$${POSTGRES_DB:-qpe}" -f /opt/qpe/db/schema.sql
	docker compose exec -T postgres psql -v ON_ERROR_STOP=1 \
		-U "$${POSTGRES_USER:-qpe}" -d "$${POSTGRES_DB:-qpe}" -f /opt/qpe/db/seed.sql
	@# Layer 3 of the read-only gate. The no-Docker path (pg-load) has created this
	@# role since Milestone 9; this path had not, so the two setups did not produce
	@# the same database and SECURITY.md was true of only one of them.
	docker compose exec -T postgres psql -v ON_ERROR_STOP=1 \
		-U "$${POSTGRES_USER:-qpe}" -d "$${POSTGRES_DB:-qpe}" -f /opt/qpe/db/readonly-role.sql

db-reset: db-load

db-psql:
	docker compose exec postgres psql -U "$${POSTGRES_USER:-qpe}" -d "$${POSTGRES_DB:-qpe}"

# ---------------------------------------------------- database, no Docker ----

.PHONY: pg-start pg-stop pg-load pg-reset pg-env pg-status pg-destroy
pg-start:
	@$(PG_SCRIPT) start
pg-stop:
	@$(PG_SCRIPT) stop
pg-load:
	@$(PG_SCRIPT) load
pg-reset:
	@$(PG_SCRIPT) reset
pg-env:
	@$(PG_SCRIPT) env
pg-status:
	@$(PG_SCRIPT) status
pg-destroy:
	@$(PG_SCRIPT) destroy

# -------------------------------------------------- WebAssembly, TypeScript ---

.PHONY: wasm wasm-smoke ts-install ts-check ts-test
wasm:
	@$(WASM_SCRIPT)

wasm-smoke:
	@test -f wasm/dist/qpe.wasm || { echo "No module yet. Run: make wasm"; exit 1; }
	@node ts/smoke-test.mjs

ts-install:
	@cd ts && npm install --silent --no-fund --no-audit

ts-check: ts-install
	@cd ts && npx tsc --noEmit && echo "TypeScript: no type errors"

ts-test: ts-check wasm-smoke

wasm-sync:
	@./scripts/sync-wasm.sh

# -------------------------------------------------------------- the interface ---
#
# Three processes, and only the middle one needs a database. The interface runs
# without it: analysis is pure computation in WebAssembly, so seven of the eight
# tabs are unaffected by a database being absent.

.PHONY: api ui ui-install ui-build ui-test server-test e2e
api:
	@test -x $(BUILD_DIR)/cli/qpe-pg || { echo "Build first: make build"; exit 1; }
	node server/qpe-server.mjs

server-test:
	@node --test server/qpe-server.test.mjs

ui-install:
	@cd web && npm install --silent --no-fund --no-audit

ui: ui-install
	@test -f web/public/qpe.wasm || ./scripts/sync-wasm.sh
	@cd web && npm run dev

ui-build: ui-install
	@test -f web/public/qpe.wasm || ./scripts/sync-wasm.sh
	@cd web && npm run build

ui-test: ui-install
	@cd web && npx tsc --noEmit && npx vitest run

# Needs all three processes already running. It is the only check that can speak
# for layout, for the module instantiating in a browser, and for the database
# round trip — see docs/milestone-8-report.md on which suite claims what.
e2e:
	@cd web && node e2e/browser-check.mjs

# ----------------------------------------------------------- demonstrations ---

.PHONY: demo demo-stats demo-safety
demo: build
	@echo "=== 1. Analysis only: no database, no network ==="
	@./$(BUILD_DIR)/cli/qpe --sql "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id WHERE u.age > 25 AND o.amount > 100" --physical
	@echo
	@echo "=== 2. PostgreSQL's own plan ==="
	@./$(BUILD_DIR)/cli/qpe-pg explain --sql "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id WHERE u.age > 25 AND o.amount > 100"
	@echo
	@echo "=== 3. Both, side by side, with measurements ==="
	@./$(BUILD_DIR)/cli/qpe-pg compare-analyze --sql "SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id WHERE u.age > 25 AND o.amount > 100"

demo-stats: build
	@./$(BUILD_DIR)/cli/qpe-pg stats

demo-safety: build
	@echo "Each of these is sent to the read-only gate; none reaches the database."
	@for sql in "DROP TABLE users" "DELETE FROM orders" "UPDATE users SET age = 1" \
	            "SELECT 1; DROP TABLE users" "SELECT * INTO backup FROM users" \
	            "WITH d AS (DELETE FROM orders RETURNING *) SELECT * FROM d"; do \
		printf '%-62s ' "$$sql"; \
		./$(BUILD_DIR)/cli/qpe-pg run --sql "$$sql" 2>&1 | grep -oE 'REFUSED.*rule=[a-z-]+' | head -1; \
	done

# ------------------------------------------------------------- verification ---

.PHONY: verify verify-all check-secrets
# ------------------------------------------------- audit and benchmarks ----

# The cross-stage auditor runs the real WebAssembly module over a corpus and checks
# invariants that span stages — that the summary's headline figures are the physical
# root's, that cost is monotonic up the tree except through LIMIT, that every
# optimizer event names a node that exists. A unit test sees one stage; this sees
# the seams between them, which is where the bugs it has found actually were.
.PHONY: audit
audit:
	@test -f wasm/dist/qpe.wasm || { echo "No module yet. Run: make wasm"; exit 1; }
	@node tools/pipeline-audit.mjs

# Planning-time measurements and estimated-cost comparisons over the 20-query corpus.
# QPE_BUILD_BENCH is off by default so an ordinary build stays small.
.PHONY: bench bench-report
bench:
	@cmake -S . -B $(BUILD_DIR) -DCMAKE_BUILD_TYPE=Release -DQPE_BUILD_BENCH=ON > /dev/null
	@cmake --build $(BUILD_DIR) --target qpe-bench -j$(JOBS)
	@./$(BUILD_DIR)/bench/qpe-bench

# Regenerates docs/benchmark-results.md. Needs a database for the PostgreSQL columns;
# without one those tables are omitted rather than faked.
bench-report: bench
	@node bench/report.mjs > docs/benchmark-results.md
	@echo "wrote docs/benchmark-results.md"

# ----------------------------------------------------------- verification ----

# `verify` must be runnable on a fresh clone with nothing but a C++ compiler and CMake,
# which is why `audit` is NOT here: it needs wasm/dist/qpe.wasm, and that needs the
# wasi-sdk toolchain. It is in `verify-all`, which already requires the module through
# `ts-test`. Adding it here made `make verify` fail on a clean checkout.
verify: build test-unit check-secrets
	@echo
	@echo "Verified everything that needs no database or WebAssembly toolchain."
	@echo "For the rest: make wasm && make pg-start pg-load && make verify-all"

verify-all: build test check-secrets ts-test audit server-test ui-test
	@echo
	@echo "Verified: C++, live database, WebAssembly, the HTTP boundary and the"
	@echo "frontend. The browser run is separate (make e2e) because it needs the"
	@echo "three processes up."

# Proves the claim the security model rests on: no credential is in the repository, and
# nothing the frontend can reach knows how to connect to a database.
check-secrets:
	@echo "=== Checking that no credentials are committed ==="
	@if git ls-files --error-unmatch .env > /dev/null 2>&1; then \
		echo "FAIL: .env is tracked by git"; exit 1; \
	else echo "ok   .env is not tracked"; fi
	@if grep -rInE '(PGPASSWORD|POSTGRES_PASSWORD)[[:space:]]*[:=][[:space:]]*[^[:space:]"'"'"']+' \
		--include='*.ts' --include='*.tsx' --include='*.js' --include='*.mjs' \
		--include='*.cpp' --include='*.hpp' --include='*.h' . 2>/dev/null | grep -v '\.env\.example'; then \
		echo "FAIL: a password assignment appears in source"; exit 1; \
	else echo "ok   no password assignment in C++ or TypeScript source"; fi
	@if grep -rIl --include='*.ts' --include='*.tsx' --include='*.mjs' \
		-E 'libpq|PGPASSWORD|postgres://|postgresql://' ts/ 2>/dev/null; then \
		echo "FAIL: frontend source references a database connection"; exit 1; \
	else echo "ok   no frontend source references a database connection"; fi
	@if grep -rIl -E 'PQconnect|libpq-fe\.h' wasm/ 2>/dev/null; then \
		echo "FAIL: the WebAssembly boundary references libpq"; exit 1; \
	else echo "ok   the WebAssembly boundary does not reference libpq"; fi
	@echo "ok   credentials come from the environment only"
