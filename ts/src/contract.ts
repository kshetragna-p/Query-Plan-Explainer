/**
 * The serialized data contract between the C++ engine and any frontend.
 *
 * ### What this file is
 *
 * The *whole* interface. A frontend depends on these types and on nothing else about
 * the engine — not a class, not a method, not a pointer. The engine's internal C++
 * types can be renamed, split or rewritten and this file is unaffected unless the
 * JSON changes shape.
 *
 * It is hand-written rather than generated. Generating it from the C++ would couple
 * the two again in a different direction: a field would appear in the contract because
 * a member exists, not because the frontend needs it. Writing it by hand keeps the
 * contract a deliberate decision about what is published.
 *
 * ### Versioning
 *
 * `contractVersion` is bumped only when a field **changes meaning or disappears**.
 * Adding a field does not bump it, so a new engine works with an old frontend and an
 * old engine works with a new frontend that treats unknown fields as optional. Every
 * genuinely optional field below is marked `?` for exactly that reason.
 *
 * ### Units, stated in the types
 *
 * Cost figures are in the engine's own **cost units**: not milliseconds, not I/O
 * operations, and not comparable with PostgreSQL's cost numbers. That is a property of
 * the data, so it is documented on the fields rather than only in prose — see
 * `CostSummary.costUnits`, which the engine sends as a literal string so it survives
 * into any UI that renders the object.
 */

/** Bumped only on a breaking change. */
export const SUPPORTED_CONTRACT_VERSION = 1;

// ---------------------------------------------------------------------- errors --

/**
 * Error categories. A closed set, so a `switch` over it can be exhaustive — which is
 * why it is a union of literals rather than `string`.
 */
export type ApiErrorType =
  | 'ParseError'         // the lexer or parser could not read the SQL
  | 'SemanticError'      // valid SQL, but an unknown column or a type mismatch
  | 'UnsupportedQuery'   // valid SQL outside the frozen subset, or refused by policy
  | 'OptimizationError'  // a rule produced an invalid plan
  | 'DatabaseError'      // the database layer failed (never from analysis alone)
  | 'InternalError';     // a bug in the engine

export interface ApiError {
  type: ApiErrorType;
  /** Safe to display. Never a raw C++ or database message. */
  message: string;
  /** 1-based. Null when the error is not tied to a position. */
  line: number | null;
  column: number | null;
  offset?: number;
  /** Length of the offending span, for underlining. */
  length?: number;
  expected?: string;
  found?: string;
  hint?: string;
}

/** One diagnostic. An analysis can fail with several; `error` is the first. */
export interface Diagnostic {
  stage: 'lexer' | 'parser' | 'binder' | 'planner' | 'optimizer' | 'statistics';
  type: ApiErrorType;
  message: string;
  line: number;
  column: number;
  offset: number;
  length: number;
  expected?: string;
  found?: string;
  hint?: string;
  /** The message with a caret under the span, ready to show in a monospace block. */
  rendered: string;
}

// ------------------------------------------------------------------ expressions --

export type BoundExpressionType =
  | 'Literal' | 'ColumnRef' | 'BinaryExpression' | 'UnaryExpression'
  | 'FunctionCall' | 'Aggregate';

export interface SourceLocation {
  line: number;
  column: number;
  offset: number;
  length: number;
}

export interface BoundExpression {
  type: BoundExpressionType;
  dataType: string;
  /** Human-readable infix form, e.g. `(u.age > 25)`. */
  display: string;
  /** Relation ids this expression references. */
  relations: number[];
  location?: SourceLocation;

  // ColumnRef
  relation?: number;
  columnIndex?: number;
  column?: string;
  qualifier?: string;

  // BinaryExpression / UnaryExpression
  operator?: string;
  symbol?: string;
  left?: BoundExpression;
  right?: BoundExpression;
  operand?: BoundExpression;

  // Literal
  literalType?: string;
  value?: string | number | boolean | null;

  // FunctionCall / Aggregate
  functionName?: string;
  aggregate?: string;
  countStar?: boolean;
  arguments?: BoundExpression[];
}

export interface SchemaColumn {
  name: string;
  displayName: string;
  qualifier: string;
  type: string;
  nullable: boolean;
  derived: boolean;
  relation: number;
  columnIndex: number;
}

// ------------------------------------------------------------------ plan nodes --

export type LogicalOperator =
  | 'LogicalScan' | 'LogicalFilter' | 'LogicalProject' | 'LogicalJoin'
  | 'LogicalAggregate' | 'LogicalSort' | 'LogicalLimit';

/** Estimates on a logical node. Every field may be absent — see `PlanEstimates`. */
export interface PlanEstimates {
  rows: number | null;
  startupCost: number | null;
  totalCost: number | null;
  /** Populated only from EXPLAIN ANALYZE, which the analysis path never runs. */
  actualRows: number | null;
  actualTimeMs: number | null;
}

export interface LogicalPlanNode {
  type: LogicalOperator;
  id: number;
  algebraOperator: string;
  label: string;
  outputSchema: SchemaColumn[];
  relations: number[];
  estimates: PlanEstimates;
  children: LogicalPlanNode[];

  // Operator-specific, present only where meaningful.
  table?: string;
  alias?: string;
  predicate?: BoundExpression | null;
  joinType?: string;
  projections?: BoundExpression[];
  outputNames?: string[];
  groupingKeys?: BoundExpression[];
  aggregates?: BoundExpression[];
  sortKeys?: unknown[];
  limit?: number;
}

export type PhysicalOperator =
  | 'PhysicalSeqScan' | 'PhysicalFilter' | 'PhysicalProject'
  | 'PhysicalNestedLoopJoin' | 'PhysicalHashJoin'
  | 'PhysicalAggregate' | 'PhysicalSort' | 'PhysicalLimit';

/**
 * How much of an estimate rests on real statistics.
 *
 * A UI should render `defaulted` differently from `from statistics`: the numbers look
 * identical and mean very different things.
 */
export type EstimateConfidence = 'from statistics' | 'partially defaulted' | 'defaulted';

export interface Cardinality {
  estimatedRows: number;
  confidence: EstimateConfidence;
  /** How the figure was arrived at, e.g. `100000 rows x 0.89 selectivity = 89375`. */
  derivation: string | null;
}

export interface Cost {
  startupCost: number;
  totalCost: number;
  /** A literal reminder, sent on every cost object so a single rendered node keeps it. */
  units: string;
}

export interface CostComponent {
  label: string;
  value: number;
  /** The arithmetic, e.g. `1000 pages x 1 per page`. */
  formula: string;
}

/** A physical operator that was generated, costed and not chosen. */
export interface RejectedAlternative {
  type: PhysicalOperator;
  cost: Cost;
  reason: string;
}

export interface PhysicalPlanNode {
  type: PhysicalOperator;
  id: number;
  /** The logical node this implements, for lining the two plans up. */
  logicalNodeId: number;
  logicalOperator: LogicalOperator;
  label: string;
  cardinality: Cardinality;
  cost: Cost;
  /** Cost of this operator alone: cumulative minus the children's. */
  operatorOnlyCost: number;
  costBreakdown: CostComponent[];
  rejectedAlternatives: RejectedAlternative[];
  outputSchema: SchemaColumn[];
  relations: number[];
  children: PhysicalPlanNode[];

  table?: string;
  alias?: string;
  pageCount?: number | null;
  predicate?: BoundExpression | null;
  condition?: BoundExpression | null;
  joinType?: string;
  /** Hash join: which input the hash table is built on. */
  buildSide?: 'left' | 'right';
  /** Nested loop: which input drives the loop. */
  outerSide?: 'left' | 'right';
  projections?: BoundExpression[];
  outputNames?: string[];
  groupingKeys?: BoundExpression[];
  aggregates?: BoundExpression[];
  sortKeys?: unknown[];
  limit?: number;
}

// ----------------------------------------------------------- optimization events --

export type EventOutcome =
  | 'Pushed' | 'MergedIntoJoin' | 'FiltersMerged' | 'ColumnsPruned'
  | 'JoinReordered' | 'PhysicalOperatorSelected' | 'Blocked';

export interface CostDelta {
  rowsBefore: number | null;
  rowsAfter: number | null;
  /** For operator selection: the cost of the alternative NOT taken. */
  costBefore: number | null;
  costAfter: number | null;
}

/**
 * One explained transformation.
 *
 * `reason` is composed by the engine from the structural facts of the rewrite, so it is
 * safe to display verbatim and does not need the frontend to reconstruct an
 * explanation from the fields.
 */
export interface OptimizationEvent {
  sequence: number;
  pass: number;
  rule: string;
  outcome: EventOutcome;
  predicate: string | null;
  fromNode: number;
  toNode: number;
  affectedNodes: number[];
  before: string;
  after: string;
  reason: string;
  costImpact: CostDelta | null;
}

/**
 * Aggregate facts about an optimization run.
 *
 * Nested under `summary` rather than flattened onto `OptimizationResult`, because that
 * is the shape the engine has emitted since Milestone 4 and the frontend contract
 * follows the wire format rather than the other way round. (An earlier draft of this
 * file flattened them from memory; the WebAssembly smoke test caught the mismatch,
 * which is exactly what it is for.)
 */
export interface OptimizationSummary {
  passes: number;
  reachedFixpoint: boolean;
  rulesApplied: string[];

  /** Event counts by outcome, for a timeline header. */
  pushed: number;
  mergedIntoJoin: number;
  filtersMerged: number;
  columnsPruned: number;
  joinsReordered: number;
  blocked: number;

  /** True when a rule produced an invalid plan and the original was kept. */
  fellBack: boolean;
  /** Empty unless the optimizer has a bug. Populated whenever `fellBack` is true. */
  validationErrors: string[];

  costEstimator: string;
  /** False for the placeholder estimator, true for the statistics-backed one. */
  costEstimatesAreReal: boolean;
}

export interface OptimizationResult {
  originalPlan: LogicalPlanNode;
  optimizedPlan: LogicalPlanNode;
  events: OptimizationEvent[];
  summary: OptimizationSummary;
  /** Join-enumeration detail; empty unless `includeEnumerationTrace` was requested. */
  trace: string[];
}

// ------------------------------------------------------------------- summaries --

export interface CostSummary {
  estimatedRows: number;
  estimatedTotalCost: number;
  estimatedStartupCost: number;
  confidence: EstimateConfidence;
  /** True when any estimate rested on a default rather than a supplied statistic. */
  anyDefaultedEstimate: boolean;
  statisticsSource: string;
  /** True when the built-in fixture statistics were used — NOT the user's database. */
  usingSampleStatistics: boolean;
  costUnits: string;
  logicalNodeCount: number;
  physicalNodeCount: number;
}

export interface RelationalAlgebra {
  /** One-line notation, e.g. `π_{u.name}(σ_{u.age > 25}(users))`. */
  notation: string;
  /** Indented tree form. */
  tree: string;
  expression: unknown;
}

export type StatementKind =
  | 'SELECT' | 'EXPLAIN' | 'SHOW' | 'data modification' | 'schema modification'
  | 'permission change' | 'transaction or session control'
  | 'unrecognised statement' | 'empty';

// --------------------------------------------------------------- the top level --

export interface QueryAnalysisFailure {
  success: false;
  contractVersion: number;
  engineVersion: string;
  sql: string;
  error: ApiError;
  diagnostics?: Diagnostic[];
  statementKind?: StatementKind;
}

export interface QueryAnalysisSuccess {
  success: true;
  contractVersion: number;
  engineVersion: string;
  sql: string;
  statementKind: StatementKind;
  /** True for EXPLAIN ANALYZE, which would execute the query if run. */
  executesQuery: boolean;

  /** Present only when `includeTokens` was requested. */
  tokens?: unknown[];
  ast: unknown;
  relationalAlgebra?: RelationalAlgebra;
  logicalPlan: LogicalPlanNode;
  optimization: OptimizationResult;
  optimizedPlan: LogicalPlanNode;
  physicalPlan: PhysicalPlanNode;
  physicalOperatorSelection: OptimizationEvent[];
  costSummary: CostSummary;
  /** Non-fatal caveats the user should see, e.g. fixture statistics were used. */
  warnings: string[];
}

/**
 * The result of `analyzeQuery`.
 *
 * A discriminated union on `success`, so `if (result.success)` narrows the type and the
 * compiler enforces that the error case is handled. This is the reason the contract is
 * not `any`: the one thing a frontend must never do is read `result.physicalPlan`
 * without checking whether the analysis succeeded.
 */
export type QueryAnalysisResult = QueryAnalysisSuccess | QueryAnalysisFailure;

/** The advisory read-only verdict from `checkPolicy`. */
export interface PolicyVerdict {
  allowed: boolean;
  kind: StatementKind;
  /** True for EXPLAIN ANALYZE. */
  executesQuery: boolean;
  rule: string;
  message: string;
  /** States that this check is for editor feedback, not security. */
  advisoryOnly: string;
}

export interface AnalyzeOptions {
  includeTokens?: boolean;
  includeRelationalAlgebra?: boolean;
  includeEnumerationTrace?: boolean;
  includeCostBreakdown?: boolean;
  pretty?: boolean;
}
