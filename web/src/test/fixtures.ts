/**
 * Test fixtures.
 *
 * The analysis fixtures are **real engine output**, captured by
 * `src/test/generate-fixtures.mjs` from the same WebAssembly module the browser loads.
 * Re-run that script after any contract change; the diff is the point.
 *
 * The malformed shapes below are hand-written on purpose — they are things the engine
 * would never emit, which is exactly why they have to be constructed rather than
 * captured. They answer "what does the UI do when the response is not what it
 * expects", which is a question about the UI, not about the engine.
 */

import type {
  LogicalPlanNode,
  OptimizationEvent,
  PhysicalPlanNode,
  QueryAnalysisFailure,
  QueryAnalysisResult,
  QueryAnalysisSuccess,
} from '@engine/contract';

import aggregateJson from './fixtures/analysis-aggregate.json';
import joinJson from './fixtures/analysis-join.json';
import scanJson from './fixtures/analysis-scan.json';
import threeTableJson from './fixtures/analysis-threeTable.json';
import unknownColumnJson from './fixtures/analysis-unknownColumn.json';
import unsupportedJson from './fixtures/analysis-unsupported.json';

/**
 * The cast is the one place in the frontend where a JSON import becomes a typed value.
 * It is honest here for a reason the rest of the app cannot claim: these files were
 * produced by the engine whose contract this type describes.
 */
function asResult(value: unknown): QueryAnalysisResult {
  return value as QueryAnalysisResult;
}

function asSuccess(value: unknown): QueryAnalysisSuccess {
  const result = asResult(value);
  if (!result.success) {
    throw new Error('This fixture was expected to be a successful analysis.');
  }
  return result;
}

function asFailure(value: unknown): QueryAnalysisFailure {
  const result = asResult(value);
  if (result.success) {
    throw new Error('This fixture was expected to be a failed analysis.');
  }
  return result;
}

/** A join with two pushed filters and two pruning projections. 8 physical nodes. */
export const joinAnalysis = asSuccess(joinJson);
/** One scan under one projection. The smallest successful plan. */
export const scanAnalysis = asSuccess(scanJson);
/** GROUP BY: a blocking operator whose startup cost equals its total cost. */
export const aggregateAnalysis = asSuccess(aggregateJson);
/** Four relations, so the join-order DP has a real decision to make. */
export const threeTableAnalysis = asSuccess(threeTableJson);
/** `LEFT JOIN` — outside the frozen SQL subset. */
export const unsupportedAnalysis = asFailure(unsupportedJson);
/** An unknown column: a binder error, with a caret. */
export const unknownColumnAnalysis = asFailure(unknownColumnJson);

export const SAMPLE_SQL =
  'SELECT u.name, o.amount FROM users u JOIN orders o ON u.id = o.user_id ' +
  'WHERE u.age > 25 AND o.amount > 100';

// ------------------------------------------------------------- deliberately broken --

/**
 * A physical node with every optional field missing.
 *
 * Not something the engine emits — it always sends `cardinality` and `cost`. The UI
 * still has to survive it, because "the response is not the shape you expected" is a
 * real failure mode of any wire format and the alternative to surviving it is a white
 * screen.
 */
export const sparsePhysicalNode = {
  type: 'PhysicalSeqScan',
  id: 1,
  logicalNodeId: 1,
  logicalOperator: 'LogicalScan',
  label: 'PhysicalSeqScan [users]',
  children: [],
} as unknown as PhysicalPlanNode;

/** An operator name no build of this UI has ever heard of. */
export const unknownOperatorNode = {
  type: 'PhysicalBitmapIndexScan',
  id: 7,
  logicalNodeId: 7,
  logicalOperator: 'LogicalScan',
  label: 'PhysicalBitmapIndexScan [users using users_age_idx]',
  cardinality: { estimatedRows: 42, confidence: 'defaulted', derivation: null },
  cost: { startupCost: 1, totalCost: 2, units: 'cost units' },
  operatorOnlyCost: 1,
  costBreakdown: [],
  rejectedAlternatives: [],
  outputSchema: [],
  relations: [0],
  children: [],
} as unknown as PhysicalPlanNode;

/** A logical plan with no children array at all. */
export const childlessLogicalNode = {
  type: 'LogicalScan',
  id: 1,
  algebraOperator: 'Scan',
  label: 'LogicalScan [users]',
  outputSchema: [],
  relations: [0],
  estimates: { rows: null, startupCost: null, totalCost: null, actualRows: null, actualTimeMs: null },
} as unknown as LogicalPlanNode;

/** An event that names no node, so nothing can be highlighted from it. */
export const eventWithoutNodes = {
  sequence: 1,
  pass: 1,
  rule: 'PredicatePushdown',
  outcome: 'Blocked',
  predicate: '(u.city = o.city)',
  fromNode: null,
  toNode: null,
  affectedNodes: [],
  before: '',
  after: '',
  reason: 'The predicate references both sides of the join, so it cannot be pushed.',
  costImpact: null,
} as unknown as OptimizationEvent;

/**
 * A large plan, built by nesting a real node.
 *
 * 200 levels: deeper than anything the engine produces for a legal query, and enough
 * to catch an accidentally quadratic walk or a recursion that cannot take it.
 */
export function deepPhysicalPlan(depth = 200): PhysicalPlanNode {
  const leaf = JSON.parse(JSON.stringify(unknownOperatorNode)) as PhysicalPlanNode;
  let node: PhysicalPlanNode = leaf;
  for (let index = 0; index < depth; index += 1) {
    node = {
      ...JSON.parse(JSON.stringify(unknownOperatorNode)),
      type: 'PhysicalFilter',
      id: index + 100,
      label: `PhysicalFilter [(x > ${index})]`,
      children: [node],
    } as PhysicalPlanNode;
  }
  return node;
}

/** A wide plan: one node with many children, which a tree layout must not choke on. */
export function widePhysicalPlan(childCount = 60): PhysicalPlanNode {
  const children = Array.from({ length: childCount }, (_, index) => ({
    ...JSON.parse(JSON.stringify(unknownOperatorNode)),
    id: index + 1000,
    label: `PhysicalSeqScan [t${index}]`,
  })) as PhysicalPlanNode[];

  return {
    ...JSON.parse(JSON.stringify(unknownOperatorNode)),
    type: 'PhysicalHashJoin',
    id: 1,
    label: 'PhysicalHashJoin [INNER]',
    children,
  } as PhysicalPlanNode;
}

// ------------------------------------------------------------------ a stub engine --

import type { AnalyzeOptions, PolicyVerdict } from '@engine/contract';
import type { EngineApi } from '../engine/EngineContext';

export interface StubEngineOptions {
  /** Chooses what `analyzeQuery` returns. Defaults to the join fixture. */
  resultFor?: (sql: string) => QueryAnalysisResult;
  /** Throw instead of returning, to exercise the crash path. */
  throwOnAnalyze?: boolean;
  policy?: Partial<PolicyVerdict>;
}

/**
 * A stand-in for the WebAssembly engine.
 *
 * Component tests use this rather than loading 3 MB of WebAssembly: they are about
 * what the UI does with a result, and loading the real module would make every one of
 * them slow and would conflate two kinds of failure. The real module is loaded for
 * real in `engineLoader.test.ts` and driven end to end in a browser.
 */
export function stubEngine(options: StubEngineOptions = {}): EngineApi & {
  calls: Array<{ sql: string; options?: AnalyzeOptions }>;
} {
  const calls: Array<{ sql: string; options?: AnalyzeOptions }> = [];

  return {
    calls,
    analyzeQuery(sql: string, analyzeOptions?: AnalyzeOptions): QueryAnalysisResult {
      calls.push({ sql, options: analyzeOptions });
      if (options.throwOnAnalyze) {
        throw new Error('the engine aborted with exit code 1');
      }
      return options.resultFor ? options.resultFor(sql) : joinAnalysis;
    },
    checkPolicy(sql: string): PolicyVerdict {
      const writing = /^\s*(drop|delete|update|insert|truncate|alter|create|grant)/i.test(sql);
      return {
        allowed: !writing,
        kind: writing ? 'data modification' : 'SELECT',
        executesQuery: /explain\s+analyze/i.test(sql),
        rule: writing ? 'statement-kind' : 'allowed',
        message: writing ? 'Only read-only SELECT queries are currently supported.' : '',
        advisoryOnly:
          'This check is for editor feedback. The gate that protects the database ' +
          'runs server-side.',
        ...options.policy,
      };
    },
    info() {
      return { engineVersion: '0.8.0-test', contractVersion: 1, toolchain: 'wasi' };
    },
  };
}
