/**
 * The interactive plan graph.
 *
 * React Flow supplies zoom, pan, fit-view, selection, the minimap and edge routing;
 * dagre supplies the layout (see `data/planGraph.ts`). What this file adds is the node
 * renderer and the selection behaviour — including highlighting a node's parent and
 * children, which is done from the plan's own structure rather than from positions on
 * screen.
 *
 * Every node drawn here comes from the engine's plan JSON. There is no sample graph in
 * this component; the empty state is an empty state, not a decorative example.
 */

import {
  Background,
  BackgroundVariant,
  Controls,
  Handle,
  MiniMap,
  Position,
  ReactFlow,
  ReactFlowProvider,
  useReactFlow,
} from '@xyflow/react';
import type { Edge, NodeProps, NodeTypes } from '@xyflow/react';
import { memo, useCallback, useEffect, useMemo } from 'react';

import { confidenceTone, formatCost, formatRows, truncate } from '../data/format';
import { FAMILY_LEGEND, familyColor, resolvedFamilyColor } from '../data/operators';
import { relatedFlowIds, type PlanFlowNode, type PlanGraph as Graph } from '../data/planGraph';
import { EmptyState } from './states';

export interface PlanGraphProps {
  graph: Graph;
  selectedId: string | null;
  onSelect: (flowId: string | null) => void;
  /** Plan ids to mark — the nodes an optimization event touched. */
  highlightedPlanIds?: readonly number[];
  /** A key that changes when the underlying plan changes, to re-fit the view. */
  fitKey?: string;
  emptyTitle?: string;
  emptyHint?: string;
  showLegend?: boolean;
}

interface NodeExtras {
  selected: boolean;
  related: boolean;
  highlighted: boolean;
}

/** One plan node. Memoized: a 40-node graph re-renders on every pan otherwise. */
const PlanNodeCard = memo(function PlanNodeCard({ data }: NodeProps<PlanFlowNode>) {
  const extras = (data.extras ?? {}) as Partial<NodeExtras>;
  const className = [
    'plan-node',
    extras.selected ? 'plan-node--selected' : '',
    extras.related && !extras.selected ? 'plan-node--related' : '',
    extras.highlighted ? 'plan-node--highlighted' : '',
  ]
    .filter(Boolean)
    .join(' ');

  const isPostgres = data.side === 'postgres';
  const rowsLabel = isPostgres ? 'planRows' : 'rows';

  return (
    <div className={className} style={{ borderLeftColor: familyColor(data.family) }}>
      {/* Rows flow upward: the target handle is at the bottom, the source at the top. */}
      <Handle type="target" position={Position.Bottom} isConnectable={false} />
      <div className="plan-node__op">
        <span>{data.short}</span>
        {data.planId !== null ? <span className="plan-node__kind">#{data.planId}</span> : null}
      </div>
      {data.detail ? (
        <div className="plan-node__detail" title={data.detail}>
          {truncate(data.detail)}
        </div>
      ) : null}
      <div className="plan-node__metrics">
        <span title={`Estimated ${rowsLabel}`}>≈{formatRows(data.rows)} rows</span>
        {data.totalCost !== null ? (
          <span
            className={
              data.confidence === 'defaulted'
                ? 'plan-node__metric--defaulted'
                : undefined
            }
            title={
              isPostgres
                ? "PostgreSQL's cost units"
                : 'Our cost units — not comparable with any other system'
            }
          >
            {formatCost(data.totalCost)}
          </span>
        ) : null}
        {data.actualRows !== null ? (
          <span title="Measured by PostgreSQL during execution (rows x loops)">
            actual {formatRows(data.actualRows)}
          </span>
        ) : null}
      </div>
      {/* A defaulted estimate looks exactly like a real one, so it is labelled. */}
      {data.confidence && data.confidence !== 'from statistics' ? (
        <span className="plan-node__badge">{data.confidence}</span>
      ) : null}
      <Handle type="source" position={Position.Top} isConnectable={false} />
    </div>
  );
});

const NODE_TYPES: NodeTypes = { planNode: PlanNodeCard };

function GraphCanvas({
  graph,
  selectedId,
  onSelect,
  highlightedPlanIds = [],
  fitKey,
}: Omit<PlanGraphProps, 'emptyTitle' | 'emptyHint' | 'showLegend'>) {
  const { fitView } = useReactFlow();

  // Re-fit when the plan changes, not on every render: a user who has zoomed in to
  // read a node should not have the view yanked back because a tooltip re-rendered.
  useEffect(() => {
    const timer = window.setTimeout(() => {
      void fitView({ padding: 0.18, duration: 200, maxZoom: 1.1 });
    }, 0);
    return () => window.clearTimeout(timer);
  }, [fitKey, fitView, graph.nodes.length]);

  const related = useMemo(
    () => (selectedId ? relatedFlowIds(graph.nodes, selectedId) : new Set<string>()),
    [graph.nodes, selectedId],
  );

  const highlighted = useMemo(() => new Set(highlightedPlanIds), [highlightedPlanIds]);

  const nodes = useMemo(
    () =>
      graph.nodes.map((node) => ({
        ...node,
        data: {
          ...node.data,
          extras: {
            selected: node.id === selectedId,
            related: related.has(node.id),
            highlighted: node.data.planId !== null && highlighted.has(node.data.planId),
          } satisfies NodeExtras,
        },
      })),
    [graph.nodes, selectedId, related, highlighted],
  );

  // An edge into or out of the selected node is drawn in the accent colour, which is
  // what makes "these are its children" legible without reading the node ids.
  const edges = useMemo<Edge[]>(
    () =>
      graph.edges.map((edge) => {
        const touchesSelection =
          selectedId !== null && (edge.source === selectedId || edge.target === selectedId);
        return {
          ...edge,
          style: touchesSelection
            ? { stroke: 'var(--accent)', strokeWidth: 2 }
            : { stroke: 'var(--border-strong)', strokeWidth: 1.4 },
        };
      }),
    [graph.edges, selectedId],
  );

  return (
    <ReactFlow
      className="graph__canvas"
      nodes={nodes}
      edges={edges}
      nodeTypes={NODE_TYPES}
      nodesDraggable={false}
      nodesConnectable={false}
      edgesFocusable={false}
      elementsSelectable
      minZoom={0.2}
      maxZoom={2}
      proOptions={{ hideAttribution: true }}
      onNodeClick={(_event, node) => onSelect(node.id)}
      // Clicking the background clears the selection, which is the only way out of a
      // details panel without reaching for a close button.
      onPaneClick={() => onSelect(null)}
      data-testid="plan-graph"
    >
      <Background variant={BackgroundVariant.Dots} gap={18} size={1} color="var(--border)" />
      <Controls showInteractive={false} aria-label="Graph controls" />
      {/* Only once a plan is big enough to be worth navigating. Below that the
          minimap is a grey rectangle sitting on top of a node the user wanted to read. */}
      {graph.nodes.length > 12 ? (
        <MiniMap
          pannable
          zoomable
          nodeColor={(node) => resolvedFamilyColor((node.data as PlanFlowNode['data']).family)}
          maskColor="rgb(0 0 0 / 35%)"
          style={{
            background: 'var(--bg-raised)',
            border: '1px solid var(--border)',
            borderRadius: 'var(--radius-sm)',
          }}
        />
      ) : null}
    </ReactFlow>
  );
}

export function PlanGraph({
  graph,
  selectedId,
  onSelect,
  highlightedPlanIds,
  fitKey,
  emptyTitle = 'No plan to show',
  emptyHint,
  showLegend = true,
}: PlanGraphProps) {
  if (graph.nodes.length === 0) {
    return (
      <EmptyState title={emptyTitle}>
        {emptyHint ? <p>{emptyHint}</p> : null}
      </EmptyState>
    );
  }

  return (
    <div style={{ display: 'flex', flexDirection: 'column', flex: '1 1 auto', minHeight: 0 }}>
      <ReactFlowProvider>
        <GraphCanvas
          graph={graph}
          selectedId={selectedId}
          onSelect={onSelect}
          highlightedPlanIds={highlightedPlanIds}
          fitKey={fitKey}
        />
      </ReactFlowProvider>
      {showLegend ? <GraphLegend /> : null}
    </div>
  );
}

function GraphLegend() {
  return (
    <div className="graph__legend">
      {FAMILY_LEGEND.map(({ family, label }) => (
        <span className="graph__legend-item" key={family}>
          <span className="graph__swatch" style={{ background: familyColor(family) }} />
          {label}
        </span>
      ))}
      <span className="graph__legend-item" style={{ marginLeft: 'auto' }}>
        Rows flow upward. Click a node for its details; its parent and children are
        outlined.
      </span>
    </div>
  );
}

/**
 * A keyboard-reachable list of the same nodes.
 *
 * The canvas is pointer-driven, and a graph that can only be explored with a mouse is
 * a graph half the users cannot explore. This renders the same nodes as buttons in
 * plan order, so tab-and-enter selects a node and drives the same details panel.
 */
export function PlanNodeList({
  graph,
  selectedId,
  onSelect,
}: Pick<PlanGraphProps, 'graph' | 'selectedId' | 'onSelect'>) {
  const select = useCallback(
    (id: string) => () => onSelect(id === selectedId ? null : id),
    [onSelect, selectedId],
  );

  if (graph.nodes.length === 0) return null;

  return (
    <ul style={{ listStyle: 'none', margin: 0, padding: 0 }}>
      {graph.nodes.map((node) => (
        <li key={node.id}>
          <button
            type="button"
            className="button button--sm"
            style={{ width: '100%', justifyContent: 'flex-start', marginBottom: 4 }}
            aria-pressed={node.id === selectedId}
            onClick={select(node.id)}
          >
            <span style={{ color: familyColor(node.data.family) }}>■</span>
            {node.data.short}
            {node.data.detail ? (
              <span style={{ color: 'var(--text-faint)' }}>{truncate(node.data.detail, 28)}</span>
            ) : null}
          </button>
        </li>
      ))}
    </ul>
  );
}

export { confidenceTone };
