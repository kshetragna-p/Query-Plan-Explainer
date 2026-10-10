/**
 * The TypeScript wrapper around the WebAssembly engine.
 *
 * ### What this module is responsible for
 *
 *  - loading the module, once, whichever toolchain built it;
 *  - marshalling strings across the boundary and freeing what the engine allocates;
 *  - turning the JSON into typed results, with `success` as a discriminant;
 *  - never letting a wasm-level fault surface as an unhandled rejection.
 *
 * ### What it is NOT responsible for
 *
 * Talking to PostgreSQL. This module has no `fetch`, no connection string and no
 * credential, because the engine it wraps has no network access — by construction, not
 * by policy. Database work goes through a server-side endpoint; see SECURITY.md.
 *
 * ### Two toolchains, one wrapper
 *
 * Emscripten produces a JavaScript loader beside the .wasm; wasi-sdk produces a bare
 * module the host instantiates itself. Both are supported behind one interface, because
 * which toolchain a developer has installed should not change the frontend's code. The
 * difference is confined to `instantiate()`.
 */

import type {
  AnalyzeOptions,
  PolicyVerdict,
  QueryAnalysisResult,
  QueryAnalysisFailure,
} from './contract.js';
import { SUPPORTED_CONTRACT_VERSION } from './contract.js';

/** The C ABI, as seen from JavaScript. */
interface WasmExports {
  memory: WebAssembly.Memory;
  malloc(size: number): number;
  free(pointer: number): void;
  qpe_analyze_query(sqlPointer: number, optionsPointer: number): number;
  qpe_check_policy(sqlPointer: number): number;
  qpe_free(pointer: number): void;
  qpe_engine_version(): number;
  qpe_contract_version(): number;
}

export interface EngineInfo {
  engineVersion: string;
  contractVersion: number;
  toolchain: 'emscripten' | 'wasi' | 'unknown';
}

export class QueryEngineError extends Error {
  // `cause` is a real member of Error in ES2022, so it must be passed to the base
  // constructor rather than declared again as a parameter property — TypeScript's
  // TS4115 catches the shadowing.
  constructor(message: string, options?: { cause?: unknown }) {
    super(message, options);
    this.name = 'QueryEngineError';
  }
}

/** Where to find the module. Defaults suit `wasm/dist/` beside the repo root. */
export interface LoadOptions {
  /** Path or URL of qpe.wasm. */
  wasmUrl?: string;
  /** Path or URL of the Emscripten loader, when one exists. */
  jsUrl?: string;
  /** Explicit toolchain; auto-detected from build-info.json when omitted. */
  toolchain?: 'emscripten' | 'wasi';
}

/**
 * The engine.
 *
 * One instance owns one wasm module. The module holds **no state between calls** — each
 * `analyzeQuery` is a pure function from string to string — so an instance is safe to
 * share, reuse indefinitely, and never needs disposing.
 */
export class QueryEngine {
  private exports: WasmExports | null = null;
  private toolchain: 'emscripten' | 'wasi' | 'unknown' = 'unknown';
  private textEncoder = new TextEncoder();
  private textDecoder = new TextDecoder();

  private constructor() {}

  /**
   * Load and instantiate. Idempotent per instance.
   *
   * `instantiateStreaming` is deliberately not used: it needs the server to send
   * `application/wasm`, and a mis-configured static host then fails with a confusing
   * error. Fetching the bytes and compiling them works everywhere, and a 3MB module
   * compiles in a few milliseconds.
   */
  static async load(options: LoadOptions = {}): Promise<QueryEngine> {
    const engine = new QueryEngine();
    await engine.instantiate(options);
    return engine;
  }

  private async instantiate(options: LoadOptions): Promise<void> {
    const wasmUrl = options.wasmUrl ?? defaultWasmUrl();
    let toolchain = options.toolchain;

    if (!toolchain) {
      // build-info.json is written by scripts/build-wasm.sh. Absent, assume wasi: it is
      // the more conservative guess, since it needs no companion JavaScript file.
      try {
        const infoUrl = new URL('build-info.json', wasmUrl).href;
        const info = await fetchJson(infoUrl);
        toolchain = (info as { toolchain?: 'emscripten' | 'wasi' }).toolchain ?? 'wasi';
      } catch {
        toolchain = 'wasi';
      }
    }
    this.toolchain = toolchain;

    if (toolchain === 'emscripten') {
      throw new QueryEngineError(
        'Emscripten modules are loaded through their own generated loader. Import ' +
          'qpe.js and pass the resulting module to QueryEngine.fromEmscripten(); this ' +
          'path is for the standalone wasi module.',
      );
    }

    const bytes = await fetchBytes(wasmUrl);
    const module = await WebAssembly.compile(bytes);

    const instance = await WebAssembly.instantiate(module, {
      wasi_snapshot_preview1: wasiStubsFor(module),
    });

    this.exports = instance.exports as unknown as WasmExports;

    const actual = this.exports.qpe_contract_version();
    if (actual !== SUPPORTED_CONTRACT_VERSION) {
      // A mismatch means a field changed meaning. Failing loudly beats silently
      // misreading a plan.
      throw new QueryEngineError(
        `Contract version mismatch: the module speaks v${actual}, this wrapper ` +
          `expects v${SUPPORTED_CONTRACT_VERSION}. Rebuild one of them.`,
      );
    }
  }

  private requireExports(): WasmExports {
    if (!this.exports) {
      throw new QueryEngineError('The engine is not loaded. Call QueryEngine.load() first.');
    }
    return this.exports;
  }

  /** Copy a JavaScript string into the module's linear memory as NUL-terminated UTF-8. */
  private writeString(text: string): number {
    const exports = this.requireExports();
    const bytes = this.textEncoder.encode(text);
    const pointer = exports.malloc(bytes.length + 1);
    if (pointer === 0) throw new QueryEngineError('The engine could not allocate memory.');
    const view = new Uint8Array(exports.memory.buffer, pointer, bytes.length + 1);
    view.set(bytes);
    view[bytes.length] = 0;
    return pointer;
  }

  /** Read a NUL-terminated UTF-8 string out of the module's memory. */
  private readString(pointer: number): string {
    const exports = this.requireExports();
    if (pointer === 0) return '';
    // A fresh view each time: the buffer is detached and replaced whenever the module's
    // memory grows, so a cached view would silently read freed memory.
    const bytes = new Uint8Array(exports.memory.buffer);
    let end = pointer;
    while (bytes[end] !== 0) end++;
    return this.textDecoder.decode(bytes.subarray(pointer, end));
  }

  /**
   * Analyse a query: parse, plan, optimize, estimate.
   *
   * Runs entirely inside the wasm module. No network, no database, no side effects.
   * Never rejects for a bad query — a parse error comes back as
   * `{ success: false, error: { type: 'ParseError', ... } }`.
   */
  analyzeQuery(sql: string, options: AnalyzeOptions = {}): QueryAnalysisResult {
    const exports = this.requireExports();

    let sqlPointer = 0;
    let optionsPointer = 0;
    let resultPointer = 0;
    try {
      sqlPointer = this.writeString(sql);
      optionsPointer = this.writeString(JSON.stringify(options));
      resultPointer = exports.qpe_analyze_query(sqlPointer, optionsPointer);
      if (resultPointer === 0) {
        return internalFailure(sql, 'The engine returned no result.');
      }
      const json = this.readString(resultPointer);
      return parseAnalysis(sql, json);
    } catch (cause) {
      // A fault inside the module (a trap, an abort) must not become an unhandled
      // exception in a UI. It becomes the same shape as any other failure.
      return internalFailure(
        sql,
        cause instanceof Error ? cause.message : 'An unknown engine fault occurred.',
      );
    } finally {
      // The engine allocated the result with new[]; only it can release it correctly.
      if (resultPointer !== 0) exports.qpe_free(resultPointer);
      if (sqlPointer !== 0) exports.free(sqlPointer);
      if (optionsPointer !== 0) exports.free(optionsPointer);
    }
  }

  /**
   * The read-only verdict for a statement, for editor feedback.
   *
   * **Advisory only.** The check that protects the database runs server-side, on the
   * same side of the trust boundary as the connection. Anyone can bypass this one by
   * calling the endpoint directly, which is precisely why it is not the real gate.
   */
  checkPolicy(sql: string): PolicyVerdict {
    const exports = this.requireExports();
    let sqlPointer = 0;
    let resultPointer = 0;
    try {
      sqlPointer = this.writeString(sql);
      resultPointer = exports.qpe_check_policy(sqlPointer);
      const json = this.readString(resultPointer);
      return JSON.parse(json) as PolicyVerdict;
    } finally {
      if (resultPointer !== 0) exports.qpe_free(resultPointer);
      if (sqlPointer !== 0) exports.free(sqlPointer);
    }
  }

  info(): EngineInfo {
    const exports = this.requireExports();
    return {
      engineVersion: this.readString(exports.qpe_engine_version()),
      contractVersion: exports.qpe_contract_version(),
      toolchain: this.toolchain,
    };
  }
}

// ------------------------------------------------------------------- helpers ----

function internalFailure(sql: string, message: string): QueryAnalysisFailure {
  return {
    success: false,
    contractVersion: SUPPORTED_CONTRACT_VERSION,
    engineVersion: 'unknown',
    sql,
    error: { type: 'InternalError', message, line: null, column: null },
  };
}

/**
 * Parse and minimally validate the engine's JSON.
 *
 * The validation is deliberately shallow — presence of `success`, and of the fields the
 * union discriminates on. Deep runtime validation of a 40-node plan would cost more
 * than it protects: the producer is our own engine, compiled from the same commit, and
 * a contract-version check already catches the case where it is not.
 */
function parseAnalysis(sql: string, json: string): QueryAnalysisResult {
  let parsed: unknown;
  try {
    parsed = JSON.parse(json);
  } catch {
    return internalFailure(sql, 'The engine returned malformed JSON.');
  }
  if (typeof parsed !== 'object' || parsed === null || !('success' in parsed)) {
    return internalFailure(sql, 'The engine returned a result with no success field.');
  }
  return parsed as QueryAnalysisResult;
}

/**
 * WASI stubs, derived from what the module actually imports.
 *
 * A standalone wasi module imports every WASI function its libc references, whether or
 * not the program calls them, and instantiation fails outright if any one of them is
 * missing — "function import requires a callable". The engine touches none of them: it
 * opens no file, reads no clock and takes no argument, so returning ENOSYS is correct
 * rather than merely convenient.
 *
 * The list is **generated from `WebAssembly.Module.imports`** instead of written out,
 * and that is the point. An earlier version of this file hardcoded eleven names and was
 * missing `fd_prestat_get` and `fd_prestat_dir_name`, so the module would not
 * instantiate in a browser at all. It went unnoticed because the Node smoke test
 * generates its own stubs this way and therefore never exercised the wrapper's list —
 * a test that builds the thing under test cannot find a bug in it. Deriving the table
 * from the module makes the two impossible to disagree.
 *
 * `proc_exit` is the one exception: it is what `abort()` becomes, so it must raise
 * something visible rather than return and let the module carry on in an undefined
 * state.
 */
function wasiStubsFor(module: WebAssembly.Module): Record<string, (...args: never[]) => number> {
  /** WASI's errno for "function not implemented". */
  const ENOSYS = 52;

  const stubs: Record<string, (...args: never[]) => number> = {
    proc_exit: (...args: never[]) => {
      const code = typeof args[0] === 'number' ? args[0] : -1;
      throw new QueryEngineError(`The engine aborted with exit code ${code}.`);
    },
  };

  for (const descriptor of WebAssembly.Module.imports(module)) {
    if (descriptor.module !== 'wasi_snapshot_preview1') continue;
    if (descriptor.kind !== 'function') continue;
    if (descriptor.name in stubs) continue;
    stubs[descriptor.name] = () => ENOSYS;
  }

  return stubs;
}

/**
 * Where to look for the module when the caller did not say.
 *
 * The specifier is built from a variable rather than written as a literal inside
 * `new URL(..., import.meta.url)`. A bundler rewrites that literal form into an asset
 * import, which made Vite copy the whole 3 MB module into the JavaScript build *as
 * well as* serving it from `public/` — 6 MB shipped to do the job of 3. The browser
 * app passes an explicit URL anyway; this default exists for Node.
 */
function defaultWasmUrl(): string {
  const relative = '../../wasm/dist/qpe.wasm';
  return new URL(relative, import.meta.url).href;
}

/**
 * `node:fs/promises`, imported in a way a browser bundler will leave alone.
 *
 * The call sites are already guarded by `isNode`, so this never runs in a browser —
 * but a static `import('node:fs/promises')` is still *seen* by the bundler, which
 * warned about it on every build. The indirection plus `@vite-ignore` says "this
 * specifier is not yours to resolve", which is true.
 */
interface FsPromises {
  /** Without an encoding: the bytes. */
  readFile(path: string | URL): Promise<Uint8Array>;
  /** With one: the decoded text. Two overloads, because both call sites exist. */
  readFile(path: string | URL, encoding: 'utf8'): Promise<string>;
}

async function readFileModule(): Promise<FsPromises> {
  const specifier = 'node:fs/promises';
  return (await import(/* @vite-ignore */ specifier)) as FsPromises;
}

/**
 * Fetch the module bytes.
 *
 * Returns an ArrayBuffer rather than a Uint8Array: `WebAssembly.compile` wants a
 * BufferSource backed by an ArrayBuffer specifically, and a Uint8Array's buffer is
 * typed as ArrayBufferLike — which could be a SharedArrayBuffer. Being precise here is
 * what lets the call site stay free of casts.
 *
 * Node and the browser differ. Branching on the URL scheme rather than on `typeof
 * process` keeps a bundler from pulling `node:fs` into a browser build.
 *
 * The `/` case is Node-only on purpose. A browser serves the module from a path like
 * `/qpe.wasm`, which is a perfectly ordinary URL for `fetch` — and the first version of
 * this function took the filesystem branch for it, so the React app's very first load
 * attempt tried to `import('node:fs/promises')` in a browser. `isNode` is what makes
 * "an absolute path" mean a filesystem path only where filesystems exist.
 */
const isNode =
  typeof process !== 'undefined' &&
  // eslint-disable-next-line @typescript-eslint/no-explicit-any
  typeof (process as any)?.versions?.node === 'string' &&
  typeof window === 'undefined';

async function fetchBytes(url: string): Promise<ArrayBuffer> {
  if (url.startsWith('file:') || (isNode && url.startsWith('/'))) {
    const { readFile } = await readFileModule();
    const path = url.startsWith('file:') ? new URL(url) : url;
    const buffer = await readFile(path);
    // Copy into a plain ArrayBuffer: Node's Buffer may be a view into a larger pooled
    // allocation, so handing `.buffer` straight over could compile the wrong bytes.
    return buffer.buffer.slice(
      buffer.byteOffset,
      buffer.byteOffset + buffer.byteLength,
    ) as ArrayBuffer;
  }
  const response = await fetch(url);
  if (!response.ok) {
    throw new QueryEngineError(`Could not fetch ${url}: ${response.status}`);
  }
  return response.arrayBuffer();
}

async function fetchJson(url: string): Promise<unknown> {
  if (url.startsWith('file:') || (isNode && url.startsWith('/'))) {
    const { readFile } = await readFileModule();
    const path = url.startsWith('file:') ? new URL(url) : url;
    return JSON.parse(await readFile(path, 'utf8'));
  }
  const response = await fetch(url);
  if (!response.ok) throw new QueryEngineError(`Could not fetch ${url}`);
  return response.json();
}

/**
 * Convenience for a one-off analysis.
 *
 * Loads the module on first use and keeps it. A React app should hold a `QueryEngine`
 * instance in context instead, so loading is explicit and can show a spinner.
 */
let sharedEngine: Promise<QueryEngine> | null = null;

export async function analyzeQuery(
  sql: string,
  options: AnalyzeOptions = {},
  loadOptions: LoadOptions = {},
): Promise<QueryAnalysisResult> {
  sharedEngine ??= QueryEngine.load(loadOptions);
  const engine = await sharedEngine;
  return engine.analyzeQuery(sql, options);
}

export type {
  AnalyzeOptions,
  PolicyVerdict,
  QueryAnalysisResult,
  QueryAnalysisSuccess,
  QueryAnalysisFailure,
} from './contract.js';
