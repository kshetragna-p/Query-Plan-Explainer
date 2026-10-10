/**
 * The one module that makes network requests.
 *
 * Centralised for two reasons. The practical one: a component that fetched directly
 * would duplicate the error handling, and the error handling is where the interesting
 * cases are. The structural one: there is exactly one file to read to confirm that the
 * frontend talks only to its own origin under `/api`, and holds no host, port or
 * credential of any kind. See SECURITY.md.
 */

import type {
  CompareResponse,
  DatabaseResponse,
  ExplainResponse,
  FailureResponse,
  HealthResponse,
  RunResponse,
  StatisticsResponse,
  StatusResponse,
} from './types';

/**
 * Relative, deliberately. The browser talks to its own origin and Vite (in
 * development) or the static host (in production) forwards `/api` to the Node server.
 * There is no base-URL setting, so there is no knob to point at a database.
 */
const BASE = '/api';

/** A network failure, shaped like every other failure so callers have one branch. */
function networkFailure(message: string): FailureResponse {
  return {
    ok: false,
    stage: 'network',
    message,
    error: null,
  };
}

async function request<T extends { ok: true }>(
  path: string,
  init?: RequestInit,
): Promise<DatabaseResponse<T>> {
  let response: Response;
  try {
    response = await fetch(`${BASE}${path}`, {
      ...init,
      headers: {
        ...(init?.body ? { 'content-type': 'application/json' } : {}),
        ...init?.headers,
      },
    });
  } catch (error) {
    // The server is not running, or the browser is offline. This is the single most
    // likely failure when someone opens the app, so it says what to do about it
    // instead of showing "Failed to fetch".
    return networkFailure(
      `Could not reach the database API at ${BASE}. Start it with: ` +
        `node server/qpe-server.mjs  (${error instanceof Error ? error.message : 'network error'})`,
    );
  }

  let payload: unknown;
  try {
    payload = await response.json();
  } catch {
    return networkFailure(
      `The database API returned a ${response.status} that was not JSON. ` +
        'The server log will say why.',
    );
  }

  // The server answers every route with `{ok: ...}`, including its 400s and 404s, so
  // anything else means something other than our server replied — a proxy, say.
  if (typeof payload !== 'object' || payload === null || !('ok' in payload)) {
    return networkFailure('The database API returned an unrecognised response.');
  }

  return payload as DatabaseResponse<T>;
}

function post<T extends { ok: true }>(
  path: string,
  body: Record<string, unknown>,
): Promise<DatabaseResponse<T>> {
  return request<T>(path, { method: 'POST', body: JSON.stringify(body) });
}

/** Does the server exist, is the CLI built, is a database configured? No DB contact. */
export function fetchHealth(): Promise<DatabaseResponse<HealthResponse>> {
  return request<HealthResponse>('/health');
}

export function fetchDatabaseStatus(): Promise<DatabaseResponse<StatusResponse>> {
  return request<StatusResponse>('/database/status');
}

export function fetchStatistics(): Promise<DatabaseResponse<StatisticsResponse>> {
  return request<StatisticsResponse>('/database/statistics');
}

export function runQuery(sql: string): Promise<DatabaseResponse<RunResponse>> {
  return post<RunResponse>('/database/run', { sql });
}

/** Plain EXPLAIN. Does not execute the query. */
export function explain(sql: string): Promise<DatabaseResponse<ExplainResponse>> {
  return post<ExplainResponse>('/database/explain', { sql });
}

/**
 * EXPLAIN ANALYZE. **Executes the query.**
 *
 * The acknowledgement is a required argument rather than an option with a default, so
 * a caller cannot reach this by accident. The server refuses the request without it,
 * and the gate in C++ is what makes it safe either way.
 */
export function explainAnalyze(
  sql: string,
  acknowledgeExecution: true,
): Promise<DatabaseResponse<ExplainResponse>> {
  return post<ExplainResponse>('/database/explain-analyze', { sql, acknowledgeExecution });
}

export interface CompareOptions {
  /** Run the query to get actual row counts. Requires the acknowledgement. */
  analyze?: boolean;
  acknowledgeExecution?: true;
  /** Use the built-in fixture statistics instead of the connected database's. */
  useSampleStatistics?: boolean;
}

export function compare(
  sql: string,
  options: CompareOptions = {},
): Promise<DatabaseResponse<CompareResponse>> {
  return post<CompareResponse>('/database/compare', { sql, ...options });
}
