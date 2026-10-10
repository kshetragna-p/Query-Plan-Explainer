/**
 * The shapes the server-side database API returns.
 *
 * These mirror `core/src/json/serialize_postgres.cpp` field for field. They are
 * written by hand, like the analysis contract in `ts/src/contract.ts`, and that is the
 * same known weakness: a C++ field rename would not break a build here, it would
 * surface as an `undefined` at runtime. The mitigations are the same too — every
 * optional field is typed `| null` rather than omitted, nothing is `any`, and the
 * server tests assert on the fields the UI actually reads.
 *
 * Generating this from the serializers is listed in the milestone report as the right
 * fix and is not done here.
 */

import type { PhysicalPlanNode, StatementKind } from '@engine/contract';

/** A number that knows what it measures and who measured it. */
export interface Measurement {
  value: number;
  /** `rows`, `our cost units`, `PostgreSQL cost units`, `milliseconds`. */
  unit: string;
  /** `our estimate`, `PostgreSQL estimate`, `PostgreSQL measured`. */
  source: string;
  /** Pre-formatted, so the UI and the CLI show the same digits. */
  display: string;
  /**
   * True only for row counts. The one quantity both planners measure in the same unit,
   * and therefore the only one this UI ever puts on both sides of a division.
   */
  comparableAcrossSystems: boolean;
}

export interface DatabaseErrorPayload {
  status: string;
  /** Ours, safe to show. */
  message: string;
  sqlState: string;
  hint: string;
  /** PostgreSQL's own text. The server nulls this unless QPE_DEV_ERRORS=1. */
  databaseMessage: string | null;
}

export interface PolicyVerdictPayload {
  allowed: boolean;
  kind: StatementKind | string;
  executesQuery: boolean;
  rule: string;
  message: string;
}

export interface ConnectionInfo {
  /** Host, port, database and user. Never a password. */
  describe: string;
  server: string;
  connected: boolean;
  statementTimeoutMs: number;
  readOnlySession: boolean;
}

export interface SchemaInfo {
  ok: boolean;
  source: string;
  error: string;
  tables: string[];
  unmappedColumns: string[];
}

export interface ResultColumn {
  name: string;
  typeName: string;
}

/** A cell. `null` is SQL NULL; `''` is the empty string. The two are different. */
export type ResultCell = string | null;

export interface QueryResultPayload {
  columns: ResultColumn[];
  rows: ResultCell[][];
  rowCount: number;
  columnCount: number;
  affectedRows: number | null;
  roundTripMs: number | null;
  roundTripNote: string;
}

export interface PostgresPlanNodePayload {
  nodeType: string;
  label: string;
  parentRelationship?: string;
  joinType?: string;
  strategy?: string;
  relationName?: string;
  alias?: string;
  indexName?: string;
  filter?: string;
  joinFilter?: string;
  hashCondition?: string;
  indexCondition?: string;
  recheckCondition?: string;

  startupCost: number | null;
  totalCost: number | null;
  planRows: number | null;
  planWidth: number | null;

  actualStartupTimeMs: number | null;
  actualTotalTimeMs: number | null;
  /** PostgreSQL reports rows PER LOOP. */
  actualRowsPerLoop: number | null;
  actualLoops: number | null;
  /** rows × loops, computed in C++ so the UI cannot get the multiplication wrong. */
  actualRowsTotal: number | null;

  workersPlanned: number | null;
  workersLaunched: number | null;
  parallelAware: boolean | null;
  sharedHitBlocks: number | null;
  sharedReadBlocks: number | null;
  sortKeys?: string[];
  groupKeys?: string[];

  children: PostgresPlanNodePayload[];
}

export interface PostgresPlanPayload {
  root: PostgresPlanNodePayload | null;
  planningTimeMs: number | null;
  executionTimeMs: number | null;
  /** Whether the database actually ran the query. */
  analyzed: boolean;
  nodeCount: number;
  costUnits: string;
}

export interface StatisticsTableReport {
  table: string;
  foundInCatalog: boolean;
  rowCountOrigin: string;
  pageCountOrigin: string;
  /** `reltuples == -1`: no statistics have ever been gathered. Not an empty table. */
  neverAnalyzed: boolean;
  columnsWithStatistics: string[];
  columnsWithoutStatistics: string[];
}

export interface StatisticsImportPayload {
  tables: StatisticsTableReport[];
  anyFallback: boolean;
  connectionFailed: boolean;
  failureMessage: string;
  everyStatisticFromPostgres: boolean;
}

export interface ColumnStatisticsPayload {
  distinctValues?: number | null;
  nullFraction?: number | null;
  minimum?: number | null;
  maximum?: number | null;
  averageWidth?: number | null;
}

export interface TableStatisticsPayload {
  rowCount?: number | null;
  pageCount?: number | null;
  columns?: Record<string, ColumnStatisticsPayload>;
}

export interface StatisticsPayload {
  tables?: Record<string, TableStatisticsPayload>;
}

export interface OperatorComparisonPayload {
  relation: string;
  ourOperator: string;
  postgresOperator: string;
  sameOperatorKind: boolean | null;
  ourEstimatedRows: Measurement | null;
  postgresEstimatedRows: Measurement | null;
  postgresActualRows: Measurement | null;
  ourEstimatedCost: Measurement | null;
  postgresEstimatedCost: Measurement | null;
  postgresActualTime: Measurement | null;
  /** Estimated rows ÷ actual rows. 1.0 is perfect; 10 overestimates tenfold. */
  ourRowEstimateRatio: number | null;
  postgresRowEstimateRatio: number | null;
}

export interface PlanComparisonPayload {
  sql: string;
  /** Our plan, in the same shape the analysis path emits, so one component draws both. */
  ourPlan: PhysicalPlanNode | null;
  postgresPlan: PostgresPlanNodePayload | null;
  ourNodeCount: number;
  postgresNodeCount: number;
  measurements: {
    ourEstimatedCost: Measurement | null;
    postgresEstimatedCost: Measurement | null;
    ourEstimatedRows: Measurement | null;
    postgresEstimatedRows: Measurement | null;
    actualRows: Measurement | null;
    actualExecutionTime: Measurement | null;
    postgresPlanningTime: Measurement | null;
  };
  operators: OperatorComparisonPayload[];
  postgresExecuted: boolean;
  ourEstimatesUsedDefaults: boolean;
  ourStatisticsSource: string;
  postgresUnavailableReason: string;
  postgresAvailable: boolean;
  unitsDisclaimer: string;
}

// -------------------------------------------------------------- the response union --

/** Fields every successful database response carries. */
interface DatabaseEnvelope {
  ok: true;
  command: string;
  connection: ConnectionInfo;
  schema: SchemaInfo;
  policy?: PolicyVerdictPayload;
}

export interface HealthResponse {
  ok: true;
  stage: 'health';
  engine: string;
  binaryPresent: boolean;
  databaseConfigured: boolean;
  executionRequiresAcknowledgement: boolean;
}

export interface StatusResponse extends DatabaseEnvelope {
  result: QueryResultPayload;
}

export interface RunResponse extends DatabaseEnvelope {
  result: QueryResultPayload;
}

export interface ExplainResponse extends DatabaseEnvelope {
  plan: PostgresPlanPayload;
  executed: boolean;
}

export interface StatisticsResponse extends DatabaseEnvelope {
  import: StatisticsImportPayload;
  statistics: StatisticsPayload;
  statisticsSource: string;
}

export interface CompareResponse extends DatabaseEnvelope {
  comparison: PlanComparisonPayload;
  import: StatisticsImportPayload;
  optimization: { passes: number; rulesApplied: string[]; eventCount: number };
  postgresPlanError: DatabaseErrorPayload | null;
}

/**
 * Anything that did not work.
 *
 * `stage` says *where* it stopped, which is what lets the UI respond differently to
 * "the gate refused your SQL" (expected, explain it) and "the server is not running"
 * (actionable, tell them the command).
 */
export interface FailureResponse {
  ok: false;
  stage:
    | 'policy'
    | 'connect'
    | 'query'
    | 'explain'
    | 'our-engine'
    | 'configuration'
    | 'build'
    | 'adapter'
    | 'arguments'
    | 'acknowledgement'
    | 'request'
    | 'timeout'
    | 'server'
    | 'network';
  message: string;
  error: DatabaseErrorPayload | null;
  policy?: PolicyVerdictPayload;
}

export type DatabaseResponse<T> = T | FailureResponse;

/** The discriminant, as a function, so call sites read as a narrowing check. */
export function isFailure<T extends { ok: true }>(
  response: DatabaseResponse<T>,
): response is FailureResponse {
  return response.ok === false;
}
