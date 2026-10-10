/**
 * Original logical plan beside the optimized one.
 *
 * Side by side on a wide screen, stacked below 1100px. Each line is one plan node,
 * indented the way the engine's own tree printers indent, and marked with what the diff
 * in `data/planDiff.ts` concluded — which is a statement about node identity, not about
 * position on screen.
 *
 * Colour is never the only signal: every changed line also carries a word
 * ("Moved", "Added by the optimizer") and the legend spells out both.
 */

import type { LogicalPlanNode, OptimizationResult } from '@engine/contract';

import { formatRows, truncate } from '../data/format';
import { diffPlans, treeIndent, type DiffedNode, type NodeChange } from '../data/planDiff';
import { Note, Tag } from './states';

export interface PlanComparisonProps {
  optimization: OptimizationResult;
  /** Plan ids to flag, when an optimization event is selected in the timeline. */
  highlightedPlanIds?: readonly number[];
}

const CHANGE_LABEL: Record<NodeChange, string> = {
  unchanged: '',
  moved: 'moved',
  added: 'added',
  removed: 'removed',
};

export function PlanComparison({
  optimization,
  highlightedPlanIds = [],
}: PlanComparisonProps) {
  const diff = diffPlans(
    optimization.originalPlan,
    optimization.optimizedPlan,
    optimization.events,
  );
  const highlighted = new Set(highlightedPlanIds);

  return (
    <div>
      <h3 className="panel__heading">Original plan vs optimized plan</h3>
      <p className="panel__sub">
        Nodes are matched by the identifier the engine assigns them, which survives a
        rewrite — so &ldquo;this node moved&rdquo; is something the two plans say, not a
        guess from two nodes being drawn in similar places.
      </p>

      <div className="legend" aria-hidden="false">
        <span>
          <Tag tone="ok">added</Tag> a node the optimizer introduced
        </span>
        <span>
          <Tag tone="warn">moved</Tag> the same node, under a different parent
        </span>
        <span>
          <Tag tone="danger">removed</Tag> present before, absent after
        </span>
        <span>unmarked — unchanged</span>
      </div>

      {diff.identical ? (
        <Note>
          The optimizer made no structural change to this plan. Nothing to compare —
          which is the correct answer for a query with nothing to push down, nothing to
          prune and no join order to choose.
        </Note>
      ) : (
        <div className="row">
          <Tag tone="ok">{diff.counts.added} added</Tag>
          <Tag tone="warn">{diff.counts.moved} moved</Tag>
          {diff.counts.removed > 0 ? (
            <Tag tone="danger">{diff.counts.removed} removed</Tag>
          ) : null}
          <Tag>{diff.counts.unchanged} unchanged</Tag>
        </div>
      )}

      <div className="side-by-side">
        <PlanColumn
          title="Original"
          subtitle="Straight from the planner, before any rule ran"
          nodes={diff.original}
          highlighted={highlighted}
        />
        <PlanColumn
          title="Optimized"
          subtitle="After predicate pushdown, column pruning and join ordering"
          nodes={diff.optimized}
          highlighted={highlighted}
        />
      </div>

      <Note>
        <p>
          <strong>One limitation, stated rather than hidden.</strong> When a
          conjunction is <em>split</em> across both inputs of a join, one conjunct keeps
          the original node&apos;s identifier and the other becomes a new node. The diff
          reports that honestly as one node moved and one added, which is exactly what
          the two plans contain — but it does not convey &ldquo;this filter was split in
          two&rdquo;.
        </p>
        <p>
          The Optimization tab does convey it, because the engine emits an event for the
          rewrite with its own explanation. That is the authoritative account of what
          happened; this view is the structural one.
        </p>
      </Note>
    </div>
  );
}

function PlanColumn({
  title,
  subtitle,
  nodes,
  highlighted,
}: {
  title: string;
  subtitle: string;
  nodes: readonly DiffedNode[];
  highlighted: Set<number>;
}) {
  return (
    <section className="side-by-side__column">
      <header className="side-by-side__title">
        <span>{title}</span>
        <span style={{ fontWeight: 400, color: 'var(--text-faint)', fontSize: '11px' }}>
          {nodes.length} nodes
        </span>
      </header>
      <p
        className="panel__sub"
        style={{ margin: 0, padding: 'var(--s2) var(--s3)', fontSize: '11px' }}
      >
        {subtitle}
      </p>
      <div className="tree" data-testid={`plan-tree-${title.toLowerCase()}`}>
        {nodes.map((entry, index) => (
          <PlanLine
            key={`${entry.node.id ?? 'x'}-${index}`}
            entry={entry}
            flagged={entry.node.id !== undefined && highlighted.has(entry.node.id)}
          />
        ))}
      </div>
    </section>
  );
}

function PlanLine({ entry, flagged }: { entry: DiffedNode; flagged: boolean }) {
  const { node, depth, change, note } = entry;
  const label = describeNode(node);
  const changeWord = CHANGE_LABEL[change];

  return (
    <span
      className={change === 'unchanged' ? 'tree__line' : `tree__line tree__line--${change}`}
      style={flagged ? { outline: '1px solid var(--accent)' } : undefined}
      title={note || undefined}
    >
      {treeIndent(depth)}
      {label}
      {node.estimates?.rows !== null && node.estimates?.rows !== undefined ? (
        <span style={{ color: 'var(--text-faint)' }}>
          {'  ≈'}
          {formatRows(node.estimates.rows)} rows
        </span>
      ) : null}
      {changeWord ? (
        <span style={{ color: 'var(--text-muted)' }}>{`  [${changeWord}]`}</span>
      ) : null}
    </span>
  );
}

/**
 * One line of text for a logical node.
 *
 * The engine already composes a label for every node, so this uses it rather than
 * reassembling one from the operator fields — the same reason the timeline shows
 * `reason` verbatim.
 */
export function describeNode(node: LogicalPlanNode): string {
  const id = typeof node.id === 'number' ? `#${node.id} ` : '';
  return `${id}${truncate(node.label || node.type, 64)}`;
}
