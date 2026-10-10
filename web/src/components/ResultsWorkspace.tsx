/**
 * The right column: the tab strip and whichever panel is selected.
 *
 * ### Only tabs the result can actually fill are enabled
 *
 * §3 of the brief: "only display sections supported by actual backend results." A tab
 * whose data is missing is disabled with a reason in its tooltip rather than hidden —
 * hiding it makes the UI look like it has fewer features than it does, and enabling it
 * to show an empty panel wastes the user's click. The relational-algebra tab is the
 * clearest case: it is present only when `includeRelationalAlgebra` was requested.
 *
 * The selected tab is held by the parent, so switching tabs cannot disturb the editor
 * or the analysis, and the SQL survives (§4).
 */

import { useMemo } from 'react';

import type { OptimizationEvent, QueryAnalysisResult } from '@engine/contract';

import { countPlanNodes, logicalPlanToGraph, physicalPlanToGraph } from '../data/planGraph';
import type { EngineState } from '../engine/EngineContext';
import type { AnalysisState } from '../engine/useAnalysis';
import { CostAnalysisPanel } from './CostAnalysisPanel';
import type { DatabaseAvailability } from './Header';
import { JsonTree } from './JsonTree';
import { eventsForNode, findPhysicalNode, NodeDetailsPanel } from './NodeDetailsPanel';
import { eventPlanIds, OptimizationTimeline } from './OptimizationTimeline';
import { OverviewPanel } from './OverviewPanel';
import { PlanComparison } from './PlanComparison';
import { PlanGraph, PlanNodeList } from './PlanGraph';
import { PostgresPanel } from './PostgresPanel';
import { EmptyState, ErrorPanel, LoadingState, Note, Tag } from './states';

export type TabId =
  | 'overview'
  | 'ast'
  | 'algebra'
  | 'logical'
  | 'optimized'
  | 'physical'
  | 'optimization'
  | 'cost'
  | 'postgres';

interface TabDefinition {
  id: TabId;
  label: string;
  /** Why it is disabled, when it is. */
  unavailable?: string;
  badge?: string;
}

export interface ResultsWorkspaceProps {
  engine: EngineState;
  analysis: AnalysisState;
  sql: string;
  tab: TabId;
  onTabChange: (tab: TabId) => void;
  selectedNodeId: string | null;
  onSelectNode: (id: string | null) => void;
  selectedEvent: OptimizationEvent | null;
  onSelectEvent: (event: OptimizationEvent | null) => void;
  database: DatabaseAvailability;
  onRecheckDatabase: () => void;
}

export function ResultsWorkspace(props: ResultsWorkspaceProps) {
  // Not destructured: every field is forwarded to `PanelBody`, and pulling them apart
  // here only to reassemble them there is how a prop gets dropped in a refactor.
  const { analysis, tab, onTabChange } = props;

  const result: QueryAnalysisResult | null =
    analysis.status === 'done' ? analysis.result : null;
  const success = result && result.success ? result : null;

  const tabs = useMemo<TabDefinition[]>(() => {
    const noAnalysis = success ? undefined : 'Analyze a query first';
    return [
      { id: 'overview', label: 'Overview', unavailable: noAnalysis },
      { id: 'ast', label: 'AST', unavailable: noAnalysis },
      {
        id: 'algebra',
        label: 'Relational algebra',
        unavailable:
          noAnalysis ??
          (success?.relationalAlgebra
            ? undefined
            : 'This analysis did not include the relational algebra'),
      },
      {
        id: 'logical',
        label: 'Logical plan',
        unavailable: noAnalysis,
        badge: success ? String(countPlanNodes(success.logicalPlan)) : undefined,
      },
      {
        id: 'optimized',
        label: 'Optimized plan',
        unavailable: noAnalysis,
        badge: success ? String(success.optimization.events.length) : undefined,
      },
      {
        id: 'physical',
        label: 'Physical plan',
        unavailable: noAnalysis,
        badge: success ? String(countPlanNodes(success.physicalPlan)) : undefined,
      },
      {
        id: 'optimization',
        label: 'Optimization',
        unavailable: noAnalysis,
      },
      { id: 'cost', label: 'Cost analysis', unavailable: noAnalysis },
      // Not gated on an analysis: EXPLAIN and the statistics import are useful on their
      // own, and a user who cannot plan a query here may still want PostgreSQL's view.
      { id: 'postgres', label: 'PostgreSQL', unavailable: undefined },
    ];
  }, [success]);

  const highlightedPlanIds = useMemo(
    () => eventPlanIds(props.selectedEvent),
    [props.selectedEvent],
  );

  return (
    <div className="app__results">
      <div className="tabs" role="tablist" aria-label="Analysis stages">
        {tabs.map((definition) => (
          <button
            key={definition.id}
            type="button"
            role="tab"
            className="tabs__tab"
            aria-selected={tab === definition.id}
            aria-controls={`panel-${definition.id}`}
            id={`tab-${definition.id}`}
            disabled={Boolean(definition.unavailable)}
            title={definition.unavailable}
            onClick={() => onTabChange(definition.id)}
          >
            {definition.label}
            {definition.badge ? <span className="tabs__badge">{definition.badge}</span> : null}
          </button>
        ))}
      </div>

      <div
        role="tabpanel"
        id={`panel-${tab}`}
        aria-labelledby={`tab-${tab}`}
        className={tab === 'logical' || tab === 'optimized' || tab === 'physical' ? 'panel panel--flush' : 'panel'}
        data-testid={`panel-${tab}`}
      >
        <PanelBody
          {...props}
          highlightedPlanIds={highlightedPlanIds}
          result={result}
          success={success}
        />
      </div>

      {/* Announced to assistive technology without stealing focus. A visual spinner
          is invisible to a screen reader, and "the plan changed" is exactly the kind
          of thing that needs saying out loud. */}
      <div className="sr-only" role="status" aria-live="polite">
        {analysis.status === 'analyzing'
          ? 'Analyzing the query'
          : success
            ? `Analysis complete: ${success.costSummary.physicalNodeCount} physical operators`
            : result && !result.success
              ? `Analysis failed: ${result.error.message}`
              : ''}
      </div>
    </div>
  );
}

function PanelBody({
  engine,
  analysis,
  sql,
  tab,
  onTabChange,
  selectedNodeId,
  onSelectNode,
  selectedEvent,
  onSelectEvent,
  database,
  onRecheckDatabase,
  highlightedPlanIds,
  result,
  success,
}: ResultsWorkspaceProps & {
  highlightedPlanIds: number[];
  result: QueryAnalysisResult | null;
  success: (QueryAnalysisResult & { success: true }) | null;
}) {
  // The PostgreSQL tab works without an analysis, so it is checked before the
  // analysis-state guards below.
  if (tab === 'postgres') {
    return (
      <PostgresPanel
        sql={sql}
        databaseConfigured={database.status === 'ready'}
        serverReachable={database.status !== 'unreachable'}
        onRecheckServer={onRecheckDatabase}
      />
    );
  }

  if (engine.status === 'loading') {
    return <LoadingState label="Loading the analysis engine (WebAssembly)…" />;
  }

  if (engine.status === 'failed') {
    return (
      <ErrorPanel
        title="The analysis engine could not be loaded"
        message={engine.message}
        detail={'./scripts/build-wasm.sh\n./scripts/sync-wasm.sh'}
      >
        <button
          type="button"
          className="button"
          style={{ marginTop: 'var(--s3)' }}
          onClick={engine.retry}
        >
          Try again
        </button>
      </ErrorPanel>
    );
  }

  if (analysis.status === 'analyzing') {
    return <LoadingState label="Parsing, planning, optimizing and costing…" />;
  }

  if (analysis.status === 'idle') {
    return (
      <EmptyState title="Nothing analyzed yet">
        <p>
          Write a query on the left, or pick one of the samples, and press{' '}
          <strong>Analyze query</strong>. Every number you see afterwards will have come
          from the engine running in this browser.
        </p>
      </EmptyState>
    );
  }

  if (analysis.status === 'crashed') {
    return <ErrorPanel title="The engine failed" message={analysis.message} />;
  }

  if (result && !result.success) {
    return (
      <EmptyState title="This query did not plan">
        <p>
          {result.error.message} The details, with the position in your SQL, are beside
          the editor.
        </p>
      </EmptyState>
    );
  }

  if (!success) return <EmptyState title="Nothing to show" />;

  switch (tab) {
    case 'overview':
      return (
        <OverviewPanel
          analysis={success}
          engineVersion={engine.info.engineVersion}
          contractVersion={engine.info.contractVersion}
          onGoToTab={onTabChange}
        />
      );

    case 'ast':
      return (
        <div>
          <h3 className="panel__heading">Abstract syntax tree</h3>
          <p className="panel__sub">
            Straight from the parser, before any name has been resolved. Every
            expression node carries a source location, which is what lets an error point
            at the exact token; those are collapsed here by default.
          </p>
          <JsonTree value={success.ast} />
        </div>
      );

    case 'algebra': {
      const algebra = success.relationalAlgebra;
      if (!algebra) {
        return (
          <EmptyState title="The relational algebra was not requested">
            <p>This analysis ran without it. Re-analyze to include it.</p>
          </EmptyState>
        );
      }
      return (
        <div>
          <h3 className="panel__heading">Relational algebra</h3>
          <p className="panel__sub">
            The bound query as an algebraic expression. This is the form the rewrite
            rules reason about: π for projection, σ for selection, ⋈ for a join, γ for
            grouping and τ for ordering.
          </p>
          <div className="table__wrap" style={{ padding: 'var(--s3)', maxHeight: 'none' }}>
            <code style={{ fontSize: 'var(--text-md)', wordBreak: 'break-word' }}>
              {algebra.notation}
            </code>
          </div>
          <h4 className="panel__heading" style={{ marginTop: 'var(--s5)' }}>
            As a tree
          </h4>
          <pre className="tree" style={{ border: '1px solid var(--border)', borderRadius: 6 }}>
            {algebra.tree}
          </pre>
        </div>
      );
    }

    case 'logical':
    case 'optimized':
    case 'physical': {
      if (tab === 'optimized') {
        return (
          <div className="panel" style={{ overflow: 'auto', width: '100%' }}>
            <PlanComparison
              optimization={success.optimization}
              highlightedPlanIds={highlightedPlanIds}
            />
          </div>
        );
      }

      const isPhysical = tab === 'physical';
      const graph = isPhysical
        ? physicalPlanToGraph(success.physicalPlan, 'phys')
        : logicalPlanToGraph(success.logicalPlan, 'logical');

      const selected = graph.nodes.find((node) => node.id === selectedNodeId) ?? null;
      const physicalNode = isPhysical
        ? findPhysicalNode(success.physicalPlan, selected?.data.planId ?? null)
        : null;

      return (
        <div className="graph">
          <PlanGraph
            graph={graph}
            selectedId={selectedNodeId}
            onSelect={onSelectNode}
            highlightedPlanIds={highlightedPlanIds}
            fitKey={`${tab}-${analysis.sql.length}-${graph.nodes.length}`}
            emptyTitle="This query produced no plan nodes"
          />
          <NodeDetailsPanel
            node={selected}
            physical={physicalNode}
            events={eventsForNode(success.optimization.events, selected?.data.planId ?? null)}
          />
        </div>
      );
    }

    case 'optimization':
      return (
        <div>
          <OptimizationTimeline
            optimization={success.optimization}
            selectedSequence={selectedEvent?.sequence ?? null}
            onSelectEvent={onSelectEvent}
          />
          {selectedEvent ? (
            <Note>
              Highlighting node{eventPlanIds(selectedEvent).length === 1 ? '' : 's'}{' '}
              {eventPlanIds(selectedEvent)
                .map((id) => `#${id}`)
                .join(', ')}{' '}
              in the Logical plan, Optimized plan and Physical plan tabs.{' '}
              <Tag tone="accent">from the engine&apos;s own event</Tag>
            </Note>
          ) : null}
        </div>
      );

    case 'cost':
      return <CostAnalysisPanel analysis={success} />;

    default:
      return <EmptyState title="Unknown tab" />;
  }
}

export { PlanNodeList };
