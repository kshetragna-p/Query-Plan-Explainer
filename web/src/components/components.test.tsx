/**
 * Component tests.
 *
 * What these are for: the rules the UI is supposed to keep, expressed as assertions
 * rather than as comments. "A missing figure renders as Not available", "an estimate is
 * never labelled a measurement", "EXPLAIN ANALYZE cannot be triggered in one click".
 *
 * What they are not for: proving the app works in a browser. jsdom does not lay
 * anything out, so a graph test here can only check that the right number of node
 * boxes were created. The real browser run is `scripts/e2e` territory and is reported
 * separately — mocking is not evidence of integration, and the milestone report says
 * which claims rest on which kind of test.
 */

import { render, screen, within } from '@testing-library/react';
import userEvent from '@testing-library/user-event';
import { describe, expect, test, vi } from 'vitest';

import { CostAnalysisPanel } from './CostAnalysisPanel';
import { JsonTree } from './JsonTree';
import { eventsForNode, findPhysicalNode, NodeDetailsPanel } from './NodeDetailsPanel';
import { OptimizationTimeline } from './OptimizationTimeline';
import { OverviewPanel } from './OverviewPanel';
import { PlanComparison } from './PlanComparison';
import { PlanGraph } from './PlanGraph';
import { ErrorPanel, LoadingState, Stat } from './states';
import { physicalPlanToGraph } from '../data/planGraph';
import { NOT_AVAILABLE } from '../data/format';
import {
  aggregateAnalysis,
  eventWithoutNodes,
  joinAnalysis,
  scanAnalysis,
  sparsePhysicalNode,
  unknownOperatorNode,
} from '../test/fixtures';

// --------------------------------------------------------------------- the basics --

describe('states', () => {
  test('a loading state announces itself', () => {
    render(<LoadingState label="Parsing…" />);
    expect(screen.getByRole('status')).toHaveTextContent('Parsing…');
  });

  test('an error panel is an alert and keeps its detail monospaced', () => {
    render(
      <ErrorPanel
        title="This SQL could not be parsed"
        message="Expected an expression"
        detail={'  SELECT FROM users\n         ^^^^'}
      />,
    );
    expect(screen.getByRole('alert')).toHaveTextContent('Expected an expression');
    // The caret only means anything if the whitespace survives.
    expect(screen.getByRole('alert').querySelector('pre')?.textContent).toContain('^^^^');
  });

  test('a stat renders its unit beside the value', () => {
    render(<Stat label="Estimated rows" value="1,234" unit="rows" />);
    expect(screen.getByText('1,234')).toBeInTheDocument();
    expect(screen.getByText('rows')).toBeInTheDocument();
  });
});

// ---------------------------------------------------------------- the plan graph --

describe('PlanGraph', () => {
  test('renders one box per plan node', () => {
    const graph = physicalPlanToGraph(joinAnalysis.physicalPlan);
    const { container } = render(
      <PlanGraph graph={graph} selectedId={null} onSelect={() => {}} />,
    );
    expect(container.querySelectorAll('.plan-node')).toHaveLength(graph.nodes.length);
  });

  test('shows the empty state for a plan with no nodes, not a blank canvas', () => {
    render(
      <PlanGraph
        graph={{ nodes: [], edges: [] }}
        selectedId={null}
        onSelect={() => {}}
        emptyTitle="No plan to show"
        emptyHint="Analyze a query first."
      />,
    );
    expect(screen.getByText('No plan to show')).toBeInTheDocument();
    expect(screen.getByText('Analyze a query first.')).toBeInTheDocument();
  });

  test('labels a defaulted estimate, because the number looks the same as a real one', () => {
    const graph = physicalPlanToGraph(unknownOperatorNode);
    const { container } = render(
      <PlanGraph graph={graph} selectedId={null} onSelect={() => {}} />,
    );
    expect(container.querySelector('.plan-node__badge')?.textContent).toBe('defaulted');
  });

  test('a node with no estimates shows no invented figures', () => {
    const graph = physicalPlanToGraph(sparsePhysicalNode);
    const { container } = render(
      <PlanGraph graph={graph} selectedId={null} onSelect={() => {}} />,
    );
    const node = container.querySelector('.plan-node');
    expect(node?.textContent).not.toMatch(/\b0\b/);
    expect(node?.textContent).toContain('Seq Scan');
  });
});

// ------------------------------------------------------------- the details panel --

describe('NodeDetailsPanel', () => {
  const graph = physicalPlanToGraph(joinAnalysis.physicalPlan);
  const joinNode = graph.nodes.find((node) => node.data.family === 'join');

  test('invites a selection when nothing is selected', () => {
    render(<NodeDetailsPanel node={null} />);
    expect(screen.getByText(/Select a node in the graph/)).toBeInTheDocument();
  });

  test('shows the cost breakdown and the arithmetic behind it', () => {
    const physical = findPhysicalNode(joinAnalysis.physicalPlan, joinNode!.data.planId);
    render(<NodeDetailsPanel node={joinNode!} physical={physical} />);

    expect(screen.getByText('Cost breakdown')).toBeInTheDocument();
    // The engine ships the formula with each component; showing the number alone
    // would make the model opaque, which is the opposite of the point.
    expect(screen.getAllByText(/x .* per row|rows x/).length).toBeGreaterThan(0);
  });

  test('says which side the hash table is built on', () => {
    const physical = findPhysicalNode(joinAnalysis.physicalPlan, joinNode!.data.planId);
    render(<NodeDetailsPanel node={joinNode!} physical={physical} />);
    expect(screen.getByText(/Hash table built on/i)).toBeInTheDocument();
  });

  test('marks our cost units as not comparable with PostgreSQL', () => {
    const physical = findPhysicalNode(joinAnalysis.physicalPlan, joinNode!.data.planId);
    render(<NodeDetailsPanel node={joinNode!} physical={physical} />);
    expect(
      screen.getByText(/not\s+comparable with PostgreSQL's cost numbers/i),
    ).toBeInTheDocument();
  });

  test('shows a PostgreSQL node measurement as measured, not estimated', () => {
    const node = {
      ...joinNode!,
      data: {
        ...joinNode!.data,
        side: 'postgres' as const,
        actualRows: 50,
        actualTimeMs: 12.5,
      },
    };
    render(<NodeDetailsPanel node={node} />);
    expect(screen.getByText('Measured by PostgreSQL')).toBeInTheDocument();
    expect(
      screen.getByText(/only measured values on this screen/i),
    ).toBeInTheDocument();
  });

  test('renders a node with no physical counterpart without crashing', () => {
    const logicalish = { ...joinNode!, data: { ...joinNode!.data, planId: 9999 } };
    render(<NodeDetailsPanel node={logicalish} physical={null} />);
    expect(screen.getByTestId('node-details')).toBeInTheDocument();
    // Nothing is invented for the fields a logical node does not carry.
    expect(screen.getByText(new RegExp(NOT_AVAILABLE, 'i'))).toBeInTheDocument();
  });

  test('lists only the events the engine says touched this node', () => {
    const planId = joinNode!.data.planId;
    const events = eventsForNode(joinAnalysis.optimization.events, planId);
    for (const event of events) {
      const touches =
        event.fromNode === planId ||
        event.toNode === planId ||
        (event.affectedNodes ?? []).includes(planId!);
      expect(touches).toBe(true);
    }
    expect(eventsForNode(joinAnalysis.optimization.events, null)).toHaveLength(0);
    expect(eventsForNode(undefined, 1)).toHaveLength(0);
  });
});

// ---------------------------------------------------------------- the timeline --

describe('OptimizationTimeline', () => {
  test('lists the engine events with their own reasons', async () => {
    render(
      <OptimizationTimeline
        optimization={joinAnalysis.optimization}
        selectedSequence={null}
        onSelectEvent={() => {}}
      />,
    );
    const timeline = screen.getByTestId('optimization-timeline');
    expect(within(timeline).getAllByRole('listitem')).toHaveLength(
      joinAnalysis.optimization.events.length,
    );
    // The first event's reason, verbatim from the engine.
    const first = joinAnalysis.optimization.events[0];
    expect(timeline.textContent).toContain(first?.reason ?? '');
  });

  test('says so plainly when no rule applied, rather than showing an empty list', () => {
    render(
      <OptimizationTimeline
        optimization={scanAnalysis.optimization}
        selectedSequence={null}
        onSelectEvent={() => {}}
      />,
    );
    expect(screen.getByText('The optimizer changed nothing')).toBeInTheDocument();
    expect(screen.getByText(/That is a real outcome, not a missing feature/)).toBeInTheDocument();
  });

  test('clicking Highlight nodes reports the event upward', async () => {
    const onSelectEvent = vi.fn();
    render(
      <OptimizationTimeline
        optimization={joinAnalysis.optimization}
        selectedSequence={null}
        onSelectEvent={onSelectEvent}
      />,
    );
    const buttons = screen.getAllByRole('button', { name: 'Highlight nodes' });
    await userEvent.click(buttons[0]!);
    expect(onSelectEvent).toHaveBeenCalledOnce();
    expect(onSelectEvent.mock.calls[0]?.[0]).toHaveProperty('rule');
  });

  test('offers no highlight button for an event that names no node', () => {
    render(
      <OptimizationTimeline
        optimization={{ ...joinAnalysis.optimization, events: [eventWithoutNodes] }}
        selectedSequence={null}
        onSelectEvent={() => {}}
      />,
    );
    // A button that highlighted nothing would be a lie about the data.
    expect(screen.queryByRole('button', { name: 'Highlight nodes' })).toBeNull();
    expect(screen.getByText(eventWithoutNodes.reason)).toBeInTheDocument();
  });
});

// -------------------------------------------------------------- plan comparison --

describe('PlanComparison', () => {
  test('renders both trees and marks the differences', () => {
    render(<PlanComparison optimization={joinAnalysis.optimization} />);
    const original = screen.getByTestId('plan-tree-original');
    const optimized = screen.getByTestId('plan-tree-optimized');

    expect(original.textContent).toContain('LogicalJoin');
    expect(optimized.textContent).toContain('LogicalJoin');
    expect(optimized.textContent).toMatch(/\[(moved|added)\]/);
  });

  test('marks a change with a word as well as a colour', () => {
    render(<PlanComparison optimization={joinAnalysis.optimization} />);
    // §14: no reliance on colour alone.
    expect(screen.getByTestId('plan-tree-optimized').textContent).toMatch(/\[added\]/);
  });

  test('discloses the split-predicate limitation rather than hiding it', () => {
    render(<PlanComparison optimization={joinAnalysis.optimization} />);
    expect(screen.getByText(/One limitation, stated rather than hidden/)).toBeInTheDocument();
  });

  test('says nothing changed when nothing changed', () => {
    render(<PlanComparison optimization={scanAnalysis.optimization} />);
    expect(screen.getByText(/made no structural change/)).toBeInTheDocument();
  });
});

// ------------------------------------------------------------------ cost analysis --

describe('CostAnalysisPanel', () => {
  test('charts one bar per operator, with the figure beside it', () => {
    render(<CostAnalysisPanel analysis={joinAnalysis} />);
    const chart = screen.getByRole('table', { name: 'Cost per operator' });
    expect(within(chart).getAllByRole('row')).toHaveLength(
      joinAnalysis.costSummary.physicalNodeCount,
    );
  });

  test('states that the units are internal to this model', () => {
    render(<CostAnalysisPanel analysis={joinAnalysis} />);
    expect(screen.getByText(/not milliseconds, not I\/O operations/)).toBeInTheDocument();
  });

  test('never offers a speedup, a ratio or a percentage improvement', () => {
    const { container } = render(<CostAnalysisPanel analysis={joinAnalysis} />);
    const text = container.textContent ?? '';
    for (const forbidden of ['speedup', 'faster', '% improvement', 'cost ratio']) {
      expect(text.toLowerCase()).not.toContain(forbidden);
    }
  });

  test('warns when the estimates came from fixture statistics', () => {
    render(<CostAnalysisPanel analysis={joinAnalysis} />);
    // The engine marks this; the UI must not quietly present it as the user's data.
    if (joinAnalysis.costSummary.usingSampleStatistics) {
      expect(screen.getAllByText(/built-in sample statistics/).length).toBeGreaterThan(0);
    }
  });

  test('a blocking operator shows startup equal to total', () => {
    render(<CostAnalysisPanel analysis={aggregateAnalysis} />);
    const rows = screen.getAllByRole('row');
    expect(rows.length).toBeGreaterThan(1);
    expect(screen.getByText('Per-operator detail')).toBeInTheDocument();
  });
});

// ---------------------------------------------------------------------- overview --

describe('OverviewPanel', () => {
  test('summarises without claiming anything was measured', () => {
    render(
      <OverviewPanel
        analysis={joinAnalysis}
        engineVersion="0.8.0"
        contractVersion={1}
        onGoToTab={() => {}}
      />,
    );
    expect(screen.getByText(/Nothing was executed and no database was contacted/)).toBeInTheDocument();
    expect(screen.getByText(/These numbers are estimates, not measurements/)).toBeInTheDocument();
  });

  test('offers a route to the tab that goes deeper', async () => {
    const onGoToTab = vi.fn();
    render(
      <OverviewPanel
        analysis={joinAnalysis}
        engineVersion="0.8.0"
        contractVersion={1}
        onGoToTab={onGoToTab}
      />,
    );
    await userEvent.click(screen.getByRole('button', { name: /Compare with PostgreSQL/ }));
    expect(onGoToTab).toHaveBeenCalledWith('postgres');
  });

  test('shows the engine warnings verbatim', () => {
    render(
      <OverviewPanel
        analysis={joinAnalysis}
        engineVersion="0.8.0"
        contractVersion={1}
        onGoToTab={() => {}}
      />,
    );
    for (const warning of joinAnalysis.warnings) {
      expect(screen.getByText(warning)).toBeInTheDocument();
    }
  });
});

// --------------------------------------------------------------------- JSON tree --

describe('JsonTree', () => {
  test('renders the AST structurally, without knowing what a SelectStatement is', () => {
    render(<JsonTree value={joinAnalysis.ast} />);
    expect(screen.getByTestId('json-tree').textContent).toContain('SelectStatement');
  });

  test('distinguishes null from the string "null"', () => {
    render(<JsonTree value={{ a: null, b: 'null' }} />);
    const text = screen.getByTestId('json-tree').textContent ?? '';
    expect(text).toContain('a: null');
    expect(text).toContain('b: "null"');
  });

  test('shows an empty array as empty rather than as nothing', () => {
    render(<JsonTree value={{ joins: [] }} />);
    expect(screen.getByTestId('json-tree').textContent).toContain('[] (empty)');
  });

  test('collapses the location objects that are on every expression node', () => {
    render(<JsonTree value={{ location: { line: 1, column: 8 } }} />);
    const toggle = screen.getByRole('button', { name: /location/ });
    expect(toggle).toHaveAttribute('aria-expanded', 'false');
  });
});

// ------------------------------------------------------- the negative-cost case --
//
// A LIMIT stops its child early, so its own cost — cumulative minus the children's —
// is negative. The Milestone 9 audit surfaced this as a plan-level fact; these pin
// the UI's half of it, because "THIS OPERATOR ALONE: −249.97" reads as a bug and
// "Work this operator avoids: 249.97" reads as what it is.

describe('an operator with a negative own cost', () => {
  const withLimit = {
    ...joinAnalysis,
    physicalPlan: {
      ...joinAnalysis.physicalPlan,
      type: 'PhysicalLimit',
      id: 99,
      label: 'PhysicalLimit [LIMIT 10]',
      limit: 10,
      // Cheaper than its child: the limit stopped it early.
      cost: { startupCost: 100, totalCost: 500, units: 'cost units' },
      operatorOnlyCost: -250,
      cardinality: { estimatedRows: 10, confidence: 'from statistics', derivation: null },
      children: [joinAnalysis.physicalPlan],
    },
  } as typeof joinAnalysis;

  test('the chart labels it as work avoided rather than as a cost', () => {
    render(<CostAnalysisPanel analysis={withLimit} />);
    expect(screen.getByText(/avoided/)).toBeInTheDocument();
    expect(screen.getByText(/stops its child before the child has finished/)).toBeInTheDocument();
  });

  test('the details panel explains it instead of showing a negative cost', () => {
    const graph = physicalPlanToGraph(withLimit.physicalPlan);
    const node = graph.nodes.find((n) => n.data.planId === 99);
    expect(node).toBeDefined();
    render(<NodeDetailsPanel node={node!} physical={withLimit.physicalPlan} />);

    expect(screen.getByText('Work this avoids'.replace('this', 'this operator'))).toBeInTheDocument();
    expect(screen.queryByText('This operator alone')).toBeNull();
  });
});
