/**
 * The API client and the PostgreSQL panel's handling of what it returns.
 *
 * `fetch` is stubbed here rather than hitting the server, because the behaviours under
 * test are the client's: that it talks only to its own origin, that it turns every
 * kind of failure into one shape a component can branch on, and that an executing
 * request cannot be made without the acknowledgement. The server's own behaviour is
 * tested in `server/qpe-server.test.mjs`, against the real binary.
 */

import { afterEach, describe, expect, test, vi } from 'vitest';

import {
  compare,
  explain,
  explainAnalyze,
  fetchDatabaseStatus,
  fetchHealth,
  fetchStatistics,
  runQuery,
} from './database';
import { isFailure } from './types';

interface Captured {
  url: string;
  method: string;
  body: unknown;
}

function stubFetch(
  response: unknown,
  options: { status?: number; reject?: boolean; nonJson?: boolean } = {},
): Captured[] {
  const captured: Captured[] = [];

  vi.stubGlobal('fetch', async (url: string, init?: RequestInit) => {
    captured.push({
      url,
      method: init?.method ?? 'GET',
      body: init?.body ? JSON.parse(String(init.body)) : undefined,
    });

    if (options.reject) throw new TypeError('Failed to fetch');

    return {
      ok: (options.status ?? 200) < 400,
      status: options.status ?? 200,
      json: async () => {
        if (options.nonJson) throw new SyntaxError('Unexpected token <');
        return response;
      },
    } as Response;
  });

  return captured;
}

afterEach(() => {
  vi.unstubAllGlobals();
});

describe('every request', () => {
  test('goes to this origin under /api and nowhere else', async () => {
    const captured = stubFetch({ ok: true });

    await fetchHealth();
    await fetchDatabaseStatus();
    await fetchStatistics();
    await runQuery('SELECT 1');
    await explain('SELECT 1');
    await explainAnalyze('SELECT 1', true);
    await compare('SELECT 1');

    expect(captured).toHaveLength(7);
    for (const call of captured) {
      // Relative. No host, no port, no scheme — there is no base URL to point
      // somewhere else, which is the structural half of the security argument.
      expect(call.url.startsWith('/api/')).toBe(true);
      expect(call.url).not.toMatch(/https?:|postgres|5432|@/);
    }
  });

  test('sends the SQL in the body rather than in the URL', async () => {
    const captured = stubFetch({ ok: true });
    await runQuery("SELECT * FROM users WHERE name = 'o''brien'");

    // A query in a query string would be logged by every proxy in between, and would
    // need escaping that is easy to get wrong.
    expect(captured[0]?.url).toBe('/api/database/run');
    expect(captured[0]?.method).toBe('POST');
    expect(captured[0]?.body).toEqual({ sql: "SELECT * FROM users WHERE name = 'o''brien'" });
  });
});

describe('failures', () => {
  test('an unreachable server becomes a failure naming the command to start it', async () => {
    stubFetch(null, { reject: true });
    const response = await fetchHealth();

    expect(isFailure(response)).toBe(true);
    if (!isFailure(response)) return;
    expect(response.stage).toBe('network');
    expect(response.message).toMatch(/node server\/qpe-server\.mjs/);
  });

  test('a non-JSON response is reported as such, not as a crash', async () => {
    stubFetch(null, { status: 502, nonJson: true });
    const response = await fetchDatabaseStatus();

    expect(isFailure(response)).toBe(true);
    if (!isFailure(response)) return;
    expect(response.stage).toBe('network');
    expect(response.message).toMatch(/502/);
  });

  test('a response that is not our envelope is rejected rather than trusted', async () => {
    // A proxy's error page, say. It parses as JSON and means nothing to us.
    stubFetch({ error: 'gateway timeout' });
    const response = await runQuery('SELECT 1');

    expect(isFailure(response)).toBe(true);
    if (!isFailure(response)) return;
    expect(response.message).toMatch(/unrecognised response/);
  });

  test('a policy refusal arrives as a normal failure, not an exception', async () => {
    stubFetch({
      ok: false,
      stage: 'policy',
      message: 'Only read-only SELECT queries are currently supported.',
      error: null,
      policy: { allowed: false, kind: 'data modification', rule: 'statement-kind' },
    });

    const response = await runQuery('DROP TABLE users');
    expect(isFailure(response)).toBe(true);
    if (!isFailure(response)) return;
    expect(response.stage).toBe('policy');
    expect(response.policy?.rule).toBe('statement-kind');
  });
});

describe('execution acknowledgement', () => {
  test('explainAnalyze always sends it, because its type demands it', async () => {
    const captured = stubFetch({ ok: true });
    await explainAnalyze('SELECT 1', true);

    expect(captured[0]?.body).toEqual({ sql: 'SELECT 1', acknowledgeExecution: true });
  });

  test('compare sends it only when it asked to analyze', async () => {
    const captured = stubFetch({ ok: true });

    await compare('SELECT 1');
    expect(captured[0]?.body).toEqual({ sql: 'SELECT 1' });

    await compare('SELECT 1', { analyze: true, acknowledgeExecution: true });
    expect(captured[1]?.body).toEqual({
      sql: 'SELECT 1',
      analyze: true,
      acknowledgeExecution: true,
    });
  });

  test('useSampleStatistics is passed through unchanged', async () => {
    const captured = stubFetch({ ok: true });
    await compare('SELECT 1', { useSampleStatistics: true });
    expect(captured[0]?.body).toEqual({ sql: 'SELECT 1', useSampleStatistics: true });
  });
});
