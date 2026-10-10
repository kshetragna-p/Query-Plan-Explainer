/**
 * The PostgreSQL tab.
 *
 * Four things happen here, and the ordering of the controls is the argument:
 *
 *   Check connection   — reads nothing, runs nothing
 *   EXPLAIN            — asks for a plan, does NOT run the query
 *   Compare plans      — our plan beside PostgreSQL's, both estimates
 *   EXPLAIN ANALYZE    — **runs the query**, and is the only control with a warning
 *                        and a confirmation step
 *
 * The frontend holds no credential and opens no socket. Every button below calls
 * `/api/...` on its own origin, and the server is the only process that knows a
 * password. See SECURITY.md.
 *
 * When the database is unavailable this panel degrades to an explanation and a retry;
 * the other seven tabs keep working, because analysis never needed a database.
 */

import { useCallback, useState } from 'react';

import {
  compare as compareApi,
  explain as explainApi,
  explainAnalyze as explainAnalyzeApi,
  fetchStatistics,
  runQuery,
} from '../api/database';
import type {
  CompareResponse,
  ExplainResponse,
  FailureResponse,
  Measurement,
  RunResponse,
  StatisticsResponse,
} from '../api/types';
import { isFailure } from '../api/types';
import {
  formatMs,
  formatRatio,
  formatRows,
  NOT_AVAILABLE,
  pluralize,
  ratioSeverity,
} from '../data/format';
import { postgresPlanToGraph, physicalPlanToGraph } from '../data/planGraph';
import { PlanGraph } from './PlanGraph';
import { ErrorPanel, LoadingState, Note, Stat, Tag } from './states';

export interface PostgresPanelProps {
  sql: string;
  /** From /api/health: whether the server has a database configured at all. */
  databaseConfigured: boolean;
  serverReachable: boolean;
  onRecheckServer: () => void;
}

type Action = 'explain' | 'analyze' | 'compare' | 'compare-analyze' | 'run' | 'statistics';

type PanelResult =
  | { kind: 'explain'; data: ExplainResponse }
  | { kind: 'compare'; data: CompareResponse }
  | { kind: 'run'; data: RunResponse }
  | { kind: 'statistics'; data: StatisticsResponse };

export function PostgresPanel({
  sql,
  databaseConfigured,
  serverReachable,
  onRecheckServer,
}: PostgresPanelProps) {
  const [busy, setBusy] = useState<Action | null>(null);
  const [failure, setFailure] = useState<FailureResponse | null>(null);
  const [result, setResult] = useState<PanelResult | null>(null);
  const [selectedNode, setSelectedNode] = useState<string | null>(null);
  /** The two-step confirmation for anything that executes the query. */
  const [confirming, setConfirming] = useState<'analyze' | 'compare-analyze' | null>(null);

  /**
   * One place where every request lands, so loading, failure and stale handling are
   * written once. `sequence` is not needed here the way it is for analysis — each
   * button disables itself while busy — but the panel still refuses to apply a result
   * for a different action than the one in flight.
   */
  const run = useCallback(
    async <T extends { ok: true }>(
      action: Action,
      request: () => Promise<T | FailureResponse>,
      wrap: (data: T) => PanelResult,
    ) => {
      setBusy(action);
      setFailure(null);
      setConfirming(null);
      const response = await request();
      setBusy(null);
      if (isFailure(response)) {
        setFailure(response);
        setResult(null);
        return;
      }
      setSelectedNode(null);
      setResult(wrap(response));
    },
    [],
  );

  const needSql = sql.trim() === '';

  if (!serverReachable) {
    return (
      <div>
        <ErrorPanel
          title="The database API is not reachable"
          message={
            'Analysis runs entirely in your browser and still works — every other tab ' +
            'is unaffected. The PostgreSQL features need the server-side process, ' +
            'which is the only part that holds a credential.'
          }
          detail={'eval "$(./scripts/local-postgres.sh env)"\nnode server/qpe-server.mjs'}
          tone="warn"
        >
          <button
            type="button"
            className="button"
            style={{ marginTop: 'var(--s3)' }}
            onClick={onRecheckServer}
          >
            Check again
          </button>
        </ErrorPanel>
      </div>
    );
  }

  if (!databaseConfigured) {
    return (
      <ErrorPanel
        title="No database is configured"
        message={
          'The server is running but has no connection settings in its environment, so ' +
          'there is nothing to compare against. Analysis is unaffected.'
        }
        detail={'PGDATABASE=qpe PGHOST=/tmp PGPORT=5433 PGUSER=qpe node server/qpe-server.mjs'}
        tone="warn"
      >
        <button
          type="button"
          className="button"
          style={{ marginTop: 'var(--s3)' }}
          onClick={onRecheckServer}
        >
          Check again
        </button>
      </ErrorPanel>
    );
  }

  return (
    <div>
      <h3 className="panel__heading">PostgreSQL</h3>
      <p className="panel__sub">
        PostgreSQL is an execution backend and a reference, not our optimizer. It
        supplies real statistics, the real schema, and — with EXPLAIN ANALYZE — the
        actual row counts that turn an estimation error from a theory into a
        measurement.
      </p>

      <div className="row">
        <button
          type="button"
          className="button"
          disabled={busy !== null}
          onClick={() =>
            void run('statistics', fetchStatistics, (data) => ({ kind: 'statistics', data }))
          }
        >
          Import statistics
        </button>

        <button
          type="button"
          className="button"
          disabled={busy !== null || needSql}
          title={needSql ? 'Write a query first' : 'Ask PostgreSQL for its plan. Does not run the query.'}
          onClick={() =>
            void run('explain', () => explainApi(sql), (data) => ({ kind: 'explain', data }))
          }
        >
          EXPLAIN
        </button>

        <button
          type="button"
          className="button button--primary"
          disabled={busy !== null || needSql}
          title="Our plan beside PostgreSQL's. Estimates only; nothing is executed."
          onClick={() =>
            void run('compare', () => compareApi(sql), (data) => ({ kind: 'compare', data }))
          }
        >
          Compare plans
        </button>

        <button
          type="button"
          className="button"
          disabled={busy !== null || needSql}
          onClick={() =>
            void run('run', () => runQuery(sql), (data) => ({ kind: 'run', data }))
          }
          title="Execute the query and show the rows. Read-only statements only."
        >
          Run query
        </button>

        <span className="toolbar__spacer" />

        {/* The two destructive-looking controls are visually separated and gated. */}
        <button
          type="button"
          className="button button--danger"
          disabled={busy !== null || needSql}
          onClick={() => setConfirming('analyze')}
        >
          EXPLAIN ANALYZE…
        </button>
        <button
          type="button"
          className="button button--danger"
          disabled={busy !== null || needSql}
          onClick={() => setConfirming('compare-analyze')}
        >
          Compare with actual rows…
        </button>
      </div>

      {confirming ? (
        <ErrorPanel
          title="This runs the query against the database"
          message={
            'EXPLAIN ANALYZE executes the statement to measure it. It passed the ' +
            'read-only gate, so it cannot modify data — but it does consume server ' +
            'resources, and on a large table it can take a while.'
          }
          tone="warn"
        >
          <div className="row" style={{ marginTop: 'var(--s3)', marginBottom: 0 }}>
            <button
              type="button"
              className="button button--danger"
              onClick={() => {
                if (confirming === 'analyze') {
                  void run(
                    'analyze',
                    () => explainAnalyzeApi(sql, true),
                    (data) => ({ kind: 'explain', data }),
                  );
                } else {
                  void run(
                    'compare-analyze',
                    () => compareApi(sql, { analyze: true, acknowledgeExecution: true }),
                    (data) => ({ kind: 'compare', data }),
                  );
                }
              }}
            >
              Run it
            </button>
            <button type="button" className="button" onClick={() => setConfirming(null)}>
              Cancel
            </button>
          </div>
        </ErrorPanel>
      ) : null}

      {busy ? <LoadingState label={busyLabel(busy)} /> : null}

      {failure ? <DatabaseFailure failure={failure} /> : null}

      {result?.kind === 'explain' ? (
        <ExplainResult
          data={result.data}
          selectedNode={selectedNode}
          onSelect={setSelectedNode}
        />
      ) : null}

      {result?.kind === 'compare' ? (
        <CompareResult
          data={result.data}
          selectedNode={selectedNode}
          onSelect={setSelectedNode}
        />
      ) : null}

      {result?.kind === 'run' ? <RunResult data={result.data} /> : null}

      {result?.kind === 'statistics' ? <StatisticsResult data={result.data} /> : null}

      {!busy && !failure && !result ? (
        <Note>
          Nothing requested yet. <strong>Compare plans</strong> is the interesting one:
          it plans the query twice — once here, once in PostgreSQL — and shows both
          trees with their own estimates, in their own units.
        </Note>
      ) : null}
    </div>
  );
}

function busyLabel(action: Action): string {
  switch (action) {
    case 'explain':
      return 'Asking PostgreSQL for its plan…';
    case 'analyze':
      return 'Running the query and measuring it…';
    case 'compare':
      return 'Planning the query on both sides…';
    case 'compare-analyze':
      return 'Planning on both sides and measuring the real thing…';
    case 'run':
      return 'Executing the query…';
    case 'statistics':
      return 'Importing statistics from pg_class and pg_stats…';
  }
}

/**
 * A failure, explained by where it happened.
 *
 * `stage` is what makes this useful: a refused statement needs the gate explained, a
 * missing server needs a command, and a query our engine cannot plan needs the SQL
 * subset mentioned. One generic "something went wrong" would be useless for all three.
 */
function DatabaseFailure({ failure }: { failure: FailureResponse }) {
  if (failure.stage === 'policy') {
    return (
      <ErrorPanel
        title="Refused by the read-only gate"
        message={failure.message}
        tone="warn"
      >
        <p style={{ margin: 'var(--s2) 0 0' }}>
          The check runs in the engine, before a single byte reaches the database — not
          in this browser, where it could be bypassed.{' '}
          {failure.policy ? (
            <>
              It was classified as <code>{failure.policy.kind}</code> and refused by the{' '}
              <code>{failure.policy.rule}</code> rule.
            </>
          ) : null}
        </p>
      </ErrorPanel>
    );
  }

  if (failure.stage === 'our-engine') {
    return (
      <ErrorPanel
        title="Our engine could not plan this query"
        message={failure.message}
        tone="warn"
      >
        <p style={{ margin: 'var(--s2) 0 0' }}>
          PostgreSQL may well accept it. Our SQL subset is deliberately narrower — a
          comparison is only meaningful for a query both planners understand.
        </p>
      </ErrorPanel>
    );
  }

  const hint =
    failure.stage === 'network' || failure.stage === 'server'
      ? 'node server/qpe-server.mjs'
      : failure.stage === 'configuration'
        ? 'eval "$(./scripts/local-postgres.sh env)"'
        : null;

  return (
    <ErrorPanel
      title={`Failed at the ${failure.stage} stage`}
      message={failure.message}
      detail={
        hint ??
        (failure.error?.databaseMessage
          ? failure.error.databaseMessage
          : failure.error?.hint || null)
      }
    >
      {failure.error?.sqlState ? (
        <p style={{ margin: 'var(--s2) 0 0' }}>
          SQLSTATE <code>{failure.error.sqlState}</code>
        </p>
      ) : null}
    </ErrorPanel>
  );
}

function ExplainResult({
  data,
  selectedNode,
  onSelect,
}: {
  data: ExplainResponse;
  selectedNode: string | null;
  onSelect: (id: string | null) => void;
}) {
  const graph = postgresPlanToGraph(data.plan.root);

  return (
    <div>
      <div className="row" style={{ marginTop: 'var(--s4)' }}>
        <Tag tone={data.plan.analyzed ? 'warn' : 'ok'}>
          {data.plan.analyzed
            ? 'EXPLAIN ANALYZE — the query was executed'
            : 'Plain EXPLAIN — the query was not executed'}
        </Tag>
        <Tag>{pluralize(data.plan.nodeCount, 'node')}</Tag>
        <Tag>{data.connection.server}</Tag>
      </div>

      <div className="cards" style={{ marginTop: 'var(--s3)' }}>
        <Stat
          label="Planning time"
          value={formatMs(data.plan.planningTimeMs)}
          unit="measured by PostgreSQL"
        />
        <Stat
          label="Execution time"
          value={data.plan.analyzed ? formatMs(data.plan.executionTimeMs) : NOT_AVAILABLE}
          unit={data.plan.analyzed ? 'measured by PostgreSQL' : 'the query was not run'}
        />
        <Stat
          label="Estimated rows"
          value={formatRows(data.plan.root?.planRows ?? null)}
          unit="PostgreSQL's estimate"
        />
        <Stat
          label="Actual rows"
          value={formatRows(data.plan.root?.actualRowsTotal ?? null)}
          unit={data.plan.analyzed ? 'measured (rows x loops)' : 'needs EXPLAIN ANALYZE'}
        />
      </div>

      <div style={{ height: 420, display: 'flex', border: '1px solid var(--border)', borderRadius: 6 }}>
        <PlanGraph
          graph={graph}
          selectedId={selectedNode}
          onSelect={onSelect}
          fitKey={`pg-${data.plan.nodeCount}`}
          emptyTitle="PostgreSQL returned no plan"
          showLegend={false}
        />
      </div>

      <Note>
        The cost figures on these nodes are in <strong>PostgreSQL&apos;s</strong> cost
        units. {data.plan.costUnits}
      </Note>
    </div>
  );
}

function CompareResult({
  data,
  selectedNode,
  onSelect,
}: {
  data: CompareResponse;
  selectedNode: string | null;
  onSelect: (id: string | null) => void;
}) {
  const { comparison } = data;
  const ourGraph = physicalPlanToGraph(comparison.ourPlan, 'cmp-ours');
  const pgGraph = postgresPlanToGraph(comparison.postgresPlan, 'cmp-pg');

  return (
    <div>
      <div className="row" style={{ marginTop: 'var(--s4)' }}>
        <Tag tone={comparison.postgresExecuted ? 'warn' : 'ok'}>
          {comparison.postgresExecuted
            ? 'PostgreSQL executed the query'
            : 'Estimates only — nothing was executed'}
        </Tag>
        <Tag>statistics: {comparison.ourStatisticsSource}</Tag>
        {comparison.ourEstimatesUsedDefaults ? (
          <Tag tone="warn">some estimates fell back to defaults</Tag>
        ) : null}
        {!data.import.everyStatisticFromPostgres && !data.import.connectionFailed ? (
          <Tag tone="warn">not every statistic came from PostgreSQL</Tag>
        ) : null}
      </div>

      {!comparison.postgresAvailable ? (
        <ErrorPanel
          title="PostgreSQL could not plan this query"
          message={comparison.postgresUnavailableReason || 'No reason was reported.'}
          tone="warn"
        >
          <p style={{ margin: 'var(--s2) 0 0' }}>
            Our side is shown below regardless: analysis never needed the database.
          </p>
        </ErrorPanel>
      ) : null}

      {/* Measurements, in two separately labelled groups. Never one combined figure. */}
      <h4 className="panel__heading" style={{ marginTop: 'var(--s4)' }}>
        Measurements, kept separate
      </h4>
      <div className="cards">
        <MeasurementCard label="Our estimated cost" measurement={comparison.measurements.ourEstimatedCost} />
        <MeasurementCard
          label="PostgreSQL's estimated cost"
          measurement={comparison.measurements.postgresEstimatedCost}
        />
        <MeasurementCard label="Our estimated rows" measurement={comparison.measurements.ourEstimatedRows} />
        <MeasurementCard
          label="PostgreSQL's estimated rows"
          measurement={comparison.measurements.postgresEstimatedRows}
        />
        <MeasurementCard label="Actual rows" measurement={comparison.measurements.actualRows} />
        <MeasurementCard
          label="Execution time"
          measurement={comparison.measurements.actualExecutionTime}
        />
      </div>

      <Note>
        {comparison.unitsDisclaimer.split('\n').map((line, index) => (
          <p key={index} style={{ margin: index === 0 ? 0 : 'var(--s1) 0 0' }}>
            {line}
          </p>
        ))}
      </Note>

      {/* Our figures here and our figures on the other tabs are both ours, and they
          will not match — because they were computed from different statistics. The
          browser has no database and uses the fixture; this request ran server-side
          against the real one. Leaving that unexplained would look like a bug in the
          estimator rather than the difference it actually is. */}
      <Note>
        <p>
          <strong>Why our numbers here differ from the other tabs.</strong> The
          analysis running in your browser has no database, so it estimates from the
          built-in fixture statistics. This comparison ran server-side and estimated
          from <code>{comparison.ourStatisticsSource}</code> — the connected
          database&apos;s real statistics. Same engine, same formulas, different input
          numbers.
        </p>
      </Note>

      <h4 className="panel__heading" style={{ marginTop: 'var(--s5)' }}>
        Per-relation comparison
      </h4>
      <p className="panel__sub">
        Scans are paired after their filter, because PostgreSQL folds a filter into its
        scan node and we do not — comparing our raw scan against its filtered one would
        blame the estimator for a difference in plan shape. The ratio column is
        estimated rows ÷ actual rows, which is the one division both systems measure in
        the same unit.
      </p>

      {comparison.operators.length === 0 ? (
        <Note>No relation could be paired between the two plans.</Note>
      ) : (
        <div className="table__wrap">
          <table className="table">
            <thead>
              <tr>
                <th>Relation</th>
                <th>Ours</th>
                <th>PostgreSQL</th>
                <th className="num">Our rows</th>
                <th className="num">Its rows</th>
                <th className="num">Actual</th>
                <th className="num">Our accuracy</th>
                <th className="num">Its accuracy</th>
              </tr>
            </thead>
            <tbody>
              {comparison.operators.map((op) => (
                <tr key={`${op.relation}-${op.ourOperator}`}>
                  <td className="mono">{op.relation}</td>
                  <td>{op.ourOperator}</td>
                  <td>
                    {op.postgresOperator}
                    {op.sameOperatorKind === false ? (
                      <Tag tone="warn" title="The two planners chose different operator kinds">
                        differs
                      </Tag>
                    ) : null}
                  </td>
                  <td className="num">{formatRows(op.ourEstimatedRows?.value ?? null)}</td>
                  <td className="num">{formatRows(op.postgresEstimatedRows?.value ?? null)}</td>
                  <td className="num">{formatRows(op.postgresActualRows?.value ?? null)}</td>
                  <td className="num">
                    <RatioCell ratio={op.ourRowEstimateRatio} />
                  </td>
                  <td className="num">
                    <RatioCell ratio={op.postgresRowEstimateRatio} />
                  </td>
                </tr>
              ))}
            </tbody>
          </table>
        </div>
      )}

      <h4 className="panel__heading" style={{ marginTop: 'var(--s5)' }}>
        Both plans
      </h4>
      <div className="side-by-side">
        <section className="side-by-side__column">
          <header className="side-by-side__title">
            <span>Our physical plan</span>
            <span style={{ fontWeight: 400, fontSize: 11, color: 'var(--text-faint)' }}>
              {pluralize(comparison.ourNodeCount, 'node')}
            </span>
          </header>
          <div style={{ height: 380, display: 'flex' }}>
            <PlanGraph
              graph={ourGraph}
              selectedId={selectedNode}
              onSelect={onSelect}
              fitKey={`cmp-ours-${comparison.ourNodeCount}`}
              showLegend={false}
              emptyTitle="No plan from our engine"
            />
          </div>
        </section>
        <section className="side-by-side__column">
          <header className="side-by-side__title">
            <span>PostgreSQL&apos;s plan</span>
            <span style={{ fontWeight: 400, fontSize: 11, color: 'var(--text-faint)' }}>
              {pluralize(comparison.postgresNodeCount, 'node')}
            </span>
          </header>
          <div style={{ height: 380, display: 'flex' }}>
            <PlanGraph
              graph={pgGraph}
              selectedId={selectedNode}
              onSelect={onSelect}
              fitKey={`cmp-pg-${comparison.postgresNodeCount}`}
              showLegend={false}
              emptyTitle="PostgreSQL returned no plan"
              emptyHint={comparison.postgresUnavailableReason || undefined}
            />
          </div>
        </section>
      </div>
    </div>
  );
}

function MeasurementCard({
  label,
  measurement,
}: {
  label: string;
  measurement: Measurement | null;
}) {
  if (!measurement) {
    return <Stat label={label} value={NOT_AVAILABLE} text unit="not reported" />;
  }
  // `display` is formatted by the C++ side, so the UI and the CLI agree digit for
  // digit — and `source` travels with it, so no figure appears without its provenance.
  return (
    <Stat
      label={label}
      value={measurement.value.toLocaleString('en-US', { maximumFractionDigits: 2 })}
      unit={`${measurement.unit} · ${measurement.source}`}
    />
  );
}

function RatioCell({ ratio }: { ratio: number | null }) {
  const severity = ratioSeverity(ratio);
  const tone = severity === 'good' ? 'ok' : severity === 'fair' ? 'warn' : 'danger';
  if (severity === null) return <span style={{ color: 'var(--text-faint)' }}>—</span>;
  return <Tag tone={tone}>{formatRatio(ratio)}</Tag>;
}

function RunResult({ data }: { data: RunResponse }) {
  const { result } = data;
  return (
    <div style={{ marginTop: 'var(--s4)' }}>
      <div className="row">
        <Tag tone="ok">{pluralize(result.rowCount, 'row')}</Tag>
        <Tag>{pluralize(result.columnCount, 'column')}</Tag>
        {result.roundTripMs !== null ? (
          <Tag title={result.roundTripNote}>round trip {formatMs(result.roundTripMs)}</Tag>
        ) : null}
      </div>
      <p className="panel__sub">{result.roundTripNote}</p>

      {result.rowCount === 0 ? (
        <Note>The query returned no rows. That is an answer, not an error.</Note>
      ) : (
        <div className="table__wrap">
          <table className="table">
            <thead>
              <tr>
                {result.columns.map((column) => (
                  <th key={column.name}>
                    {column.name}
                    {column.typeName ? (
                      <div style={{ color: 'var(--text-faint)', fontWeight: 400 }}>
                        {column.typeName}
                      </div>
                    ) : null}
                  </th>
                ))}
              </tr>
            </thead>
            <tbody>
              {result.rows.map((row, rowIndex) => (
                <tr key={rowIndex}>
                  {row.map((cell, cellIndex) => (
                    <td className="mono" key={cellIndex}>
                      {/* NULL and the empty string are different values and are shown
                          differently. The server sends null for one and "" for the other. */}
                      {cell === null ? <span className="table__null">NULL</span> : cell}
                    </td>
                  ))}
                </tr>
              ))}
            </tbody>
          </table>
        </div>
      )}
    </div>
  );
}

function StatisticsResult({ data }: { data: StatisticsResponse }) {
  const report = data.import;
  return (
    <div style={{ marginTop: 'var(--s4)' }}>
      <div className="row">
        <Tag tone={report.everyStatisticFromPostgres ? 'ok' : 'warn'}>
          {report.everyStatisticFromPostgres
            ? "Every statistic came from PostgreSQL's catalog"
            : 'Some statistics fell back to built-in defaults'}
        </Tag>
        <Tag>{data.statisticsSource}</Tag>
        <Tag>{pluralize(report.tables.length, 'table')}</Tag>
      </div>

      {report.connectionFailed ? (
        <ErrorPanel
          title="The statistics import failed"
          message={report.failureMessage || 'No reason was reported.'}
          tone="warn"
        >
          <p style={{ margin: 'var(--s2) 0 0' }}>
            No statistics were imported — not partial ones. The engine falls back to its
            documented defaults and marks every affected estimate as defaulted, rather
            than presenting a default as if PostgreSQL had supplied it.
          </p>
        </ErrorPanel>
      ) : null}

      <div className="table__wrap">
        <table className="table">
          <thead>
            <tr>
              <th>Table</th>
              <th>Row count from</th>
              <th>Page count from</th>
              <th className="num">Columns with statistics</th>
              <th className="num">Without</th>
              <th>Notes</th>
            </tr>
          </thead>
          <tbody>
            {report.tables.map((table) => (
              <tr key={table.table}>
                <td className="mono">{table.table}</td>
                <td>{table.rowCountOrigin}</td>
                <td>{table.pageCountOrigin}</td>
                <td className="num">{table.columnsWithStatistics.length}</td>
                <td className="num">{table.columnsWithoutStatistics.length}</td>
                <td>
                  {table.neverAnalyzed ? (
                    <Tag
                      tone="warn"
                      title="reltuples = -1: PostgreSQL has never gathered statistics for this table. That is not the same as the table being empty."
                    >
                      never ANALYZEd
                    </Tag>
                  ) : null}
                  {!table.foundInCatalog ? <Tag tone="danger">not in the catalog</Tag> : null}
                </td>
              </tr>
            ))}
          </tbody>
        </table>
      </div>

      <Note>
        A table marked <strong>never ANALYZEd</strong> reports <code>reltuples = -1</code>,
        which PostgreSQL uses to mean &ldquo;no statistics have ever been gathered&rdquo;
        — not &ldquo;zero rows&rdquo;. Reading it as zero would collapse every estimate
        involving that table to the one-row floor, so the import treats it as unknown and
        says so here.
      </Note>
    </div>
  );
}
