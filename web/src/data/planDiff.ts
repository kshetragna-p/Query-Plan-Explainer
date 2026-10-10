/**
 * Comparing the original logical plan with the optimized one.
 *
 * ### How two nodes are matched, and why that is defensible
 *
 * By `LogicalPlanNode.id`, which the engine keeps stable across a rewrite. That is a
 * fact about this engine, not an assumption: for the predicate-pushdown sample the
 * original plan is
 *
 *     5 LogicalProject
 *       4 LogicalFilter
 *         3 LogicalJoin
 *           1 LogicalScan(users)
 *           2 LogicalScan(orders)
 *
 * and the optimized plan is
 *
 *     5 LogicalProject
 *       3 LogicalJoin
 *         7 LogicalProject      <- new, from column pruning
 *           4 LogicalFilter     <- the SAME node, now below the join
 *             1 LogicalScan(users)
 *         8 LogicalProject      <- new
 *           6 LogicalFilter     <- new: the conjunct that went to the other side
 *             2 LogicalScan(orders)
 *
 * Nodes 1, 2, 3, 4 and 5 are the same nodes in both trees. So "node 4 moved from above
 * the join to below it" is something the plans *say*, not something inferred from two
 * nodes being drawn at a similar place on screen — which is the comparison the brief
 * explicitly warns against.
 *
 * ### The limitation, stated rather than hidden
 *
 * A predicate that is **split** across both join inputs shows up as one node that
 * moved (4) and one node that was added (6), because that is literally what the plans
 * contain. It is accurate, and it does not convey "this filter was split in two". The
 * optimization timeline does convey that, through the engine's own event for the
 * rewrite, which is why the comparison view links to it rather than trying to
 * reconstruct the sentence here.
 *
 * Identity is also only as good as the id. If a future rule rebuilt a subtree with
 * fresh ids, those nodes would read as removed-and-added — a less informative diff,
 * but never a wrong one. There is no fallback to positional matching, because a
 * positional match is a claim this module is not entitled to make.
 */

import type { LogicalPlanNode, OptimizationEvent } from '@engine/contract';

export type NodeChange = 'unchanged' | 'moved' | 'added' | 'removed';

export interface DiffedNode {
  node: LogicalPlanNode;
  depth: number;
  change: NodeChange;
  /** Plain-language reason, shown beside the node. Empty for `unchanged`. */
  note: string;
}

export interface PlanDiff {
  original: DiffedNode[];
  optimized: DiffedNode[];
  counts: Record<NodeChange, number>;
  /** True when the optimizer changed nothing at all. */
  identical: boolean;
}

interface Indexed {
  node: LogicalPlanNode;
  depth: number;
  parentId: number | null;
}

function flatten(
  node: LogicalPlanNode | null | undefined,
  depth = 0,
  parentId: number | null = null,
  out: Indexed[] = [],
): Indexed[] {
  if (!node) return out;
  out.push({ node, depth, parentId });
  for (const child of node.children ?? []) {
    flatten(child, depth + 1, typeof node.id === 'number' ? node.id : null, out);
  }
  return out;
}

function byId(nodes: Indexed[]): Map<number, Indexed> {
  const map = new Map<number, Indexed>();
  for (const entry of nodes) {
    if (typeof entry.node.id === 'number') map.set(entry.node.id, entry);
  }
  return map;
}

/** Which rule touched a node, from the engine's own events. Never invented. */
function rulesByNode(events: readonly OptimizationEvent[]): Map<number, Set<string>> {
  const map = new Map<number, Set<string>>();
  const add = (id: number | null | undefined, rule: string) => {
    if (typeof id !== 'number') return;
    const set = map.get(id) ?? new Set<string>();
    set.add(rule);
    map.set(id, set);
  };

  for (const event of events) {
    add(event.fromNode, event.rule);
    add(event.toNode, event.rule);
    for (const node of event.affectedNodes ?? []) add(node, event.rule);
  }
  return map;
}

export function diffPlans(
  original: LogicalPlanNode | null | undefined,
  optimized: LogicalPlanNode | null | undefined,
  events: readonly OptimizationEvent[] = [],
): PlanDiff {
  const originalNodes = flatten(original);
  const optimizedNodes = flatten(optimized);
  const originalById = byId(originalNodes);
  const optimizedById = byId(optimizedNodes);
  const rules = rulesByNode(events);

  const counts: Record<NodeChange, number> = {
    unchanged: 0,
    moved: 0,
    added: 0,
    removed: 0,
  };

  const describe = (id: number | null, fallback: string): string => {
    if (id === null) return fallback;
    const touched = rules.get(id);
    if (!touched || touched.size === 0) return fallback;
    return `${fallback} (${[...touched].join(', ')})`;
  };

  const optimizedDiff: DiffedNode[] = optimizedNodes.map((entry) => {
    const id = typeof entry.node.id === 'number' ? entry.node.id : null;
    if (id === null) {
      // No id means no basis for a claim either way.
      counts.unchanged += 1;
      return { node: entry.node, depth: entry.depth, change: 'unchanged', note: '' };
    }

    const before = originalById.get(id);
    if (!before) {
      counts.added += 1;
      return {
        node: entry.node,
        depth: entry.depth,
        change: 'added',
        note: describe(id, 'Added by the optimizer'),
      };
    }

    // Same node, different parent: it moved. The parent id is the structural fact that
    // makes this a statement about the plan rather than about the drawing.
    if (before.parentId !== entry.parentId) {
      counts.moved += 1;
      return {
        node: entry.node,
        depth: entry.depth,
        change: 'moved',
        note: describe(id, 'Moved'),
      };
    }

    counts.unchanged += 1;
    return { node: entry.node, depth: entry.depth, change: 'unchanged', note: '' };
  });

  const originalDiff: DiffedNode[] = originalNodes.map((entry) => {
    const id = typeof entry.node.id === 'number' ? entry.node.id : null;
    if (id === null) {
      return { node: entry.node, depth: entry.depth, change: 'unchanged', note: '' };
    }
    const after = optimizedById.get(id);
    if (!after) {
      counts.removed += 1;
      return {
        node: entry.node,
        depth: entry.depth,
        change: 'removed',
        note: describe(id, 'Not present in the optimized plan'),
      };
    }
    if (after.parentId !== entry.parentId) {
      return {
        node: entry.node,
        depth: entry.depth,
        change: 'moved',
        note: describe(id, 'Moved'),
      };
    }
    return { node: entry.node, depth: entry.depth, change: 'unchanged', note: '' };
  });

  return {
    original: originalDiff,
    optimized: optimizedDiff,
    counts,
    identical: counts.added === 0 && counts.removed === 0 && counts.moved === 0,
  };
}

/** `└── `-style indentation, matching the engine's own tree printers. */
export function treeIndent(depth: number): string {
  if (depth === 0) return '';
  return `${'    '.repeat(depth - 1)}└── `;
}
