/**
 * The overview tab: what happened to this query, in one screen.
 *
 * It is the first thing a user sees after pressing Analyze, so it answers the three
 * questions in order — did it work, what did the optimizer do, and how much of the
 * result rests on real statistics — and then points at the tab that goes deeper.
 */

import type { QueryAnalysisSuccess } from '@engine/contract';

import {
  CONFIDENCE_LABEL,
  confidenceTone,
  formatCost,
  formatRows,
  pluralize,
} from '../data/format';
import { Note, Stat, Tag } from './states';

export interface OverviewPanelProps {
  analysis: QueryAnalysisSuccess;
  engineVersion: string;
  contractVersion: number;
  onGoToTab: (tab: 'optimized' | 'cost' | 'postgres' | 'optimization') => void;
}

export function OverviewPanel({
  analysis,
  engineVersion,
  contractVersion,
  onGoToTab,
}: OverviewPanelProps) {
  const { costSummary, optimization } = analysis;
  const summary = optimization.summary;

  return (
    <div>
      <h3 className="panel__heading">Query overview</h3>
      <p className="panel__sub">
        Parsed, bound, planned, optimized and costed by the C++ engine running in your
        browser as WebAssembly. Nothing was executed and no database was contacted.
      </p>

      <div className="cards">
        <Stat label="Estimated rows out" value={formatRows(costSummary.estimatedRows)} unit="rows" />
        <Stat
          label="Estimated total cost"
          value={formatCost(costSummary.estimatedTotalCost)}
          unit="our cost units"
        />
        <Stat
          label="Optimizer events"
          value={String(optimization.events.length)}
          unit={`${pluralize(summary.passes, 'pass', 'passes')}${
            summary.reachedFixpoint ? ', fixpoint reached' : ', stopped at the limit'
          }`}
        />
        <Stat
          label="Confidence"
          value={CONFIDENCE_LABEL[costSummary.confidence] ?? costSummary.confidence}
          text
          unit={costSummary.statisticsSource}
        />
        <Stat
          label="Plan size"
          value={`${costSummary.logicalNodeCount} → ${costSummary.physicalNodeCount}`}
          unit="logical → physical nodes"
        />
        <Stat label="Statement" value={analysis.statementKind} text unit={`engine ${engineVersion}`} />
      </div>

      <div className="row">
        {summary.rulesApplied.length > 0 ? (
          summary.rulesApplied.map((rule) => (
            <Tag key={rule} tone="accent">
              {rule}
            </Tag>
          ))
        ) : (
          <Tag>no rule applied</Tag>
        )}
        <Tag tone={confidenceTone(costSummary.confidence)}>
          {costSummary.anyDefaultedEstimate
            ? 'some estimates used documented defaults'
            : 'every estimate came from statistics'}
        </Tag>
        {analysis.executesQuery ? (
          <Tag tone="warn">this statement would execute the query if run</Tag>
        ) : null}
        <Tag title="The serialized contract this UI was built against">
          contract v{contractVersion}
        </Tag>
      </div>

      {/* Warnings from the engine, verbatim. The sample-statistics one in particular
          is the difference between a demonstration and a misleading claim. */}
      {analysis.warnings.length > 0 ? (
        <Note tone="warn">
          <p>
            <strong>The engine attached caveats to this analysis:</strong>
          </p>
          <ul style={{ margin: 0, paddingLeft: 'var(--s4)' }}>
            {analysis.warnings.map((warning, index) => (
              <li key={index}>{warning}</li>
            ))}
          </ul>
        </Note>
      ) : null}

      <h4 className="panel__heading" style={{ marginTop: 'var(--s5)' }}>
        Where to look next
      </h4>
      <div className="row">
        <button type="button" className="button" onClick={() => onGoToTab('optimized')}>
          See what the optimizer changed
        </button>
        <button type="button" className="button" onClick={() => onGoToTab('optimization')}>
          Read the rule-by-rule account
        </button>
        <button type="button" className="button" onClick={() => onGoToTab('cost')}>
          Break the cost down
        </button>
        <button type="button" className="button" onClick={() => onGoToTab('postgres')}>
          Compare with PostgreSQL
        </button>
      </div>

      <Note>
        <p>
          <strong>These numbers are estimates, not measurements.</strong> Nothing has
          run. The cost units belong to this model alone — they are not milliseconds,
          not I/O operations, and not comparable with PostgreSQL&apos;s cost numbers.
        </p>
        <p>
          To see how far off an estimate actually is, use the PostgreSQL tab and ask for
          actual row counts. That is the only place on this screen where a measured
          value appears.
        </p>
      </Note>
    </div>
  );
}
