/**
 * The optimization timeline.
 *
 * ### Every entry here came from the engine
 *
 * The list is `optimization.events`, in the engine's own order, with the engine's own
 * `rule`, `outcome`, `reason`, `before` and `after` strings. There are no invented
 * stages: the brief's example timeline starts with "query parsed" and "logical plan
 * generated", and the engine emits no events for those, so this view does not pretend
 * it does. What it shows instead is a header stating the facts the engine *does*
 * report — how many passes ran, whether a fixpoint was reached, which rules fired —
 * and then the events.
 *
 * `reason` is composed by the C++ side from the structural facts of each rewrite, so it
 * is displayed verbatim. Reconstructing an explanation in TypeScript from the other
 * fields would be a second, worse explanation that could contradict the first.
 */

import type { OptimizationEvent, OptimizationResult } from '@engine/contract';

import { formatCost, formatRows, pluralize } from '../data/format';
import { EmptyState, Note, Tag } from './states';

export interface OptimizationTimelineProps {
  optimization: OptimizationResult;
  /** The event whose nodes are currently highlighted in the graph. */
  selectedSequence: number | null;
  onSelectEvent: (event: OptimizationEvent | null) => void;
}

function outcomeTone(outcome: string): 'ok' | 'warn' | 'accent' | undefined {
  switch (outcome) {
    case 'Blocked':
      return 'warn';
    case 'Pushed':
    case 'ColumnsPruned':
    case 'MergedIntoJoin':
    case 'FiltersMerged':
    case 'JoinReordered':
      return 'ok';
    case 'PhysicalOperatorSelected':
      return 'accent';
    default:
      return undefined;
  }
}

export function OptimizationTimeline({
  optimization,
  selectedSequence,
  onSelectEvent,
}: OptimizationTimelineProps) {
  const { events, summary } = optimization;

  return (
    <div>
      <h3 className="panel__heading">What the optimizer did</h3>
      <p className="panel__sub">
        Every entry below is an event the engine emitted, in the order it happened, with
        the engine&apos;s own explanation. Click one to highlight the nodes it touched
        in the plan graphs.
      </p>

      <div className="row">
        <Tag>{pluralize(summary.passes, 'pass', 'passes')}</Tag>
        <Tag tone={summary.reachedFixpoint ? 'ok' : 'warn'}>
          {summary.reachedFixpoint ? 'Reached a fixpoint' : 'Stopped at the pass limit'}
        </Tag>
        <Tag>{pluralize(events.length, 'event')}</Tag>
        {summary.rulesApplied.map((rule) => (
          <Tag key={rule} tone="accent">
            {rule}
          </Tag>
        ))}
        {summary.blocked > 0 ? (
          <Tag tone="warn">{pluralize(summary.blocked, 'blocked predicate')}</Tag>
        ) : null}
      </div>

      {/* A fallback means a rule produced an invalid plan and the original was kept.
          It should never happen, so it is reported loudly rather than swallowed. */}
      {summary.fellBack ? (
        <Note tone="warn">
          <p>
            <strong>The optimizer fell back to the original plan.</strong> A rule
            produced a plan that failed validation, so the unoptimized plan was kept.
            Returning a slower plan is acceptable; returning a wrong one is not.
          </p>
          {summary.validationErrors.length > 0 ? (
            <ul style={{ margin: 0, paddingLeft: 'var(--s4)' }}>
              {summary.validationErrors.map((error, index) => (
                <li key={index} className="mono">
                  {error}
                </li>
              ))}
            </ul>
          ) : null}
        </Note>
      ) : null}

      {!summary.costEstimatesAreReal ? (
        <Note tone="warn">
          Cost-based decisions were ranked by <code>{summary.costEstimator}</code>, whose
          numbers are placeholders rather than estimates. Any ordering below was not
          chosen on cost.
        </Note>
      ) : null}

      {events.length === 0 ? (
        <EmptyState title="The optimizer changed nothing">
          <p>
            No rule applied to this query. That is a real outcome, not a missing
            feature — a single-table query with no predicates has nothing to push down,
            nothing to prune and no join order to choose.
          </p>
        </EmptyState>
      ) : (
        <ol className="timeline" data-testid="optimization-timeline">
          {events.map((event) => {
            const selected = event.sequence === selectedSequence;
            return (
              <li className="timeline__item" key={event.sequence}>
                <span className="timeline__ordinal" aria-hidden="true">
                  {event.sequence}
                </span>
                <div className="timeline__body">
                  <div className="timeline__head">
                    <span className="timeline__rule">{event.rule}</span>
                    <Tag tone={outcomeTone(event.outcome)}>{event.outcome}</Tag>
                    <Tag title="Which optimizer pass this happened in">
                      pass {event.pass}
                    </Tag>
                    {event.predicate ? (
                      <code className="mono" style={{ color: 'var(--text-muted)' }}>
                        {event.predicate}
                      </code>
                    ) : null}
                    <span className="toolbar__spacer" />
                    {/* Only offered when the engine gave node references to highlight.
                        A button that highlighted nothing would be a lie about the data. */}
                    {hasNodeReferences(event) ? (
                      <button
                        type="button"
                        className="button button--sm"
                        aria-pressed={selected}
                        onClick={() => onSelectEvent(selected ? null : event)}
                      >
                        {selected ? 'Clear highlight' : 'Highlight nodes'}
                      </button>
                    ) : null}
                  </div>

                  <p className="timeline__reason">{event.reason}</p>

                  {event.before || event.after ? (
                    <div className="timeline__ba">
                      {event.before ? (
                        <code>
                          <span style={{ color: 'var(--text-faint)' }}>before </span>
                          {event.before}
                        </code>
                      ) : null}
                      {event.after ? (
                        <code>
                          <span style={{ color: 'var(--text-faint)' }}>after&nbsp; </span>
                          {event.after}
                        </code>
                      ) : null}
                    </div>
                  ) : null}

                  {event.costImpact ? <CostImpact impact={event.costImpact} /> : null}
                </div>
              </li>
            );
          })}
        </ol>
      )}
    </div>
  );
}

/**
 * The engine's own before/after figures for one event.
 *
 * Shown as two labelled numbers, never as a percentage or a saving. A row-count drop
 * is not a cost saving, and the cost pair on an operator-selection event is the cost of
 * the candidate *not* taken — which a "% improvement" would turn into nonsense.
 */
function CostImpact({
  impact,
}: {
  impact: NonNullable<OptimizationEvent['costImpact']>;
}) {
  const hasRows = impact.rowsBefore !== null || impact.rowsAfter !== null;
  const hasCost = impact.costBefore !== null || impact.costAfter !== null;
  if (!hasRows && !hasCost) return null;

  return (
    <div className="row" style={{ marginTop: 'var(--s2)', marginBottom: 0 }}>
      {hasRows ? (
        <Tag title="Estimated rows at this point in the plan, before and after">
          rows {formatRows(impact.rowsBefore)} → {formatRows(impact.rowsAfter)}
        </Tag>
      ) : null}
      {hasCost ? (
        <Tag title="Our cost units. For an operator selection, 'before' is the candidate that was not chosen.">
          cost {formatCost(impact.costBefore)} → {formatCost(impact.costAfter)}
        </Tag>
      ) : null}
    </div>
  );
}

/** Does this event name any node a graph could highlight? */
export function hasNodeReferences(event: OptimizationEvent): boolean {
  if ((event.affectedNodes ?? []).length > 0) return true;
  return typeof event.fromNode === 'number' || typeof event.toNode === 'number';
}

/** The plan ids an event refers to, de-duplicated. */
export function eventPlanIds(event: OptimizationEvent | null): number[] {
  if (!event) return [];
  const ids = new Set<number>();
  for (const id of event.affectedNodes ?? []) ids.add(id);
  if (typeof event.fromNode === 'number') ids.add(event.fromNode);
  if (typeof event.toNode === 'number') ids.add(event.toNode);
  return [...ids];
}
