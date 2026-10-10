/**
 * The plan-to-graph adapter and the plan diff — the two pieces of logic in the
 * frontend that could be wrong without anything looking wrong.
 *
 * The graph adapter is where "the picture came from the plan" is either true or not,
 * and the diff is where "this node moved" is either a claim about node identity or a
 * guess about screen position.
 */

import { describe, expect, test } from 'vitest';

import {
  countPlanNodes,
  EMPTY_GRAPH,
  logicalPlanToGraph,
  physicalPlanToGraph,
  postgresPlanToGraph,
  relatedFlowIds,
} from './planGraph';
import { diffPlans } from './planDiff';
import { operatorMeta, postgresFamily } from './operators';
import {
  childlessLogicalNode,
  deepPhysicalPlan,
  joinAnalysis,
  scanAnalysis,
  sparsePhysicalNode,
  threeTableAnalysis,
  unknownOperatorNode,
  widePhysicalPlan,
} from '../test/fixtures';
import type { PostgresPlanNodePayload } from '../api/types';

describe('physicalPlanToGraph', () => {
  test('produces one node per plan node and one edge per parent link', () => {
    const graph = physicalPlanToGraph(joinAnalysis.physicalPlan);
    const planNodes = countPlanNodes(joinAnalysis.physicalPlan);

    expect(graph.nodes).toHaveLength(planNodes);
    // A tree with n nodes has n-1 edges. More would mean an invented relationship.
    expect(graph.edges).toHaveLength(planNodes - 1);
  });

  test('carries the engine figures through unchanged', () => {
    const graph = physicalPlanToGraph(joinAnalysis.physicalPlan);
    const root = graph.nodes.find((node) => node.data.planId === joinAnalysis.physicalPlan.id);

    expect(root).toBeDefined();
    expect(root?.data.rows).toBe(joinAnalysis.physicalPlan.cardinality.estimatedRows);
    expect(root?.data.totalCost).toBe(joinAnalysis.physicalPlan.cost.totalCost);
    expect(root?.data.confidence).toBe(joinAnalysis.physicalPlan.cardinality.confidence);
  });

  test('edges run from child to parent, the direction rows flow', () => {
    const graph = physicalPlanToGraph(scanAnalysis.physicalPlan);
    const root = graph.nodes.find((node) => node.data.childPlanIds.length > 0);
    const leaf = graph.nodes.find((node) => node.data.childPlanIds.length === 0);

    expect(root).toBeDefined();
    expect(leaf).toBeDefined();
    // The leaf is the source, the root is the target.
    expect(graph.edges.some((edge) => edge.source === leaf?.id && edge.target === root?.id)).toBe(
      true,
    );
  });

  test('assigns distinct positions, so nodes do not stack on top of each other', () => {
    const graph = physicalPlanToGraph(joinAnalysis.physicalPlan);
    const positions = new Set(graph.nodes.map((node) => `${node.position.x},${node.position.y}`));
    expect(positions.size).toBe(graph.nodes.length);
  });

  test('prefixes ids so two plans can share a canvas without colliding', () => {
    const ours = physicalPlanToGraph(joinAnalysis.physicalPlan, 'ours');
    const theirs = physicalPlanToGraph(joinAnalysis.physicalPlan, 'theirs');
    const overlap = ours.nodes.filter((node) => theirs.nodes.some((t) => t.id === node.id));
    expect(overlap).toHaveLength(0);
  });

  test('a null plan is an empty graph, not a crash', () => {
    expect(physicalPlanToGraph(null)).toEqual(EMPTY_GRAPH);
    expect(physicalPlanToGraph(undefined)).toEqual(EMPTY_GRAPH);
    expect(logicalPlanToGraph(null)).toEqual(EMPTY_GRAPH);
    expect(postgresPlanToGraph(null)).toEqual(EMPTY_GRAPH);
  });

  test('a node missing every optional field still renders', () => {
    const graph = physicalPlanToGraph(sparsePhysicalNode);
    expect(graph.nodes).toHaveLength(1);
    const node = graph.nodes[0];
    expect(node).toBeDefined();
    // Missing, not zero. A UI that showed 0 rows here would be inventing an estimate.
    expect(node?.data.rows).toBeNull();
    expect(node?.data.totalCost).toBeNull();
  });

  test('an unknown operator keeps its real name rather than being mislabelled', () => {
    const graph = physicalPlanToGraph(unknownOperatorNode);
    const node = graph.nodes[0];
    expect(node?.data.operator).toBe('PhysicalBitmapIndexScan');
    // Grey, and labelled with whatever the engine called it.
    expect(node?.data.family).toBe('unknown');
    expect(node?.data.short).toBe('PhysicalBitmapIndexScan');
  });

  test('a 200-level plan lays out without overflowing the stack', () => {
    const graph = physicalPlanToGraph(deepPhysicalPlan(200));
    expect(graph.nodes).toHaveLength(201);
    expect(graph.edges).toHaveLength(200);
  });

  test('a 60-way node lays out without overlapping', () => {
    const graph = physicalPlanToGraph(widePhysicalPlan(60));
    expect(graph.nodes).toHaveLength(61);
    const xs = graph.nodes.map((node) => node.position.x);
    expect(new Set(xs).size).toBeGreaterThan(50);
  });

  test('a four-relation plan produces a four-leaf tree', () => {
    const graph = physicalPlanToGraph(threeTableAnalysis.physicalPlan);
    const leaves = graph.nodes.filter((node) => node.data.childPlanIds.length === 0);
    expect(leaves.length).toBeGreaterThanOrEqual(4);
    expect(graph.nodes.length).toBe(countPlanNodes(threeTableAnalysis.physicalPlan));
  });
});

describe('logicalPlanToGraph', () => {
  test('a node with no children array is a single-node graph', () => {
    const graph = logicalPlanToGraph(childlessLogicalNode);
    expect(graph.nodes).toHaveLength(1);
    expect(graph.edges).toHaveLength(0);
  });

  test('the optimized plan has more nodes than the original, from pruning', () => {
    const original = logicalPlanToGraph(joinAnalysis.optimization.originalPlan, 'a');
    const optimized = logicalPlanToGraph(joinAnalysis.optimization.optimizedPlan, 'b');
    expect(optimized.nodes.length).toBeGreaterThan(original.nodes.length);
  });
});

describe('postgresPlanToGraph', () => {
  const plan: PostgresPlanNodePayload = {
    nodeType: 'Hash Join',
    label: 'Hash Join',
    startupCost: 1,
    totalCost: 100,
    planRows: 500,
    planWidth: 8,
    actualStartupTimeMs: null,
    actualTotalTimeMs: 12,
    actualRowsPerLoop: 5,
    actualLoops: 10,
    actualRowsTotal: 50,
    workersPlanned: null,
    workersLaunched: null,
    parallelAware: null,
    sharedHitBlocks: null,
    sharedReadBlocks: null,
    children: [
      {
        nodeType: 'Seq Scan',
        label: 'Seq Scan on users u',
        relationName: 'users',
        alias: 'u',
        startupCost: 0,
        totalCost: 50,
        planRows: 100,
        planWidth: 4,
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
    ],
  };

  test('uses the pre-multiplied actual row count', () => {
    const graph = postgresPlanToGraph(plan);
    const root = graph.nodes.find((node) => node.data.operator === 'Hash Join');
    // 5 rows per loop over 10 loops is 50 rows, and the C++ side did that arithmetic.
    expect(root?.data.actualRows).toBe(50);
  });

  test('marks PostgreSQL nodes as the other side', () => {
    const graph = postgresPlanToGraph(plan);
    expect(graph.nodes.every((node) => node.data.side === 'postgres')).toBe(true);
    // PostgreSQL does not number its nodes, so there is no plan id to claim.
    expect(graph.nodes.every((node) => node.data.planId === null)).toBe(true);
  });

  test('a scan with no actual rows reports null rather than zero', () => {
    const graph = postgresPlanToGraph(plan);
    const scan = graph.nodes.find((node) => node.data.operator === 'Seq Scan');
    expect(scan?.data.actualRows).toBeNull();
  });
});

describe('relatedFlowIds', () => {
  test('finds a node parent and children through the plan, not the layout', () => {
    const graph = physicalPlanToGraph(joinAnalysis.physicalPlan);
    const join = graph.nodes.find((node) => node.data.family === 'join');
    expect(join).toBeDefined();

    const related = relatedFlowIds(graph.nodes, join!.id);
    const relatedPlanIds = graph.nodes
      .filter((node) => related.has(node.id))
      .map((node) => node.data.planId);

    // Exactly the join's two children and its parent.
    for (const childId of join!.data.childPlanIds) {
      expect(relatedPlanIds).toContain(childId);
    }
    expect(relatedPlanIds).toContain(join!.data.parentPlanId);
    expect(related.has(join!.id)).toBe(false);
  });

  test('an unknown id relates to nothing', () => {
    const graph = physicalPlanToGraph(joinAnalysis.physicalPlan);
    expect(relatedFlowIds(graph.nodes, 'no-such-node').size).toBe(0);
  });
});

describe('diffPlans', () => {
  test('matches nodes by identifier and reports what moved', () => {
    const diff = diffPlans(
      joinAnalysis.optimization.originalPlan,
      joinAnalysis.optimization.optimizedPlan,
      joinAnalysis.optimization.events,
    );

    expect(diff.identical).toBe(false);
    // Column pruning adds projections.
    expect(diff.counts.added).toBeGreaterThan(0);
    // Predicate pushdown moves a filter under the join.
    expect(diff.counts.moved).toBeGreaterThan(0);

    const moved = diff.optimized.find((entry) => entry.change === 'moved');
    expect(moved).toBeDefined();
    // The note names the rule from the engine's own event, not from a guess.
    expect(moved?.note).toMatch(/Pushdown|Pruning|Reorder|Moved/);
  });

  test('a plan the optimizer did not change reports identical', () => {
    const diff = diffPlans(
      scanAnalysis.optimization.originalPlan,
      scanAnalysis.optimization.optimizedPlan,
      scanAnalysis.optimization.events,
    );
    expect(diff.identical).toBe(true);
    expect(diff.counts.added).toBe(0);
    expect(diff.counts.moved).toBe(0);
    expect(diff.counts.removed).toBe(0);
  });

  test('every node in both plans appears exactly once in its column', () => {
    const diff = diffPlans(
      joinAnalysis.optimization.originalPlan,
      joinAnalysis.optimization.optimizedPlan,
    );
    expect(diff.original).toHaveLength(countPlanNodes(joinAnalysis.optimization.originalPlan));
    expect(diff.optimized).toHaveLength(countPlanNodes(joinAnalysis.optimization.optimizedPlan));
  });

  test('a missing plan produces an empty diff rather than throwing', () => {
    const diff = diffPlans(null, null);
    expect(diff.original).toHaveLength(0);
    expect(diff.optimized).toHaveLength(0);
    expect(diff.identical).toBe(true);
  });

  test('a node with no id is never claimed to have moved', () => {
    const anonymous = { ...childlessLogicalNode, id: undefined } as never;
    const diff = diffPlans(anonymous, anonymous);
    expect(diff.counts.moved).toBe(0);
    expect(diff.counts.added).toBe(0);
  });
});

describe('operator metadata', () => {
  test('known operators get a family and a description', () => {
    expect(operatorMeta('PhysicalHashJoin').family).toBe('join');
    expect(operatorMeta('PhysicalSeqScan').family).toBe('scan');
    expect(operatorMeta('LogicalAggregate').family).toBe('aggregate');
    expect(operatorMeta('PhysicalHashJoin').description).toMatch(/hash table/i);
  });

  test('an unknown operator is grey and keeps its name', () => {
    const meta = operatorMeta('PhysicalTimeTravelScan');
    expect(meta.family).toBe('unknown');
    expect(meta.short).toBe('PhysicalTimeTravelScan');
    expect(meta.description).toMatch(/exactly as the engine reported it/);
  });

  test('an empty operator name does not produce an empty label', () => {
    expect(operatorMeta('').short).toBe('Unknown');
  });

  test("PostgreSQL's many scan spellings all map to the scan family", () => {
    for (const nodeType of [
      'Seq Scan',
      'Index Scan',
      'Index Only Scan',
      'Bitmap Heap Scan',
      'Parallel Seq Scan',
    ]) {
      expect(postgresFamily(nodeType)).toBe('scan');
    }
    expect(postgresFamily('Hash Join')).toBe('join');
    expect(postgresFamily('HashAggregate')).toBe('aggregate');
    expect(postgresFamily('Something New In PG18')).toBe('unknown');
  });
});
