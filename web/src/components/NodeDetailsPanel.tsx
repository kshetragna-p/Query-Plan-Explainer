/**
 * Everything the engine knows about one selected operator.
 *
 * Two rules, both from §6 of the brief and both easy to break by accident:
 *
 * 1. **A field that is not in the response is shown as "Not available"**, never as 0,
 *    never as an empty row, and never omitted so the user cannot tell whether it was
 *    asked for. `formatRows` and friends enforce this; this component never formats a
 *    number itself.
 *
 * 2. **An estimate is never labelled as a measurement.** Each figure's row says who
 *    produced it and in what unit: our estimate in our cost units, PostgreSQL's
 *    estimate in its own, and PostgreSQL's measurements as the only measured values on
 *    screen. The headings are not decoration — they are the distinction.
 */

import type { OptimizationEvent, PhysicalPlanNode, SchemaColumn } from '@engine/contract';

import {
  CONFIDENCE_LABEL,
  confidenceTone,
  formatCost,
  formatMs,
  formatRows,
  NOT_AVAILABLE,
  orNotAvailable,
} from '../data/format';
import { operatorMeta } from '../data/operators';
import type { PlanFlowNode } from '../data/planGraph';
import { EmptyState, Tag } from './states';

export interface NodeDetailsPanelProps {
  node: PlanFlowNode | null;
  /** The matching physical node, when the selected node belongs to a physical plan. */
  physical?: PhysicalPlanNode | null;
  /** Events whose `affectedNodes` include this node, from the engine. */
  events?: readonly OptimizationEvent[];
  outputSchema?: readonly SchemaColumn[];
}

export function NodeDetailsPanel({
  node,
  physical,
  events = [],
  outputSchema,
}: NodeDetailsPanelProps) {
  if (!node) {
    return (
      // The same test id as the populated branch: it is the same panel, and a test
      // that could only find it when something was selected could not check that a
      // new analysis clears the selection.
      <aside className="details" aria-label="Operator details" data-testid="node-details">
        <div className="details__empty">
          Select a node in the graph to see its expressions, estimates and cost
          breakdown.
        </div>
      </aside>
    );
  }

  const meta = operatorMeta(node.data.operator);
  const isPostgres = node.data.side === 'postgres';
  const schema = outputSchema ?? physical?.outputSchema;

  return (
    <aside className="details" aria-label="Operator details" data-testid="node-details">
      <h3 className="panel__heading">{node.data.short}</h3>
      <p className="panel__sub">{meta.description}</p>

      <dl>
        <dt>Operator</dt>
        <dd>{node.data.operator}</dd>

        {node.data.planId !== null ? (
          <>
            <dt>Node id</dt>
            <dd>#{node.data.planId}</dd>
          </>
        ) : null}

        {node.data.logicalNodeId !== null ? (
          <>
            <dt>Implements logical node</dt>
            <dd>#{node.data.logicalNodeId}</dd>
          </>
        ) : null}

        {node.data.detail ? (
          <>
            <dt>Detail</dt>
            <dd>{node.data.detail}</dd>
          </>
        ) : null}

        {physical?.table ? (
          <>
            <dt>Relation</dt>
            <dd>
              {physical.table}
              {physical.alias && physical.alias !== physical.table
                ? ` AS ${physical.alias}`
                : ''}
            </dd>
          </>
        ) : null}

        {physical?.joinType ? (
          <>
            <dt>Join type</dt>
            <dd>{physical.joinType}</dd>
          </>
        ) : null}

        {physical?.buildSide ? (
          <>
            <dt>Hash table built on</dt>
            <dd>
              {physical.buildSide} input
              <span style={{ color: 'var(--text-faint)' }}>
                {' '}
                — the build side is read completely before the probe starts
              </span>
            </dd>
          </>
        ) : null}

        {physical?.outerSide ? (
          <>
            <dt>Loop driven by</dt>
            <dd>{physical.outerSide} input</dd>
          </>
        ) : null}

        {typeof physical?.pageCount === 'number' ? (
          <>
            <dt>Pages</dt>
            <dd>{formatRows(physical.pageCount)}</dd>
          </>
        ) : null}
      </dl>

      {/* -------------------------------------------------------- cardinality -- */}
      <div className="details__section">
        <h4>{isPostgres ? "PostgreSQL's estimate" : 'Estimated cardinality'}</h4>
        <dl>
          <dt>Rows</dt>
          <dd>{formatRows(node.data.rows)}</dd>

          {node.data.confidence ? (
            <>
              <dt>Confidence</dt>
              <dd>
                <Tag tone={confidenceTone(node.data.confidence)}>
                  {CONFIDENCE_LABEL[node.data.confidence] ?? node.data.confidence}
                </Tag>
              </dd>
            </>
          ) : null}

          {physical?.cardinality?.derivation ? (
            <>
              <dt>How that number was reached</dt>
              {/* The engine composes this string from the formula it applied, so it is
                  safe to show verbatim and does not need reconstructing here. */}
              <dd className="prose">{physical.cardinality.derivation}</dd>
            </>
          ) : null}
        </dl>
      </div>

      {/* --------------------------------------------------------------- cost -- */}
      <div className="details__section">
        <h4>
          {isPostgres ? "PostgreSQL's estimated cost" : 'Estimated cost'}
          <span style={{ color: 'var(--text-faint)', fontWeight: 400 }}>
            {isPostgres ? ' (PostgreSQL cost units)' : ' (our cost units)'}
          </span>
        </h4>
        <dl>
          <dt>Startup</dt>
          <dd>{formatCost(node.data.startupCost)}</dd>
          <dt>Total</dt>
          <dd>{formatCost(node.data.totalCost)}</dd>
          {typeof physical?.operatorOnlyCost === 'number' ? (
            physical.operatorOnlyCost < 0 ? (
              <>
                {/* Negative is meaningful rather than a glitch: this operator stops
                    its child early, so the work it avoids exceeds the work it does.
                    Labelling it "this operator alone: −249.97" would read as a bug. */}
                <dt>Work this operator avoids</dt>
                <dd>
                  {formatCost(Math.abs(physical.operatorOnlyCost))}
                  <div className="prose" style={{ color: 'var(--text-muted)' }}>
                    It stops its input before the input has finished, so the plan costs
                    less than running that input to completion.
                  </div>
                </dd>
              </>
            ) : (
              <>
                <dt>This operator alone</dt>
                <dd>{formatCost(physical.operatorOnlyCost)}</dd>
              </>
            )
          ) : null}
        </dl>
        <p className="panel__sub" style={{ marginTop: 'var(--s2)', marginBottom: 0 }}>
          {isPostgres
            ? "PostgreSQL's cost units. Not comparable with ours."
            : 'Internal to this model: not milliseconds, not I/O operations, and not ' +
              "comparable with PostgreSQL's cost numbers."}
        </p>
      </div>

      {/* ---------------------------------------------------- cost breakdown -- */}
      {physical?.costBreakdown && physical.costBreakdown.length > 0 ? (
        <div className="details__section">
          <h4>Cost breakdown</h4>
          <table className="table">
            <thead>
              <tr>
                <th>Component</th>
                <th className="num">Cost</th>
              </tr>
            </thead>
            <tbody>
              {physical.costBreakdown.map((component) => (
                <tr key={component.label}>
                  <td>
                    {component.label}
                    {component.formula ? (
                      <div style={{ color: 'var(--text-faint)' }} className="mono">
                        {component.formula}
                      </div>
                    ) : null}
                  </td>
                  <td className="num">{formatCost(component.value)}</td>
                </tr>
              ))}
            </tbody>
          </table>
        </div>
      ) : null}

      {/* ------------------------------------------------- rejected candidates -- */}
      {physical?.rejectedAlternatives && physical.rejectedAlternatives.length > 0 ? (
        <div className="details__section">
          <h4>Rejected alternatives</h4>
          <p className="panel__sub">
            Operators the planner generated, costed, and did not choose.
          </p>
          {physical.rejectedAlternatives.map((alternative) => (
            <dl key={alternative.type}>
              <dt>{alternative.type}</dt>
              <dd>
                {formatCost(alternative.cost?.totalCost)}
                <div className="prose" style={{ color: 'var(--text-muted)' }}>
                  {alternative.reason}
                </div>
              </dd>
            </dl>
          ))}
        </div>
      ) : null}

      {/* ------------------------------------------------------- measurements -- */}
      {node.data.actualRows !== null || node.data.actualTimeMs !== null ? (
        <div className="details__section">
          <h4>Measured by PostgreSQL</h4>
          <dl>
            <dt>Actual rows (rows × loops)</dt>
            <dd>{formatRows(node.data.actualRows)}</dd>
            <dt>Actual time</dt>
            <dd>{formatMs(node.data.actualTimeMs)}</dd>
          </dl>
          <p className="panel__sub" style={{ marginBottom: 0 }}>
            The only measured values on this screen. Everything above is an estimate.
          </p>
        </div>
      ) : null}

      {/* ----------------------------------------------------------- schema -- */}
      {schema && schema.length > 0 ? (
        <div className="details__section">
          <h4>Output schema</h4>
          <table className="table">
            <tbody>
              {schema.map((column, index) => (
                <tr key={`${column.name}-${index}`}>
                  <td className="mono">{orNotAvailable(column.name)}</td>
                  <td className="mono" style={{ color: 'var(--text-faint)' }}>
                    {orNotAvailable(column.type)}
                  </td>
                </tr>
              ))}
            </tbody>
          </table>
        </div>
      ) : null}

      {/* -------------------------------------------- optimization events -- */}
      {events.length > 0 ? (
        <div className="details__section">
          <h4>Optimization events affecting this node</h4>
          <ul style={{ margin: 0, paddingLeft: 'var(--s4)' }}>
            {events.map((event) => (
              <li key={event.sequence} style={{ marginBottom: 'var(--s2)' }}>
                <strong>{event.rule}</strong>{' '}
                <Tag tone="accent">{event.outcome}</Tag>
                <div style={{ color: 'var(--text-muted)' }}>{event.reason}</div>
              </li>
            ))}
          </ul>
        </div>
      ) : null}

      {!physical && !isPostgres ? (
        <div className="details__section">
          <p className="panel__sub" style={{ marginBottom: 0 }}>
            This is a logical operator, so it has no algorithm and no cost breakdown —
            those are physical decisions. {NOT_AVAILABLE} is shown for anything the
            logical plan does not carry.
          </p>
        </div>
      ) : null}
    </aside>
  );
}

/** Find a physical node by its plan id. Null when the plan has no such node. */
export function findPhysicalNode(
  root: PhysicalPlanNode | null | undefined,
  planId: number | null,
): PhysicalPlanNode | null {
  if (!root || planId === null) return null;
  if (root.id === planId) return root;
  for (const child of root.children ?? []) {
    const found = findPhysicalNode(child, planId);
    if (found) return found;
  }
  return null;
}

/** Events the engine says touched this node. Nothing is inferred. */
export function eventsForNode(
  events: readonly OptimizationEvent[] | undefined,
  planId: number | null,
): OptimizationEvent[] {
  if (!events || planId === null) return [];
  return events.filter(
    (event) =>
      event.fromNode === planId ||
      event.toNode === planId ||
      (event.affectedNodes ?? []).includes(planId),
  );
}

export function EmptyDetails() {
  return <EmptyState title="Nothing selected" />;
}
