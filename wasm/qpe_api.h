/* Query Plan Explainer — the WebAssembly boundary.
 *
 * ### The contract
 *
 * JSON in, JSON out. Two functions that matter, plus memory management:
 *
 *     const char* qpe_analyze_query(const char* sql, const char* optionsJson);
 *     void        qpe_free(char* result);
 *
 * That is the whole surface. Deliberately.
 *
 * ### Why a C ABI rather than Embind or WebIDL
 *
 * Embind can expose C++ classes to JavaScript directly, and the spec says not to do
 * that ("do not expose internal C++ classes directly through WebAssembly"). Three
 * reasons it is the right instruction:
 *
 * 1. **Lifetime across a language boundary.** An Embind-exposed `PhysicalNode` is a
 *    JavaScript handle to C++ memory that JavaScript must remember to `.delete()`.
 *    Forget one and it leaks; use one after deleting the plan that owns it and the
 *    module traps. A JSON string has none of those failure modes: it is copied out
 *    and the C++ side owns nothing afterwards.
 *
 * 2. **Coupling.** An exposed class makes every field name and method signature part
 *    of the frontend's API. Renaming a private member would break a React component.
 *    With JSON, the serializers in `core/src/json/` are the only contract, and they
 *    are already the documented wire format from Milestone 2 onward.
 *
 * 3. **Toolchain independence.** Embind is Emscripten-specific. A plain C ABI
 *    compiles under Emscripten, under wasi-sdk, and natively — which is what lets the
 *    same functions be unit-tested in the C++ test suite rather than only through a
 *    browser.
 *
 * ### Why one coarse call rather than many fine ones
 *
 * Each crossing costs a JS-to-wasm transition plus copies in and out of linear
 * memory. A fine-grained API (`getTokenCount`, `getPlanNode(i)`, `getCost`) turns a
 * 40-node plan into hundreds of crossings, and forces the module to keep engine state
 * alive between them — which is the lifetime problem above, reintroduced.
 *
 * One call means one parse, one optimization, one serialization, and **no state
 * between calls at all**. The module is a pure function from string to string, so it
 * cannot leak, needs no teardown, and can be called concurrently from several
 * workers.
 *
 * The cost: a caller wanting only the AST still pays to build the physical plan. The
 * `optionsJson` flags exist to trim the genuinely large parts (`includeTokens`,
 * `includeEnumerationTrace`), and the honest note is that the fixed cost is small —
 * the engine plans a query in well under a millisecond, and the JSON is tens of
 * kilobytes.
 *
 * ### What this boundary cannot do
 *
 * It has no network access and no database connection, by construction. There is no
 * function here that takes a host, a port or a credential, because a browser cannot
 * safely hold any of those — see SECURITY.md. PostgreSQL is reached only from the
 * server side, through `qpe-pg`.
 */

#ifndef QPE_WASM_API_H
#define QPE_WASM_API_H

#ifdef __cplusplus
extern "C" {
#endif

/* Analyse a SQL query.
 *
 * `sql`         the query. May not be NULL.
 * `optionsJson` a JSON object, or NULL / "" for defaults. Recognised keys:
 *                 includeTokens             bool (default false)
 *                 includeRelationalAlgebra  bool (default true)
 *                 includeEnumerationTrace   bool (default false)
 *                 includeCostBreakdown      bool (default true)
 *                 pretty                    bool (default false)
 *               An unrecognised key is ignored, so a newer frontend can pass an option
 *               an older engine does not know without breaking.
 *
 * Returns a NUL-terminated JSON document that the caller must release with
 * `qpe_free`. Never returns NULL except on allocation failure, and never throws: a
 * parse error, an unsupported query and an internal fault all come back as a JSON
 * object with `"success": false` and a structured `"error"`.
 */
const char* qpe_analyze_query(const char* sql, const char* optionsJson);

/* Release a string returned by this API. Safe to call with NULL. */
void qpe_free(const char* result);

/* Engine version, e.g. "0.7.0". Statically allocated; do NOT free. */
const char* qpe_engine_version(void);

/* Serialized-contract version. Incremented only when a field changes meaning or is
 * removed; additive changes do not bump it, so a frontend can adopt new fields
 * without a lockstep release. Statically allocated; do NOT free. */
int qpe_contract_version(void);

/* The read-only policy verdict for a statement, as JSON:
 *
 *     {"allowed": true, "kind": "SELECT", "executesQuery": false,
 *      "message": "", "rule": "allowed"}
 *
 * Exposed so an editor can warn about a statement BEFORE the user asks to run it.
 * It is a convenience, not a security control: the gate that protects the database
 * runs server-side in `qpe-pg`, on the same side of the trust boundary as the
 * connection. Caller frees with `qpe_free`.
 */
const char* qpe_check_policy(const char* sql);

#ifdef __cplusplus
}  /* extern "C" */
#endif

#endif /* QPE_WASM_API_H */
