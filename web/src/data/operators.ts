/**
 * Operator metadata: which family an operator belongs to, and how to describe it.
 *
 * One table, used by the graph, the cost chart and the legend, so a colour means the
 * same thing everywhere. Unknown operators are a first-class case rather than a crash:
 * the engine may grow an operator this build of the UI has never heard of (index
 * scans and merge joins are both on the roadmap), and the honest response is a grey
 * node labelled with whatever name arrived — not an exception, and not a silent
 * mislabelling as something else.
 */

export type OperatorFamily =
  | 'scan'
  | 'filter'
  | 'project'
  | 'join'
  | 'aggregate'
  | 'sort'
  | 'limit'
  | 'unknown';

export interface OperatorMeta {
  family: OperatorFamily;
  /** Short name for a node header. */
  short: string;
  /** One sentence, for a tooltip or the details panel. */
  description: string;
}

const META: Record<string, OperatorMeta> = {
  // Physical.
  PhysicalSeqScan: {
    family: 'scan',
    short: 'Seq Scan',
    description: 'Reads every page of the table in order. No index is involved.',
  },
  PhysicalFilter: {
    family: 'filter',
    short: 'Filter',
    description:
      'Evaluates a predicate per row and discards the rows that fail it. Pipelined: ' +
      'it can emit its first row as soon as one passes.',
  },
  PhysicalProject: {
    family: 'project',
    short: 'Project',
    description: 'Computes the output columns. Pipelined, and narrows the rows above it.',
  },
  PhysicalHashJoin: {
    family: 'join',
    short: 'Hash Join',
    description:
      'Builds a hash table on one input, then probes it with the other. The build ' +
      'side must be read completely first, so the build is blocking and the probe is not.',
  },
  PhysicalNestedLoopJoin: {
    family: 'join',
    short: 'Nested Loop',
    description:
      'Scans the inner input once per outer row. Cheap to start, expensive when the ' +
      'outer side is large — the cost model charges outerRows × innerTotal for it.',
  },
  PhysicalAggregate: {
    family: 'aggregate',
    short: 'Aggregate',
    description:
      'Groups rows and computes aggregates. Blocking: nothing can be emitted until ' +
      'the last input row has been seen.',
  },
  PhysicalSort: {
    family: 'sort',
    short: 'Sort',
    description:
      'Orders the rows. Blocking, and charged n·log(n) comparisons by the cost model.',
  },
  PhysicalLimit: {
    family: 'limit',
    short: 'Limit',
    description:
      'Stops after n rows. Only saves work when everything below it is pipelined — a ' +
      'Sort or an Aggregate underneath has already done all of it.',
  },

  // Logical.
  LogicalScan: { family: 'scan', short: 'Scan', description: 'Reads a base relation.' },
  LogicalFilter: {
    family: 'filter',
    short: 'Filter',
    description: 'σ — selects the rows satisfying a predicate.',
  },
  LogicalProject: {
    family: 'project',
    short: 'Project',
    description: 'π — selects and computes columns.',
  },
  LogicalJoin: {
    family: 'join',
    short: 'Join',
    description:
      '⋈ — combines two inputs on a condition. Says nothing about *how*: the ' +
      'algorithm is a physical decision.',
  },
  LogicalAggregate: {
    family: 'aggregate',
    short: 'Aggregate',
    description: 'γ — groups and aggregates.',
  },
  LogicalSort: { family: 'sort', short: 'Sort', description: 'τ — orders the rows.' },
  LogicalLimit: { family: 'limit', short: 'Limit', description: 'Caps the row count.' },
};

/**
 * PostgreSQL node types, mapped onto the same families so its plan is coloured
 * consistently with ours. Matched on a prefix because PostgreSQL has many spellings
 * ("Index Only Scan", "HashAggregate", "Parallel Seq Scan") and a UI that only knew
 * the exact strings would grey out half of a real plan.
 */
const POSTGRES_FAMILIES: ReadonlyArray<[string, OperatorFamily]> = [
  ['Seq Scan', 'scan'],
  ['Index Only Scan', 'scan'],
  ['Index Scan', 'scan'],
  ['Bitmap Heap Scan', 'scan'],
  ['Bitmap Index Scan', 'scan'],
  ['Tid Scan', 'scan'],
  ['Subquery Scan', 'scan'],
  ['Function Scan', 'scan'],
  ['CTE Scan', 'scan'],
  ['Values Scan', 'scan'],
  ['Hash Join', 'join'],
  ['Merge Join', 'join'],
  ['Nested Loop', 'join'],
  // A Hash node is the build side of a hash join; grouping it with joins keeps the
  // two halves of one operation the same colour.
  ['Hash', 'join'],
  ['Aggregate', 'aggregate'],
  ['HashAggregate', 'aggregate'],
  ['GroupAggregate', 'aggregate'],
  ['Group', 'aggregate'],
  ['Sort', 'sort'],
  ['Incremental Sort', 'sort'],
  ['Limit', 'limit'],
  ['Result', 'project'],
  ['Materialize', 'project'],
  ['Memoize', 'project'],
  ['Gather', 'unknown'],
  ['Gather Merge', 'unknown'],
];

export function operatorMeta(type: string): OperatorMeta {
  const known = META[type];
  if (known) return known;

  return {
    family: 'unknown',
    // Whatever the engine called it. Showing the raw name is more useful than
    // "Unknown", and it is the only honest thing to show.
    short: type || 'Unknown',
    description:
      'This build of the interface does not have a description for this operator. ' +
      'The name is shown exactly as the engine reported it.',
  };
}

export function postgresFamily(nodeType: string): OperatorFamily {
  for (const [prefix, family] of POSTGRES_FAMILIES) {
    if (nodeType === prefix || nodeType.endsWith(prefix)) return family;
  }
  return 'unknown';
}

/** The CSS custom property holding this family's hue. */
export function familyColor(family: OperatorFamily): string {
  return `var(--op-${family})`;
}

/**
 * The same hue, resolved to a real colour value.
 *
 * React Flow's minimap paints into a canvas, where `var(--op-scan)` is not a colour —
 * it is an unparseable string, and the minimap came out as an empty grey box. Reading
 * the computed value off the document keeps one source of truth in the stylesheet and
 * still gives the canvas something it can paint, and it follows a theme switch because
 * it is read at render time rather than cached.
 */
export function resolvedFamilyColor(family: OperatorFamily): string {
  if (typeof window === 'undefined' || typeof getComputedStyle !== 'function') {
    return '#8b949e';
  }
  const value = getComputedStyle(document.documentElement)
    .getPropertyValue(`--op-${family}`)
    .trim();
  return value || '#8b949e';
}

export const FAMILY_LEGEND: ReadonlyArray<{ family: OperatorFamily; label: string }> = [
  { family: 'scan', label: 'Scan' },
  { family: 'filter', label: 'Filter' },
  { family: 'project', label: 'Projection' },
  { family: 'join', label: 'Join' },
  { family: 'aggregate', label: 'Aggregate' },
  { family: 'sort', label: 'Sort' },
  { family: 'limit', label: 'Limit' },
  { family: 'unknown', label: 'Other' },
];
