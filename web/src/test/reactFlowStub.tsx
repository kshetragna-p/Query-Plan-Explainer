/**
 * A stand-in for React Flow's canvas, used only in jsdom.
 *
 * ### Why mock it at all
 *
 * React Flow pans and zooms with d3-zoom, which reads `event.view.document` on
 * mousedown. Testing Library builds mouse events with `view: null` as a
 * non-configurable own property, so every simulated click on the canvas raised
 * `Cannot read properties of null (reading 'document')` as an *unhandled* error — one
 * that failed nothing and therefore trained you to ignore the summary line. Three
 * attempts to supply a view all failed: jsdom rejects `view` in the constructor
 * ("member view is not of type Window"), a prototype getter is shadowed by the own
 * property, and the own property cannot be redefined.
 *
 * The deeper point is that there was nothing to gain by keeping it. jsdom reports every
 * element as 0x0, so the real canvas cannot lay anything out, cannot zoom and cannot
 * fit a view — a test driving it would be asserting on a canvas that renders nothing.
 * Everything worth testing here is mine: that one box is rendered per plan node, with
 * my renderer, and that clicking one reports the right id upward.
 *
 * So this stub renders exactly that and nothing else. Zoom, pan, fit-view, edge routing
 * and the minimap belong to React Flow and are verified in a real browser by the
 * end-to-end run — which is the honest division of labour, and is written down in the
 * milestone report rather than left implied.
 */

import type { ComponentType, ReactNode } from 'react';

interface StubNode {
  id: string;
  type?: string;
  data: Record<string, unknown>;
}

interface StubEdge {
  id: string;
  source: string;
  target: string;
}

interface StubProps {
  nodes?: StubNode[];
  edges?: StubEdge[];
  nodeTypes?: Record<string, ComponentType<{ data: unknown; id: string }>>;
  onNodeClick?: (event: unknown, node: StubNode) => void;
  onPaneClick?: () => void;
  children?: ReactNode;
  className?: string;
  'data-testid'?: string;
}

function ReactFlow({
  nodes = [],
  edges = [],
  nodeTypes = {},
  onNodeClick,
  onPaneClick,
  children,
  className,
  ...rest
}: StubProps) {
  return (
    <div className={className} data-testid={rest['data-testid'] ?? 'plan-graph'}>
      {/* The pane, so onPaneClick stays reachable without a canvas. */}
      <button
        type="button"
        data-testid="graph-pane"
        aria-label="Clear the selection"
        onClick={() => onPaneClick?.()}
      />
      {nodes.map((node) => {
        const Renderer = nodeTypes[node.type ?? 'default'];
        return (
          <div
            key={node.id}
            data-node-id={node.id}
            onClick={(event) => onNodeClick?.(event, node)}
          >
            {Renderer ? <Renderer data={node.data} id={node.id} /> : null}
          </div>
        );
      })}
      {/* Edges are not drawn — there is nothing to draw them on — and the tests that
          care about edges assert on the graph data instead, in planGraph.test.ts. */}
      <div data-testid="graph-edge-count" hidden>
        {edges.length}
      </div>
      {children}
    </div>
  );
}

const Passthrough = ({ children }: { children?: ReactNode }) => <>{children}</>;
const Nothing = () => null;

export const reactFlowStub = {
  ReactFlow,
  ReactFlowProvider: Passthrough,
  Background: Nothing,
  BackgroundVariant: { Dots: 'dots', Lines: 'lines', Cross: 'cross' },
  Controls: Nothing,
  MiniMap: Nothing,
  Handle: Nothing,
  Position: { Top: 'top', Right: 'right', Bottom: 'bottom', Left: 'left' },
  useReactFlow: () => ({ fitView: () => Promise.resolve(true) }),
};
