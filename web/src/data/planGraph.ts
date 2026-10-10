/**
 * Turning a plan tree into a laid-out graph.
 *
 * ### The correctness rule this file exists to keep
 *
 * Every node and every edge here is derived from the plan JSON the engine produced.
 * There is no sample graph, no placeholder tree and no hand-written example anywhere in
 * this module. If the engine returns a two-node plan, the graph has two nodes.
 *
 * ### Why dagre rather than our own layout
 *
 * A plan is a tree, and laying out a tree is a solved problem. Dagre does
 * rank-assignment and node ordering, React Flow does zoom, pan, fit-view, selection
 * and edge rendering. Writing either by hand would be a worse version of something the
 * libraries already do — and the brief says not to implement graph algorithms a
 * library already supports.
 *
 * ### Why the tree is drawn bottom-up
 *
 * `direction: 'BT'`. Data flows from the scans at the leaves up to the root operator,
 * and every plan printer in this project — and every database textbook — draws it that
 * way. An arrow therefore points in the direction rows actually travel.
 */

import dagre from '@dagrejs/dagre';
import type { Edge, Node } from '@xyflow/react';

import type { LogicalPlanNode, PhysicalPlanNode } from '@engine/contract';

import { operatorMeta, postgresFamily, type OperatorFamily } from './operators';
import type { PostgresPlanNodePayload } from '../api/types';

/** Fixed node box. The CSS sets the same width; dagre needs it as a number. */
export const NODE_WIDTH = 240;
export const NODE_HEIGHT = 96;

/** What a rendered plan node needs to know about itself. */
export interface PlanNodeData extends Record<string, unknown> {
  /** Stable identity *within the plan*, used for selection and event highlighting. */
  planId: number | null;
  operator: string;
  family: OperatorFamily;
  short: string;
  /** The operator's own line of detail: a table, a predicate, a join condition. */
  detail: string | null;
  rows: number | null;
  totalCost: number | null;
  startupCost: number | null;
  /** `from statistics` / `partially defaulted` / `defaulted`, when known. */
  confidence: string | null;
  /** The logical node this physical node implements, when the plan is physical. */
  logicalNodeId: number | null;
  /** Children's plan ids, for parent/child highlighting. */
  childPlanIds: number[];
  parentPlanId: number | null;
  /** Set for PostgreSQL nodes: measurements rather than estimates. */
  actualRows: number | null;
  actualTimeMs: number | null;
  side: 'ours' | 'postgres';
}

export type PlanFlowNode = Node<PlanNodeData>;

export interface PlanGraph {
  nodes: PlanFlowNode[];
  edges: Edge[];
}

/** An empty graph. Returned for a null plan rather than throwing. */
export const EMPTY_GRAPH: PlanGraph = { nodes: [], edges: [] };

// ----------------------------------------------------------------- detail strings --

/**
 * The one line of detail under the operator name.
 *
 * Reads only fields the contract marks as operator-specific and optional, and returns
 * null when there is nothing to say — a Project with no expression list is not a
 * Project with an empty one.
 */
function physicalDetail(node: PhysicalPlanNode): string | null {
  switch (node.type) {
    case 'PhysicalSeqScan':
      return node.alias && node.alias !== node.table
        ? `${node.table ?? '?'} AS ${node.alias}`
        : (node.table ?? null);
    case 'PhysicalFilter':
      return node.label.replace(/^PhysicalFilter\s*/, '') || null;
    case 'PhysicalHashJoin':
    case 'PhysicalNestedLoopJoin': {
      // The label already carries the condition and the build/outer side, composed by
      // the engine. Re-deriving it here would be a second implementation of the same
      // sentence, and the two would drift.
      const label = node.label.replace(/^Physical(HashJoin|NestedLoopJoin)\s*/, '');
      return label || (node.joinType ?? null);
    }
    case 'PhysicalProject':
      return node.outputNames && node.outputNames.length > 0
        ? node.outputNames.join(', ')
        : null;
    case 'PhysicalAggregate':
      return node.label.replace(/^PhysicalAggregate\s*/, '') || null;
    case 'PhysicalSort':
      return node.label.replace(/^PhysicalSort\s*/, '') || null;
    case 'PhysicalLimit':
      return typeof node.limit === 'number' ? `LIMIT ${node.limit}` : null;
    default:
      // An operator this build does not know. The engine's own label is the best
      // available description, and it is always present.
      return node.label || null;
  }
}

function logicalDetail(node: LogicalPlanNode): string | null {
  if (node.type === 'LogicalScan') {
    return node.alias && node.alias !== node.table
      ? `${node.table ?? '?'} AS ${node.alias}`
      : (node.table ?? null);
  }
  const stripped = node.label.replace(/^Logical[A-Za-z]+\s*/, '');
  return stripped || null;
}

// --------------------------------------------------------------------- collection --

interface Collected {
  nodes: PlanFlowNode[];
  edges: Edge[];
}

/**
 * Walk a plan, emitting one graph node per plan node.
 *
 * The React Flow id is `${prefix}-${index}` from a walk counter rather than the plan's
 * own id, because a graph id must be unique within the canvas and two plans (ours and
 * PostgreSQL's, or original and optimized) can be on screen at once with overlapping
 * plan ids. The plan's own id travels in `data.planId`, which is what selection and
 * event highlighting use.
 */
function collectPhysical(
  node: PhysicalPlanNode,
  prefix: string,
  counter: { next: number },
  parentFlowId: string | null,
  parentPlanId: number | null,
  out: Collected,
): string {
  const flowId = `${prefix}-${counter.next++}`;
  const meta = operatorMeta(node.type);

  // Children first, so a parent knows its children's plan ids.
  const childFlowIds: string[] = [];
  const childPlanIds: number[] = [];
  for (const child of node.children ?? []) {
    childFlowIds.push(
      collectPhysical(child, prefix, counter, flowId, node.id ?? null, out),
    );
    if (typeof child.id === 'number') childPlanIds.push(child.id);
  }

  out.nodes.push({
    id: flowId,
    type: 'planNode',
    position: { x: 0, y: 0 }, // dagre assigns the real one
    data: {
      planId: typeof node.id === 'number' ? node.id : null,
      operator: node.type,
      family: meta.family,
      short: meta.short,
      detail: physicalDetail(node),
      rows: node.cardinality?.estimatedRows ?? null,
      totalCost: node.cost?.totalCost ?? null,
      startupCost: node.cost?.startupCost ?? null,
      confidence: node.cardinality?.confidence ?? null,
      logicalNodeId: typeof node.logicalNodeId === 'number' ? node.logicalNodeId : null,
      childPlanIds,
      parentPlanId,
      actualRows: null,
      actualTimeMs: null,
      side: 'ours',
    },
  });

  // Edges point child → parent: the direction rows flow.
  for (const childId of childFlowIds) {
    out.edges.push({
      id: `${childId}->${flowId}`,
      source: childId,
      target: flowId,
      animated: false,
    });
  }
  if (parentFlowId === null) {
    // Nothing to do; the root has no outgoing edge. Kept explicit so the reader can
    // see the root case was considered rather than forgotten.
  }
  return flowId;
}

function collectLogical(
  node: LogicalPlanNode,
  prefix: string,
  counter: { next: number },
  parentPlanId: number | null,
  out: Collected,
): string {
  const flowId = `${prefix}-${counter.next++}`;
  const meta = operatorMeta(node.type);

  const childFlowIds: string[] = [];
  const childPlanIds: number[] = [];
  for (const child of node.children ?? []) {
    childFlowIds.push(collectLogical(child, prefix, counter, node.id ?? null, out));
    if (typeof child.id === 'number') childPlanIds.push(child.id);
  }

  out.nodes.push({
    id: flowId,
    type: 'planNode',
    position: { x: 0, y: 0 },
    data: {
      planId: typeof node.id === 'number' ? node.id : null,
      operator: node.type,
      family: meta.family,
      short: meta.short,
      detail: logicalDetail(node),
      rows: node.estimates?.rows ?? null,
      totalCost: node.estimates?.totalCost ?? null,
      startupCost: node.estimates?.startupCost ?? null,
      confidence: null,
      logicalNodeId: null,
      childPlanIds,
      parentPlanId,
      actualRows: node.estimates?.actualRows ?? null,
      actualTimeMs: node.estimates?.actualTimeMs ?? null,
      side: 'ours',
    },
  });

  for (const childId of childFlowIds) {
    out.edges.push({ id: `${childId}->${flowId}`, source: childId, target: flowId });
  }
  return flowId;
}

function collectPostgres(
  node: PostgresPlanNodePayload,
  prefix: string,
  counter: { next: number },
  out: Collected,
): string {
  const flowId = `${prefix}-${counter.next++}`;

  const childFlowIds: string[] = [];
  for (const child of node.children ?? []) {
    childFlowIds.push(collectPostgres(child, prefix, counter, out));
  }

  // PostgreSQL's own detail line: a relation, an index, a condition. First one set.
  const detail =
    node.relationName && node.alias && node.alias !== node.relationName
      ? `${node.relationName} AS ${node.alias}`
      : (node.relationName ??
        node.indexName ??
        node.hashCondition ??
        node.indexCondition ??
        node.filter ??
        node.joinFilter ??
        null);

  out.nodes.push({
    id: flowId,
    type: 'planNode',
    position: { x: 0, y: 0 },
    data: {
      planId: null, // PostgreSQL does not number its nodes
      operator: node.nodeType,
      family: postgresFamily(node.nodeType),
      short: node.nodeType,
      detail: detail ?? null,
      rows: node.planRows,
      totalCost: node.totalCost,
      startupCost: node.startupCost,
      confidence: null,
      logicalNodeId: null,
      childPlanIds: [],
      parentPlanId: null,
      // rows × loops, already multiplied in C++.
      actualRows: node.actualRowsTotal,
      actualTimeMs: node.actualTotalTimeMs,
      side: 'postgres',
    },
  });

  for (const childId of childFlowIds) {
    out.edges.push({ id: `${childId}->${flowId}`, source: childId, target: flowId });
  }
  return flowId;
}

// ------------------------------------------------------------------------- layout --

/**
 * Assign positions with dagre.
 *
 * `rankdir: 'BT'` puts the leaves at the bottom. `ranksep` is generous because a plan
 * node is three lines tall and a tight layout makes the edges hard to follow; `nodesep`
 * is what keeps a four-way join from overlapping itself.
 */
function layout(graph: PlanGraph): PlanGraph {
  if (graph.nodes.length === 0) return graph;

  const g = new dagre.graphlib.Graph();
  g.setGraph({ rankdir: 'BT', ranksep: 56, nodesep: 28, marginx: 24, marginy: 24 });
  g.setDefaultEdgeLabel(() => ({}));

  for (const node of graph.nodes) {
    g.setNode(node.id, { width: NODE_WIDTH, height: NODE_HEIGHT });
  }
  for (const edge of graph.edges) {
    g.setEdge(edge.source, edge.target);
  }

  dagre.layout(g);

  return {
    edges: graph.edges,
    nodes: graph.nodes.map((node) => {
      const positioned = g.node(node.id);
      if (!positioned) return node;
      return {
        ...node,
        // dagre centres a node on its position; React Flow places by top-left.
        position: {
          x: positioned.x - NODE_WIDTH / 2,
          y: positioned.y - NODE_HEIGHT / 2,
        },
      };
    }),
  };
}

// --------------------------------------------------------------- public entry points --

export function physicalPlanToGraph(
  root: PhysicalPlanNode | null | undefined,
  prefix = 'phys',
): PlanGraph {
  if (!root) return EMPTY_GRAPH;
  const out: Collected = { nodes: [], edges: [] };
  collectPhysical(root, prefix, { next: 0 }, null, null, out);
  return layout(out);
}

export function logicalPlanToGraph(
  root: LogicalPlanNode | null | undefined,
  prefix = 'logical',
): PlanGraph {
  if (!root) return EMPTY_GRAPH;
  const out: Collected = { nodes: [], edges: [] };
  collectLogical(root, prefix, { next: 0 }, null, out);
  return layout(out);
}

export function postgresPlanToGraph(
  root: PostgresPlanNodePayload | null | undefined,
  prefix = 'pg',
): PlanGraph {
  if (!root) return EMPTY_GRAPH;
  const out: Collected = { nodes: [], edges: [] };
  collectPostgres(root, prefix, { next: 0 }, out);
  return layout(out);
}

/**
 * Which graph nodes relate to the selected one.
 *
 * Parent and children, found through `data.parentPlanId` / `data.childPlanIds` — the
 * plan's own structure, not screen position. Two nodes are related because the plan
 * says so, never because they happen to sit next to each other.
 */
export function relatedFlowIds(nodes: PlanFlowNode[], selectedFlowId: string): Set<string> {
  const selected = nodes.find((node) => node.id === selectedFlowId);
  if (!selected) return new Set();

  const related = new Set<string>();
  const childIds = new Set(selected.data.childPlanIds);
  for (const node of nodes) {
    if (node.id === selectedFlowId) continue;
    const planId = node.data.planId;
    if (planId === null) continue;
    if (childIds.has(planId)) related.add(node.id);
    if (selected.data.parentPlanId !== null && planId === selected.data.parentPlanId) {
      related.add(node.id);
    }
  }
  return related;
}

/** Count of nodes, for a tab badge. Cheap, and avoids walking the tree twice in JSX. */
export function countPlanNodes(
  root: { children?: unknown[] } | null | undefined,
): number {
  if (!root) return 0;
  const children = Array.isArray(root.children) ? root.children : [];
  return (
    1 +
    children.reduce(
      (sum: number, child) => sum + countPlanNodes(child as { children?: unknown[] }),
      0,
    )
  );
}
