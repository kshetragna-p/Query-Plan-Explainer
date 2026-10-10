/**
 * The cost analysis view.
 *
 * ### What is charted and what is not
 *
 * A horizontal bar chart of per-operator cost, which the brief suggests and which is
 * the right form here: one quantity, a handful of labelled categories, and the
 * comparison that matters is "which operator dominates". Bars are drawn as styled divs
 * rather than through a charting library — a single-series bar chart does not justify
 * a dependency, and these inherit the theme tokens for free.
 *
 * There is **no chart comparing our cost with PostgreSQL's**, and no percentage
 * improvement anywhere. Putting two unrelated scales on one axis would make a
 * meaningless comparison look like a finding, which is the exact failure the
 * `Measurement` type in C++ exists to prevent. The PostgreSQL tab shows both numbers
 * side by side, separately labelled, and divides only row counts.
 */

import type { PhysicalPlanNode, QueryAnalysisSuccess } from '@engine/contract';

import {
  CONFIDENCE_LABEL,
  confidenceTone,
  formatCost,
  formatRows,
  isPresent,
} from '../data/format';
import { familyColor, operatorMeta } from '../data/operators';
import { Note, Stat, Tag } from './states';

export interface CostAnalysisPanelProps {
  analysis: QueryAnalysisSuccess;
}

interface OperatorCost {
  key: string;
  label: string;
  family: ReturnType<typeof operatorMeta>['family'];
  operatorOnly: number;
  total: number;
  startup: number;
  rows: number | null;
  confidence: string | null;
}

/** Flatten the physical plan into one row per operator, in plan order. */
function collectCosts(
  node: PhysicalPlanNode | null | undefined,
  out: OperatorCost[] = [],
): OperatorCost[] {
  if (!node) return out;
  const meta = operatorMeta(node.type);
  out.push({
    key: `${node.id}-${node.type}`,
    label: `#${node.id} ${meta.short}${node.alias ? ` (${node.alias})` : ''}`,
    family: meta.family,
    // `operatorOnlyCost` is cumulative minus children, which the engine computes. It
    // is the figure that makes a bar chart meaningful: cumulative costs would make
    // every parent look more expensive than every child by construction.
    operatorOnly: isPresent(node.operatorOnlyCost) ? node.operatorOnlyCost : 0,
    total: node.cost?.totalCost ?? 0,
    startup: node.cost?.startupCost ?? 0,
    rows: node.cardinality?.estimatedRows ?? null,
    confidence: node.cardinality?.confidence ?? null,
  });
  for (const child of node.children ?? []) collectCosts(child, out);
  return out;
}

export function CostAnalysisPanel({ analysis }: CostAnalysisPanelProps) {
  const { costSummary, physicalPlan, physicalOperatorSelection } = analysis;
  const costs = collectCosts(physicalPlan);
  // Magnitudes, because one operator can have a NEGATIVE own cost: a LIMIT stops its
  // child early, so the work it avoids exceeds the work it does. Scaling by the
  // signed maximum would have drawn that bar at the minimum width and left the
  // figure beside it unexplained.
  const maximum = costs.reduce((most, row) => Math.max(most, Math.abs(row.operatorOnly)), 0);
  const anyAvoided = costs.some((row) => row.operatorOnly < 0);

  return (
    <div>
      <h3 className="panel__heading">Cost analysis</h3>
      <p className="panel__sub">
        Every figure here is an <strong>estimate</strong> produced by this engine&apos;s
        cost model before anything ran. The units are internal to that model: not
        milliseconds, not I/O operations, and not comparable with any other
        system&apos;s cost numbers.
      </p>

      <div className="cards">
        <Stat label="Estimated rows out" value={formatRows(costSummary.estimatedRows)} unit="rows" />
        <Stat
          label="Estimated total cost"
          value={formatCost(costSummary.estimatedTotalCost)}
          unit="our cost units"
        />
        <Stat
          label="Estimated startup cost"
          value={formatCost(costSummary.estimatedStartupCost)}
          unit="before the first row"
        />
        <Stat
          label="Confidence"
          value={CONFIDENCE_LABEL[costSummary.confidence] ?? costSummary.confidence}
          text
          unit={costSummary.anyDefaultedEstimate ? 'at least one default was used' : 'no defaults'}
        />
        <Stat label="Statistics" value={costSummary.statisticsSource} text />
        <Stat
          label="Plan size"
          value={`${costSummary.physicalNodeCount} physical`}
          text
          unit={`${costSummary.logicalNodeCount} logical nodes`}
        />
      </div>

      {/* The single most important caveat in the whole UI, and the one most likely to
          be the difference between a useful demo and a misleading one. */}
      {costSummary.usingSampleStatistics ? (
        <Note tone="warn">
          These estimates use the <strong>built-in sample statistics</strong>, which
          describe a fixture database — not any database you are connected to. They are
          correct arithmetic over the wrong numbers. Connect a database and use the
          PostgreSQL tab to estimate from real statistics.
        </Note>
      ) : null}

      <h4 className="panel__heading" style={{ marginTop: 'var(--s5)' }}>
        Cost per operator
      </h4>
      <p className="panel__sub">
        Each bar is one operator&apos;s own cost — its cumulative cost minus its
        children&apos;s — so a parent does not appear expensive merely for sitting above
        expensive children.
        {anyAvoided ? (
          <>
            {' '}
            One operator here has a <strong>negative</strong> own cost, drawn in a
            different colour: a <code>LIMIT</code> stops its child before the child has
            finished, so it avoids more work than it performs. That is the same
            arithmetic PostgreSQL&apos;s <code>EXPLAIN</code> shows when a Limit node
            reports a lower total cost than the node beneath it.
          </>
        ) : null}
      </p>

      {costs.length === 0 ? (
        <Note>This plan has no physical operators to chart.</Note>
      ) : (
        <div className="bars" role="table" aria-label="Cost per operator">
          {costs.map((row) => (
            <div className="bars__row" key={row.key} role="row">
              <span className="bars__label" role="cell" title={row.label}>
                {row.label}
              </span>
              <div className="bars__track" role="cell">
                <div
                  className="bars__fill"
                  style={{
                    width:
                      maximum > 0
                        ? `${Math.max(2, (Math.abs(row.operatorOnly) / maximum) * 100)}%`
                        : '2px',
                    // A negative own cost is work avoided, not work done. Drawing it
                    // in the operator's own colour would say the opposite.
                    background: row.operatorOnly < 0 ? 'var(--ok)' : familyColor(row.family),
                  }}
                />
              </div>
              {/* The number is beside the bar, so the chart is readable without
                  estimating lengths by eye — and usable by a screen reader. */}
              <span className="bars__value" role="cell">
                {row.operatorOnly < 0
                  ? `−${formatCost(Math.abs(row.operatorOnly))} avoided`
                  : formatCost(row.operatorOnly)}
              </span>
            </div>
          ))}
        </div>
      )}

      <h4 className="panel__heading" style={{ marginTop: 'var(--s5)' }}>
        Per-operator detail
      </h4>
      <div className="table__wrap">
        <table className="table">
          <thead>
            <tr>
              <th>Operator</th>
              <th className="num">Estimated rows</th>
              <th className="num">Own cost</th>
              <th className="num">Startup</th>
              <th className="num">Cumulative</th>
              <th>Confidence</th>
            </tr>
          </thead>
          <tbody>
            {costs.map((row) => (
              <tr key={`detail-${row.key}`}>
                <td>{row.label}</td>
                <td className="num">{formatRows(row.rows)}</td>
                <td className="num">
                  {row.operatorOnly < 0 ? (
                    <span
                      style={{ color: 'var(--ok)' }}
                      title="Negative: this operator stops its child early, so it avoids more work than it does."
                    >
                      −{formatCost(Math.abs(row.operatorOnly))}
                    </span>
                  ) : (
                    formatCost(row.operatorOnly)
                  )}
                </td>
                <td className="num">{formatCost(row.startup)}</td>
                <td className="num">{formatCost(row.total)}</td>
                <td>
                  {row.confidence ? (
                    <Tag tone={confidenceTone(row.confidence)}>
                      {CONFIDENCE_LABEL[row.confidence] ?? row.confidence}
                    </Tag>
                  ) : (
                    <span style={{ color: 'var(--text-faint)' }}>—</span>
                  )}
                </td>
              </tr>
            ))}
          </tbody>
        </table>
      </div>

      {/* Why each operator was chosen, from the engine's own selection events. */}
      {physicalOperatorSelection.length > 0 ? (
        <>
          <h4 className="panel__heading" style={{ marginTop: 'var(--s5)' }}>
            Why these operators
          </h4>
          <p className="panel__sub">
            The planner generated candidates, costed them, and kept the cheapest. These
            are its own reasons, including the cost of the candidate it rejected.
          </p>
          <ul className="timeline" style={{ listStyle: 'none' }}>
            {physicalOperatorSelection.map((event) => (
              <li className="timeline__item" key={`sel-${event.sequence}`}>
                <div className="timeline__body">
                  <div className="timeline__head">
                    <span className="timeline__rule">{event.after || event.rule}</span>
                    {event.costImpact &&
                    isPresent(event.costImpact.costBefore) &&
                    isPresent(event.costImpact.costAfter) ? (
                      <Tag title="Our cost units. 'rejected' is the candidate that was not chosen.">
                        chosen {formatCost(event.costImpact.costAfter)} · rejected{' '}
                        {formatCost(event.costImpact.costBefore)}
                      </Tag>
                    ) : null}
                  </div>
                  <p className="timeline__reason">{event.reason}</p>
                </div>
              </li>
            ))}
          </ul>
        </>
      ) : null}

      {analysis.warnings.length > 0 ? (
        <Note tone="warn">
          <p>
            <strong>Caveats the engine attached to these numbers:</strong>
          </p>
          <ul style={{ margin: 0, paddingLeft: 'var(--s4)' }}>
            {analysis.warnings.map((warning, index) => (
              <li key={index}>{warning}</li>
            ))}
          </ul>
        </Note>
      ) : null}
    </div>
  );
}
