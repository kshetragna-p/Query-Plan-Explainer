/**
 * The PostgreSQL panel.
 *
 * The behaviours that matter here are the ones about honesty and about execution:
 * degrading gracefully when there is no database, never presenting an estimate as a
 * measurement, never combining the two cost models, and never running a query without
 * a confirmation step in front of it.
 */

import { render, screen, waitFor } from '@testing-library/react';
import userEvent from '@testing-library/user-event';
import { afterEach, describe, expect, test, vi } from 'vitest';

import { PostgresPanel } from './PostgresPanel';
import type { CompareResponse, ExplainResponse, Measurement } from '../api/types';

const SQL = 'SELECT u.name FROM users u WHERE u.age > 25';

function measurement(
  value: number,
  unit: Measurement['unit'],
  source: Measurement['source'],
): Measurement {
  return {
    value,
    unit,
    source,
    display: `${value} ${unit} (${source})`,
    comparableAcrossSystems: unit === 'rows',
  };
}

function stubFetch(response: unknown) {
  const calls: Array<{ url: string; body: unknown }> = [];
  vi.stubGlobal('fetch', async (url: string, init?: RequestInit) => {
    calls.push({ url, body: init?.body ? JSON.parse(String(init.body)) : undefined });
    return { ok: true, status: 200, json: async () => response } as Response;
  });
  return calls;
}

const compareResponse: CompareResponse = {
  ok: true,
  command: 'compare',
  connection: {
    describe: 'socket /tmp port 5433 database=qpe user=qpe',
    server: 'PostgreSQL 16.15',
    connected: true,
    statementTimeoutMs: 15000,
    readOnlySession: true,
  },
  schema: { ok: true, source: 'information_schema', error: '', tables: ['users'], unmappedColumns: [] },
  comparison: {
    sql: SQL,
    ourPlan: null,
    postgresPlan: null,
    ourNodeCount: 3,
    postgresNodeCount: 1,
    measurements: {
      ourEstimatedCost: measurement(10155.63, 'our cost units', 'our estimate'),
      postgresEstimatedCost: measurement(6231.79, 'PostgreSQL cost units', 'PostgreSQL estimate'),
      ourEstimatedRows: measurement(1649, 'rows', 'our estimate'),
      postgresEstimatedRows: measurement(8635, 'rows', 'PostgreSQL estimate'),
      actualRows: measurement(8660, 'rows', 'PostgreSQL measured'),
      actualExecutionTime: measurement(12.5, 'milliseconds', 'PostgreSQL measured'),
      postgresPlanningTime: null,
    },
    operators: [
      {
        relation: 'u',
        ourOperator: 'PhysicalSeqScan (+filter)',
        postgresOperator: 'Bitmap Heap Scan',
        sameOperatorKind: false,
        ourEstimatedRows: measurement(1649, 'rows', 'our estimate'),
        postgresEstimatedRows: measurement(8635, 'rows', 'PostgreSQL estimate'),
        postgresActualRows: measurement(8660, 'rows', 'PostgreSQL measured'),
        ourEstimatedCost: measurement(500, 'our cost units', 'our estimate'),
        postgresEstimatedCost: measurement(300, 'PostgreSQL cost units', 'PostgreSQL estimate'),
        postgresActualTime: null,
        ourRowEstimateRatio: 0.19,
        postgresRowEstimateRatio: 1.0,
      },
    ],
    postgresExecuted: true,
    ourEstimatesUsedDefaults: false,
    ourStatisticsSource: 'PostgreSQL public',
    postgresUnavailableReason: '',
    postgresAvailable: true,
    unitsDisclaimer:
      "Our estimated cost is in OUR cost units; PostgreSQL's estimated cost is in\n" +
      "PostgreSQL's cost units. The two models are unrelated, so the numbers are NOT\n" +
      'comparable with each other and no ratio between them is computed or shown.',
  },
  import: {
    tables: [],
    anyFallback: false,
    connectionFailed: false,
    failureMessage: '',
    everyStatisticFromPostgres: true,
  },
  optimization: { passes: 2, rulesApplied: ['PredicatePushdown'], eventCount: 2 },
  postgresPlanError: null,
};

const explainResponse: ExplainResponse = {
  ok: true,
  command: 'explain',
  connection: compareResponse.connection,
  schema: compareResponse.schema,
  plan: {
    root: {
      nodeType: 'Seq Scan',
      label: 'Seq Scan on users u',
      relationName: 'users',
      startupCost: 0,
      totalCost: 1000,
      planRows: 8635,
      planWidth: 8,
      actualStartupTimeMs: null,
      actualTotalTimeMs: null,
      actualRowsPerLoop: null,
      actualLoops: null,
      actualRowsTotal: null,
      workersPlanned: null,
      workersLaunched: null,
      parallelAware: null,
      sharedHitBlocks: null,
      sharedReadBlocks: null,
      children: [],
    },
    planningTimeMs: 0.4,
    executionTimeMs: null,
    analyzed: false,
    nodeCount: 1,
    costUnits: 'PostgreSQL cost units. Not comparable with this engine.',
  },
  executed: false,
};

afterEach(() => vi.unstubAllGlobals());

function renderPanel(overrides: Partial<React.ComponentProps<typeof PostgresPanel>> = {}) {
  return render(
    <PostgresPanel
      sql={SQL}
      databaseConfigured
      serverReachable
      onRecheckServer={() => {}}
      {...overrides}
    />,
  );
}

describe('degrading without a database', () => {
  test('an unreachable server explains that analysis still works', () => {
    renderPanel({ serverReachable: false });
    expect(screen.getByText('The database API is not reachable')).toBeInTheDocument();
    expect(screen.getByText(/every other tab is unaffected/i)).toBeInTheDocument();
    expect(screen.getByRole('button', { name: 'Check again' })).toBeInTheDocument();
  });

  test('a server with no database configured is a warning, not an error', () => {
    renderPanel({ databaseConfigured: false });
    expect(screen.getByText('No database is configured')).toBeInTheDocument();
    expect(screen.getByText(/Analysis is unaffected/)).toBeInTheDocument();
  });

  test('the retry button reports upward', async () => {
    const onRecheckServer = vi.fn();
    renderPanel({ serverReachable: false, onRecheckServer });
    await userEvent.click(screen.getByRole('button', { name: 'Check again' }));
    expect(onRecheckServer).toHaveBeenCalledOnce();
  });
});

describe('before anything is requested', () => {
  test('explains what to press rather than showing an empty panel', () => {
    renderPanel();
    expect(screen.getByText(/Nothing requested yet/)).toBeInTheDocument();
  });

  test('the query-dependent buttons are disabled without SQL', () => {
    renderPanel({ sql: '   ' });
    expect(screen.getByRole('button', { name: 'EXPLAIN' })).toBeDisabled();
    expect(screen.getByRole('button', { name: 'Compare plans' })).toBeDisabled();
    // Importing statistics needs no query.
    expect(screen.getByRole('button', { name: 'Import statistics' })).toBeEnabled();
  });
});

describe('comparing plans', () => {
  test('shows both cost figures, each with its own unit, and no ratio between them', async () => {
    stubFetch(compareResponse);
    renderPanel();
    await userEvent.click(screen.getByRole('button', { name: 'Compare plans' }));

    await waitFor(() => expect(screen.getByText('Measurements, kept separate')).toBeInTheDocument());

    // Rendered standalone here, so there is no tab panel wrapper to query.
    const text = document.body.textContent ?? '';
    expect(text).toContain('our cost units');
    expect(text).toContain('PostgreSQL cost units');
    for (const forbidden of ['speedup', 'cost ratio', '% improvement', 'times faster']) {
      expect(text.toLowerCase()).not.toContain(forbidden);
    }
  });

  test('shows the row-estimate accuracy, which is the one comparable quantity', async () => {
    stubFetch(compareResponse);
    renderPanel();
    await userEvent.click(screen.getByRole('button', { name: 'Compare plans' }));

    // 0.19 means a 5.3x underestimate, and the UI says so in words.
    expect(await screen.findByText(/0\.19x \(5\.3x under\)/)).toBeInTheDocument();
  });

  test('flags when the two planners chose different operator kinds', async () => {
    stubFetch(compareResponse);
    renderPanel();
    await userEvent.click(screen.getByRole('button', { name: 'Compare plans' }));
    expect(await screen.findByText('differs')).toBeInTheDocument();
  });

  test('carries the units disclaimer from the engine rather than from the UI', async () => {
    stubFetch(compareResponse);
    renderPanel();
    await userEvent.click(screen.getByRole('button', { name: 'Compare plans' }));
    expect(
      await screen.findByText(/no ratio between them is computed or shown/),
    ).toBeInTheDocument();
  });

  test('explains why our numbers here differ from the browser tabs', async () => {
    stubFetch(compareResponse);
    renderPanel();
    await userEvent.click(screen.getByRole('button', { name: 'Compare plans' }));
    expect(
      await screen.findByText(/Why our numbers here differ from the other tabs/),
    ).toBeInTheDocument();
  });

  test('says when PostgreSQL could not plan the query, and still shows our side', async () => {
    stubFetch({
      ...compareResponse,
      comparison: {
        ...compareResponse.comparison,
        postgresAvailable: false,
        postgresUnavailableReason: 'The database rejected the query.',
      },
    });
    renderPanel();
    await userEvent.click(screen.getByRole('button', { name: 'Compare plans' }));

    expect(await screen.findByText('PostgreSQL could not plan this query')).toBeInTheDocument();
    expect(screen.getByText(/Our side is shown below regardless/)).toBeInTheDocument();
  });
});

describe('plain EXPLAIN', () => {
  test('states that the query was not executed', async () => {
    stubFetch(explainResponse);
    renderPanel();
    await userEvent.click(screen.getByRole('button', { name: 'EXPLAIN' }));

    expect(
      await screen.findByText('Plain EXPLAIN — the query was not executed'),
    ).toBeInTheDocument();
  });

  test('shows Not available for the measurements it does not have', async () => {
    stubFetch(explainResponse);
    renderPanel();
    await userEvent.click(screen.getByRole('button', { name: 'EXPLAIN' }));

    await screen.findByText('Plain EXPLAIN — the query was not executed');
    // Execution time and actual rows are absent because nothing ran. Not zero.
    expect(screen.getAllByText('Not available').length).toBeGreaterThanOrEqual(2);
    expect(screen.getByText('the query was not run')).toBeInTheDocument();
  });
});

describe('executing the query', () => {
  test('EXPLAIN ANALYZE asks for confirmation before it runs anything', async () => {
    const calls = stubFetch(explainResponse);
    renderPanel();

    await userEvent.click(screen.getByRole('button', { name: 'EXPLAIN ANALYZE…' }));
    // The confirmation is shown and NOTHING has been requested yet.
    expect(screen.getByText('This runs the query against the database')).toBeInTheDocument();
    expect(calls).toHaveLength(0);
  });

  test('cancelling the confirmation requests nothing', async () => {
    const calls = stubFetch(explainResponse);
    renderPanel();

    await userEvent.click(screen.getByRole('button', { name: 'EXPLAIN ANALYZE…' }));
    await userEvent.click(screen.getByRole('button', { name: 'Cancel' }));

    expect(screen.queryByText('This runs the query against the database')).toBeNull();
    expect(calls).toHaveLength(0);
  });

  test('confirming sends the acknowledgement the server requires', async () => {
    const calls = stubFetch({ ...explainResponse, plan: { ...explainResponse.plan, analyzed: true } });
    renderPanel();

    await userEvent.click(screen.getByRole('button', { name: 'EXPLAIN ANALYZE…' }));
    await userEvent.click(screen.getByRole('button', { name: 'Run it' }));

    await waitFor(() => expect(calls).toHaveLength(1));
    expect(calls[0]?.url).toBe('/api/database/explain-analyze');
    expect(calls[0]?.body).toEqual({ sql: SQL, acknowledgeExecution: true });
  });

  test('a completed execution is announced', async () => {
    stubFetch({ ...explainResponse, plan: { ...explainResponse.plan, analyzed: true } });
    renderPanel();

    await userEvent.click(screen.getByRole('button', { name: 'EXPLAIN ANALYZE…' }));
    await userEvent.click(screen.getByRole('button', { name: 'Run it' }));

    expect(
      await screen.findByText('EXPLAIN ANALYZE — the query was executed'),
    ).toBeInTheDocument();
  });
});

describe('failures from the server', () => {
  test('a refused statement explains the gate instead of blaming the server', async () => {
    stubFetch({
      ok: false,
      stage: 'policy',
      message: 'Only read-only SELECT queries are currently supported.',
      error: null,
      policy: {
        allowed: false,
        kind: 'schema modification',
        executesQuery: false,
        rule: 'statement-kind',
        message: 'Only read-only SELECT queries are currently supported.',
      },
    });
    renderPanel();
    await userEvent.click(screen.getByRole('button', { name: 'Run query' }));

    expect(await screen.findByText('Refused by the read-only gate')).toBeInTheDocument();
    expect(
      screen.getByText(/before a single byte reaches the database/),
    ).toBeInTheDocument();
    expect(screen.getByText('statement-kind')).toBeInTheDocument();
  });

  test('a query our engine cannot plan says so rather than reporting a database error', async () => {
    stubFetch({
      ok: false,
      stage: 'our-engine',
      message: 'Unsupported join type: LEFT',
      error: null,
    });
    renderPanel();
    await userEvent.click(screen.getByRole('button', { name: 'Compare plans' }));

    expect(await screen.findByText('Our engine could not plan this query')).toBeInTheDocument();
    expect(screen.getByText(/Our SQL subset is deliberately narrower/)).toBeInTheDocument();
  });

  test('a database error shows our message and never a raw server string', async () => {
    stubFetch({
      ok: false,
      stage: 'query',
      message: 'The database rejected the query.',
      error: {
        status: 'query failed',
        message: 'The database rejected the query.',
        sqlState: '42P01',
        hint: '',
        // The server nulls this before it reaches a browser.
        databaseMessage: null,
      },
    });
    renderPanel();
    await userEvent.click(screen.getByRole('button', { name: 'Run query' }));

    expect(await screen.findByText('Failed at the query stage')).toBeInTheDocument();
    expect(screen.getByText('The database rejected the query.')).toBeInTheDocument();
    expect(screen.getByText('42P01')).toBeInTheDocument();
  });
});

describe('query results', () => {
  test('renders NULL differently from the empty string', async () => {
    stubFetch({
      ok: true,
      command: 'run',
      connection: compareResponse.connection,
      schema: compareResponse.schema,
      result: {
        columns: [{ name: 'city', typeName: 'text' }],
        rows: [[null], ['']],
        rowCount: 2,
        columnCount: 1,
        affectedRows: null,
        roundTripMs: 4.2,
        roundTripNote: "Measured by the client. This is NOT the server's execution time.",
      },
    });
    renderPanel();
    await userEvent.click(screen.getByRole('button', { name: 'Run query' }));

    // One is a missing value, the other is a value that happens to be empty.
    expect(await screen.findByText('NULL')).toBeInTheDocument();
    expect(screen.getByText(/NOT the server's execution time/)).toBeInTheDocument();
  });

  test('an empty result set is an answer, not an error', async () => {
    stubFetch({
      ok: true,
      command: 'run',
      connection: compareResponse.connection,
      schema: compareResponse.schema,
      result: {
        columns: [{ name: 'id', typeName: 'integer' }],
        rows: [],
        rowCount: 0,
        columnCount: 1,
        affectedRows: null,
        roundTripMs: null,
        roundTripNote: 'note',
      },
    });
    renderPanel();
    await userEvent.click(screen.getByRole('button', { name: 'Run query' }));
    expect(await screen.findByText(/That is an answer, not an error/)).toBeInTheDocument();
  });
});

describe('statistics import', () => {
  test('reports when a statistic fell back to a default', async () => {
    stubFetch({
      ok: true,
      command: 'stats',
      connection: compareResponse.connection,
      schema: compareResponse.schema,
      import: {
        tables: [
          {
            table: 'audit',
            foundInCatalog: true,
            rowCountOrigin: 'documented default',
            pageCountOrigin: 'documented default',
            neverAnalyzed: true,
            columnsWithStatistics: [],
            columnsWithoutStatistics: ['id'],
          },
        ],
        anyFallback: true,
        connectionFailed: false,
        failureMessage: '',
        everyStatisticFromPostgres: false,
      },
      statistics: {},
      statisticsSource: 'PostgreSQL public',
    });
    renderPanel();
    await userEvent.click(screen.getByRole('button', { name: 'Import statistics' }));

    expect(
      await screen.findByText('Some statistics fell back to built-in defaults'),
    ).toBeInTheDocument();
    // reltuples = -1 is not an empty table, and the UI says which it is — once as a
    // badge on the row, once in the explanation underneath.
    expect(screen.getAllByText('never ANALYZEd').length).toBeGreaterThan(0);
  });
});
