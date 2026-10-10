# Interview guide

Everything here is checked against the code. Where an algorithm is partial, it says so;
where a number appears, there is a command that produces it. Nothing below is a
rehearsed line that the repository would contradict.

---

## A. Explaining the project

### 60 seconds

> I built a SQL query optimizer from scratch in C++ — lexer, parser, binder, relational
> algebra, logical planner, three rewrite rules, a join-order optimizer, cardinality
> estimation and a cost model — and then put an interface on it that shows what the
> optimizer did and *why*.
>
> The part I find most interesting is that it's instrumented to explain itself. Every
> rewrite reports the rule that made it, which operators it touched and why the
> transformation was legal. Every cost estimate carries the formula it came from and
> whether any input was a default rather than a real statistic.
>
> The engine compiles to WebAssembly, so the analysis runs entirely in the browser with
> no server round trip, and separately it talks to a real PostgreSQL to put its plans
> beside PostgreSQL's — which is where the simplifications become visible instead of
> something I'd have to claim. On a skewed column my estimate comes in at 0.19× the
> actual row count, and the interface shows that rather than hiding it.

### Three minutes

**The problem.** Every database turns SQL into an execution plan, and the plan — not the
SQL — decides whether a query takes 2 ms or 20 seconds. `EXPLAIN` shows you the result
of that process and almost nothing about the process: which rewrites fired, what was
considered and rejected, what the planner believed about your data and why it was wrong.

**The architecture.** The engine is one C++ source tree compiled two ways. Natively it
becomes a CLI and links libpq to talk to PostgreSQL; cross-compiled it becomes a
WebAssembly module behind a five-function C ABI that takes JSON in and returns JSON out.
There's no second implementation and no `#ifdef` in the engine — the same parser runs in
both places.

**The pipeline.** SQL goes through a hand-written lexer and a parser that's recursive
descent for statements and Pratt for expressions. A binder resolves names against a
catalog. That produces a logical plan, which three rules rewrite: predicate pushdown,
projection pruning, and join ordering. The first two are heuristics — always-good moves —
and the third is cost-based, a dynamic program over relation subsets ranked by a cost
model built on imported statistics. Then a physical planner picks operators: hash join
or nested loop, costed and chosen, with the loser kept so the interface can show what it
beat.

**What makes it honest.** Three things I'd point at. First, a differential test that
*executes* the original and optimized plans over 2,100 random queries per run through a
reference evaluator and demands identical results — so "the rewrites preserve semantics"
is tested rather than argued. Second, mutation testing: 39 deliberately planted bugs, 37
caught, and I report the 2 survivors as provably unreachable rather than rounding up.
Third, the comparison type: our cost units and PostgreSQL's are different scales, so
`Measurement` has no arithmetic operators and `ourCost / postgresCost` literally doesn't
compile. The benchmark reports what the optimizer *believes* and what PostgreSQL
*measured*, separately.

**What it isn't.** It plans queries; it doesn't execute them. There's no speedup claimed
anywhere, because nothing here runs a query.

---

## B. Architecture and trade-offs

### Why C++ for the engine

The domain is pointer-heavy tree manipulation where ownership matters. A plan node owns
its children, and `unique_ptr` expresses that exactly — a plan is a tree, never a DAG, so
unique ownership is correct and `shared_ptr` would pay reference counting for a guarantee
I don't need. There is no `delete` in the codebase.

The performance-sensitive part is a DP over 2ⁿ subsets with 3ⁿ split combinations, which
is the kind of work C++ is for. And it's the language real database engines are written
in, so the idioms transfer.

### Why React and TypeScript for the interface

The UI is a pure function of one analysis result, which is what React is for. TypeScript
with `strict` and `noUncheckedIndexedAccess` matters more than usual here: a plan tree is
full of optional fields, and `noUncheckedIndexedAccess` makes `node.children[0]` have
type `T | undefined`, which forces handling the leaf case that would otherwise crash.

The contract is a discriminated union on `success`, so after `if (!result.success)` the
compiler knows the rest is present and a component can't read `result.physicalPlan` on a
failed parse.

### Why WebAssembly

Without it every keystroke-to-plan round trip goes through a server. The engine is pure
computation with no I/O, which makes it an unusually good fit — nothing to virtualize, no
filesystem, no sockets.

It also produced the cleanest security property in the project: **the module has no
function that accepts a host, a port or a credential**, so a browser cannot reach a
database here. That's structural, not a policy.

### How the engine and frontend communicate

JSON over a C ABI — five functions, no state between calls. I chose that over Embind for
three reasons:

1. **Lifetime.** An Embind handle is JavaScript holding a pointer into C++ memory it must
   remember to `.delete()`. Forget one and it leaks; use one after the owning plan is
   freed and the module traps. A JSON string is copied out and the C++ side owns nothing.
2. **Coupling.** An exposed class makes every private field name part of the frontend's
   API. With JSON, the serializers are the only contract.
3. **Testability.** A plain C ABI compiles natively, so the boundary is covered by the
   ordinary C++ test suite instead of only in a browser.

The cost is one coarse call: a caller wanting only the AST still pays for the physical
plan. Options trim the large parts, and planning is under a millisecond.

### Why a simplified optimizer rather than a database

Because the goal is to make optimization *understandable*, and a production planner is
understandable to about a hundred people. The cost model is maybe 400 lines with every
constant named in one config struct — you can read it, change a constant, and watch the
plan change. PostgreSQL's planner is 40,000 lines and the interesting ideas are buried in
the engineering.

The trade-off is real and §E is about it: a simplified model makes worse predictions, and
I'd rather measure that than hide it.

### Why both a rule-based optimizer and cost-based join ordering

They answer different questions.

**Rules are for transformations that are always good.** Pushing a filter below a join
never makes the plan worse — you evaluate the predicate on fewer rows and the join does
less work. There's nothing to decide, so spending a cost estimate on it would be waste.

**Cost is for choices where the answer depends on the data.** Join order is the canonical
one: whether to join A with B first or B with C depends entirely on how many rows each
produces, which depends on the statistics. There's no rule that gets this right.

So the rules run first and the cost-based rule runs last, on the simplified tree. In the
code that's Architecture Decision 12, and the benchmark confirms the split matters: on
two relations pushdown does the work (−24.9%), on three and four it's join ordering
(−37.1%, where pushdown alone does nothing).

### Why estimated cost and execution time are different

A cost is a planner's *prediction*, in units it made up, used only to rank plans against
each other. An execution time is a *measurement* of what happened.

Our cost units and PostgreSQL's are both made up, and differently — so comparing them is
like comparing two people's ratings out of ten when one of them was rating loudness and
the other brightness. The project enforces this: `Measurement` carries a `Source` and a
`Unit` and has no arithmetic operators, so you cannot write the ratio. Row counts *are*
compared, because both systems count rows the same way.

---

## C. Algorithm questions

### Recursive descent and operator precedence

*Why both techniques?* Statement grammar is a fixed sequence of clauses — one function
per production, reads like the EBNF. Expression grammar has seven precedence levels,
which in pure recursive descent becomes seven near-identical chained functions. Pratt
parsing replaces the cascade with one `parseExpression(minBindingPower)` loop and a
binding-power table.

*How does associativity work?* It falls out of the binding powers. A left-associative
operator uses `(bp, bp+1)`: the right operand must bind *strictly* tighter to be
absorbed, so in `a - b - c` the second `-` can't be absorbed into the right operand and
it groups as `(a-b)-c`. Right-associative would be `(bp+1, bp)`.

*What about deeply nested input?* The expression grammar recurses, and it was unbounded —
50,000 nested parentheses segfaulted the parser. There's now a depth limit of 256 with an
RAII guard, so it's a parse error with a position and a hint. That matters most in the
browser, where a stack overflow is a trap that kills the module.

### AST versus relational algebra

*Why both?* They answer different questions. The AST is **syntax**: `SELECT a FROM t
WHERE p` in the order it was written, with source locations so errors can point at a
token. Relational algebra is **semantics**: a composition of operators with
algebraic laws, where σ(π(R)) and π(σ(R)) are the same result and you can prove it.

You can't do optimization on an AST, because an AST has no laws. You can't report an
error on algebra, because algebra has no source positions. So the binder sits between
them: it resolves names, which is the step that turns syntax into something with meaning.

### Predicate pushdown correctness

*Why is it safe?* Each node carries a `RelationSet` — a 64-bit mask of which relations it
covers. A conjunct may move to a node whose relation set is a superset of the conjunct's.
The argument: if the node already produces every relation the predicate mentions, the
predicate is evaluable there, and a filter commutes with a projection or a join that
doesn't touch its columns.

*Why only INNER joins?* Because for INNER, σ_p(R ⋈_θ S) ≡ R ⋈_{θ∧p} S — a filter above
is interchangeable with a join condition. For a LEFT JOIN it's false: a filter above that
rejects a NULL-extended row removes a row the join was obliged to produce, whereas a join
condition prevents the extension and the row comes back NULL-extended anyway. Different
results. The rule refuses outer joins by construction, not by check.

*What can block it?* A predicate on an aggregate's own output — a `HAVING`-style one —
can't move below the aggregate, because the aggregate's output doesn't exist below it.
The optimizer reports that as `Blocked` with the reason rather than silently not moving.

### Projection pruning and required-column analysis

*What is required?* For each node, the union over every ancestor of the columns it needs:
the projection list, every predicate, every join condition, every grouping key, every
sort key. One top-down pass carrying a set.

*Why is it safe?* Under SQL's bag semantics a projection changes tuple width, not
cardinality. Dropping a column no ancestor reads cannot change the row count or any
output value.

*Does it help?* Yes — and **my cost model can't see that it does**. It charges
`rows × projectionCostPerRow` for the projection it inserts and has no row-width term, so
the benefit (narrower rows, smaller hash table) is invisible while the cost is visible.
Measured at about +6% in every query where pruning is the only rule that fires. No wrong
decision follows, because pruning is a rule rather than a cost-based choice — but the
figure misreports a real benefit, and the fix is to carry `averageWidth` through the
cardinality estimate.

### Join graphs

*What is it?* Relations are vertices, equi-join conditions are edges. A maximal region of
INNER joins becomes one graph, which is the unit the DP reorders.

*Why per table reference rather than per table?* Self-joins. `FROM users a JOIN users b`
is two vertices, not one, because `RelationId` is assigned per reference.

*What about a disconnected graph?* A missing join predicate means a cross product. The
enumerator can produce one but counts them (`crossProducts`) and prefers any plan without
one, so a cross product is a last resort rather than an accident.

### Dynamic programming for join order

*The algorithm.* For every subset S of relations in increasing size order, for every
split of S into two non-empty parts, build the join of the best plan for each part and
keep the cheapest plan for S.

*Why is DP valid here?* Optimal substructure — Selinger's argument: the cheapest plan for
a set is built from the cheapest plans for its parts. **That holds because my cost model
has no interesting orders.** With them it wouldn't: a more expensive sub-plan that
happens to produce sorted output could enable a cheaper merge join above. The standard
fix is to keep one best plan *per interesting order* per subset rather than one per
subset. I'd say this before being asked, because it's the first thing someone who knows
the area will probe.

*Bushy or left-deep?* Bushy. The split is any division of the subset, so `(A⋈B)⋈(C⋈D)` is
reachable. Left-deep only would be cheaper to search and would miss plans that are
genuinely better when two small intermediate results can be built independently.

*Complexity?* O(3ⁿ) split combinations over O(2ⁿ) subsets. Capped at 12 relations, above
which the written order is kept and the optimizer reports `Blocked` with the reason.
Measured: ≈37 ms at 12 relations (261,625 splits examined), ≈7 ms at 13 because the cap fires.

### Cardinality estimation

*The formulas.* Equality: `(1 − nullFrac) / NDV`. Range: linear interpolation over
min/max. AND: the product. OR: `p + q − pq`. Join: `|R| × |S| / max(NDV_R, NDV_S)`, the
containment assumption.

*The assumptions, named.* Uniformity (every value equally likely) and independence (no
correlation between columns). Both are false about real data and both are what everyone
uses, because the alternative needs multi-column statistics that are expensive to collect
and maintain.

*How wrong is it?* Measured against PostgreSQL on 20 queries: 15 within 1.5×. The two
misses are exactly the two assumptions — about 0.19× on a deliberately skewed column,
about 1.87× on a long-tailed one. I seeded the data to make them visible rather than
hoping nobody looked. (Both ratios are our deterministic estimate over PostgreSQL's,
and PostgreSQL's side comes from a random `ANALYZE` sample, so the second digit moves a
little between database loads — `docs/benchmark-results.md` says so under *Which of
these numbers are reproducible*.)

*Absent versus zero.* Every statistic is `std::optional`. A never-ANALYZEd table reports
`reltuples = -1` and is *unknown*, not empty — read naively it would collapse every join
estimate through it to the one-row floor. Likewise `n_distinct = 0` means unknown, not
"no distinct values".

### Nested loop versus hash join

*Nested loop* scans the inner input once per outer row: `outerRows × innerTotal`. Cheap
to start — no build phase — and quadratic-ish when the outer side is large. It's the
right choice when the outer side is tiny or the inner side has an index (which I don't
model).

*Hash join* builds a hash table on one input, probes with the other. Linear in both
inputs, but the build is **blocking**: nothing comes out until the build side is fully
consumed. So it has a high startup cost and a low per-row cost.

*Which side to build on?* The smaller one, because the hash table has to fit in memory
and the build is the expensive half. The planner chooses by input size and records the
decision; a test exercises both orientations, because an earlier version had the small
relation on the left in every test and the orientation logic was never exercised —
mutation testing caught that.

*What I don't model.* Merge joins (no interesting orders), index nested loops (no index
model), and hash spilling — a hash build is assumed to fit, and a real one that spills
costs far more.

### Plan serialization and visualization

*Why is serialization a separate layer?* No AST or plan node has a `toJson()` method, and
no engine header includes a JSON header. Changing the wire format touches one directory,
and the engine doesn't know the format exists. That's also what makes "the frontend never
sees C++ internals" structural.

*How does the UI know two nodes correspond?* Node identifiers, which the engine keeps
stable across a rewrite. So "this filter moved below the join" is something the two plans
*say* — not an inference from two nodes being drawn near each other. Where that matching
is incomplete, in the split-predicate case, the interface says so on screen.

### PostgreSQL EXPLAIN and EXPLAIN ANALYZE

*The difference.* `EXPLAIN` shows the plan and the planner's estimates — it doesn't run
the query. `EXPLAIN ANALYZE` **runs it** and reports actual row counts and times
alongside the estimates.

*The trap I hit.* `Actual Rows` is **per loop**. A nested-loop inner side that ran 50,000
times returning one row each reports 1, not 50,000. Reading it directly would have made
our estimate look 50,000× too high on exactly the plans where it matters. The multiplication
happens in C++ so the frontend can't get it wrong.

*What this means for safety.* `EXPLAIN ANALYZE` executes, so it needs an explicit
acknowledgement in the API request and the interface warns before sending it. It's an
intent check, not the security control — the read-only gate is what makes it safe.

---

## D. Design decisions and rejected alternatives

| Decision | Rejected | Why, and the cost |
|---|---|---|
| `Result<T>`, no exceptions | Exceptions | Taken in Milestone 2 for a reason that materialised in Milestone 7: wasi-sdk's `libc++abi` has no exception support, so one `try` in `core/` breaks the WebAssembly build. **Cost:** every call site handles its error explicitly |
| Tagged unions + `-Werror=switch` | `std::variant`, virtual dispatch | The optimizer does structural pattern matching — "is this a comparison with a column on one side?" — which a `switch` expresses better than a visitor. The type is recursive, so a variant needs `unique_ptr` anyway: ceremony without payoff. `-Werror=switch` recovers exhaustiveness |
| C ABI | Embind | See §B. **Cost:** JSON serialization on every call |
| The HTTP boundary shells out to `qpe-pg` | Reimplement the gate in Node | There must be exactly one read-only gate; two could disagree, and the disagreement would be found in production. **Cost:** a process per request |
| Statistics are external data | Compute them from the tables | A planner that scanned tables to plan wouldn't be a planner. **Cost:** stale statistics give bad plans, which is true of every database |
| Two CLI binaries | One with a `--connect` flag | The trust boundary is visible in the build: `qpe` doesn't link libpq, so there's nothing to review on that side |
| Bushy join trees | Left-deep only | Left-deep is a cheaper search and misses genuinely better plans. **Cost:** 3ⁿ instead of 2ⁿ·n, hence the cap |
| A relation cap of 12 | A time budget | A cap is deterministic: the same query always produces the same plan. A time budget would make plans depend on machine load |

---

## E. Where it fails, and what would fix it

I'd rather raise these than be caught by them, and each has a number attached.

**1. Skewed data.** Equality selectivity is `1/NDV`, the *average* bucket. On a column
where one value dominates, the estimate is far too low: measured at **0.19×** the actual
count. *Fix:* a most-common-value list, which is exactly what PostgreSQL has and why its
estimate on the same query is near-exact.

**2. Correlated columns.** `city = 'Paris' AND country = 'France'` multiplies two
selectivities as though independent, badly underestimating. *Fix:* multi-column
statistics — expensive to collect, which is why databases make them opt-in.

**3. Long-tailed distributions.** Range selectivity interpolates linearly over min/max,
so a long right tail overestimates: measured **~1.87×**. *Fix:* histograms, which follow
the shape.

**4. No access-path modelling.** No index scans, so no index-vs-scan decision and no
cheap `LIMIT` path. On `ORDER BY age DESC LIMIT 10` PostgreSQL walks an index and stops
after 10 rows; I sort 50,000. The *plans* legitimately differ in shape, and the
comparison shows that rather than pretending the models disagree about cost.

**5. The cost model can't see pruning's benefit.** Measured at **+6%** — described in §C.
The one place the model scores a good rewrite as harmful. *Fix:* row width.

**6. No interesting orders.** One plan per relation subset, so a join order that would
enable a merge join is never chosen. It's also the assumption the DP's correctness rests
on, so fixing it means keeping one plan per order per subset.

**7. Hash joins are assumed to fit in memory.** A build that spills to disk costs far
more than the model charges.

**8. The engine doesn't execute queries.** So there's no result-level check against
PostgreSQL. Mitigated by a reference evaluator used for differential testing, but that's
a test harness, not an executor.

---

## F. Demonstration script — five minutes

**Setup** (before they're watching): the database loaded, `node server/qpe-server.mjs`
running, `cd web && npm run dev`, browser on `http://127.0.0.1:5173`.

**0:00 — one table.** Load sample 1, `SELECT name, email FROM users`. Analyze.
*"Two nodes. The engine ran in the browser — no server, nothing executed. Every number
is an estimate and the interface says so."*

**0:45 — add a predicate.** Sample 2. Open **Cost analysis**.
*"Selectivity from the column's distinct count. The confidence marker says this came
from real statistics rather than a default — the numbers look identical and mean very
different things."*

**1:30 — the main event.** Sample 3, the pushdown join. Analyze, then **Optimized plan**.
*"Both filters were written above the join. Now they're below it, each on the table it
constrains — and these are the same nodes, matched by the identifier the engine assigns,
not by where they're drawn."*

Then **Optimization**: *"Four events. This is the engine's own explanation of why the
move was legal — it names the relations the predicate uses and the equivalence it relied
on."* Click **Highlight nodes**.

**2:45 — the physical plan.** Click the hash join.
*"The planner generated a hash join and a nested loop, costed both, kept this one. Here's
what it beat and by how much. The build is on the left because it's the smaller input,
and the cost breakdown shows the arithmetic for every component."*

**3:30 — four relations.** Sample 5. Analyze, then **Optimization**.
*"Four relations: 10 subsets, 25 splits, 10 candidate join trees. The benchmark attributes
a 32% estimated-cost reduction here to join ordering specifically — pushdown alone does
nothing on this query."*

**4:15 — the honest bit.** Sample 9, the skew query. Analyze, then **PostgreSQL** →
**Compare with actual rows** → confirm.
*"PostgreSQL executed it. My estimate is 0.19× the real count — that's the uniformity
assumption meeting a deliberately skewed column. PostgreSQL has the value in its
most-common-value list and gets it nearly exactly. And notice the two cost columns are
never combined: different models, different units, so there's no ratio between them
anywhere in the system."*

**4:45 — close.** *"It plans queries; it doesn't execute them. Every actual row count
you've seen came from PostgreSQL, and nothing here claims a speedup."*

**If something breaks:** the PostgreSQL tab degrades to an explanation and a retry, and
the other seven tabs keep working — worth showing deliberately if the database is down.

---

## G. Resume bullets

Three, with no invented metric. Every number is produced by a command in this repository.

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

**Shorter, if space is tight:**

> * SQL query optimizer in C++17: parser, binder, relational algebra, rule-based
>   rewrites and cost-based join ordering (DP over relation subsets), with cardinality
>   estimation and physical operator selection.
> * 707 unit tests, differential testing over 2,100 generated queries per run, mutation
>   testing over 39 planted bugs; estimator benchmarked against PostgreSQL with 15 of 20
>   estimates within 1.5×.
> * Compiled to WebAssembly for in-browser analysis with a React interface, plus a
>   three-layer read-only database boundary verified against a live server.

---

## H. Follow-ups to expect

**"How do you know the optimizer doesn't change results?"**
A reference evaluator in the test harness executes both plans over 2,100 generated
queries per run and compares results. Plus a plan validator on every rewrite, with a
documented fallback to the original plan if a rule ever produces an invalid one —
returning a slower plan is acceptable, returning a wrong one is not.

**"What's the complexity of join-order search, and what happens past the cap?"**
O(3ⁿ) splits over O(2ⁿ) subsets. Past 12 relations the written order is kept and the
optimizer emits a `Blocked` event explaining why. A production planner would switch to a
heuristic — greedy with restarts, or genetic search like PostgreSQL's GEQO — and I'd
argue a cap that announces itself beats a time budget, because the cap is deterministic
and a budget makes plans depend on machine load.

**"Why is DP valid for join ordering?"**
Optimal substructure — the cheapest plan for a set is built from the cheapest plans for
its parts. And it holds *because* my cost model has no interesting orders; with them it
wouldn't, and you'd keep one plan per order per subset. I'd volunteer that, because it's
the real caveat.

**"How would you make the estimates better?"**
In order of value: histograms (fixes both measured misses at once), multi-column
statistics (fixes the independence assumption), row width (fixes the one place the model
scores a good rewrite as harmful). I have numbers for all three.

**"Is it thread-safe? What about concurrency?"**
The engine holds no global state and `analyzeQuery` is a pure function from string to
string, so several instances run in parallel today — the WebAssembly module can be called
from several workers. The serial part is the HTTP boundary, which spawns a process per
request; a long-lived process with a connection pool is the fix and it's listed as such.

**"Why not just use PostgreSQL's planner?"**
Because then I'd have learned how to call PostgreSQL. The point was to build the thing
and find out where it breaks — which it did, measurably, in four places I can name.

**"What would you do differently?"**
Row width in the cost model from the start. It's the one modelling gap that makes a
correct rewrite look harmful, and threading it through at the end was too risky to do
properly. Second: generate the TypeScript types from the C++ serializers instead of
hand-writing them, so a rename is a build failure rather than a runtime `undefined`.

**"What's the weakest part of this codebase?"**
The hand-written API types in `web/src/api/types.ts` — same reason as above. After that,
one process per database request in the HTTP boundary. Both are in the README's
limitations section rather than discovered by a reviewer.

**"How did you test the WebAssembly boundary?"**
Three ways, and the third exists because the first two missed something. The C ABI is
tested natively by the ordinary C++ suite, there's a Node smoke test against the real
module, and a browser end-to-end run. The browser run found that the module wouldn't
instantiate in a browser *at all* — the wrapper's WASI stub list was hardcoded and
missing two imports — while 51 smoke-test checks passed, because the smoke test built its
own import table and so never exercised the wrapper's. A test that supplies the thing
under test can't find a bug in it. The fix generates the table from the module's own
imports so the two can't disagree.
