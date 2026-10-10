/**
 * The left column: editor, controls, sample description, and the feedback that comes
 * back from the engine.
 *
 * The validation feedback is worth a note. It comes from two different places and the
 * difference matters:
 *
 *   - `qpe_check_policy`, called as the user types, is **advisory**. It is what lets the
 *     editor say "this is a DROP, the database features will refuse it" before anything
 *     is sent. It is not a security control and the UI says so, because the gate that
 *     protects the database runs server-side in C++.
 *
 *   - The analysis result itself, which carries the engine's real diagnostics with a
 *     line, a column and a caret. Those are rendered in a `<pre>` so the caret stays
 *     under the token it points at.
 */

import type { ReactNode } from 'react';

import type { PolicyVerdict, QueryAnalysisResult } from '@engine/contract';

import type { SampleQuery } from '../data/samples';
import type { AnalysisState } from '../engine/useAnalysis';
import { ErrorPanel, Tag } from './states';

export interface QueryWorkspaceProps {
  sql: string;
  onSqlChange: (sql: string) => void;
  onAnalyze: () => void;
  onClear: () => void;
  onReset: () => void;
  analysis: AnalysisState;
  /** The advisory verdict for the current text. Null while the engine is loading. */
  policy: PolicyVerdict | null;
  sample: SampleQuery | null;
  engineReady: boolean;
  /** The editor itself, injected so tests can supply a textarea instead. */
  children: ReactNode;
}

export function QueryWorkspace({
  sql,
  onAnalyze,
  onClear,
  onReset,
  analysis,
  policy,
  sample,
  engineReady,
  children,
}: QueryWorkspaceProps) {
  const empty = sql.trim() === '';
  const busy = analysis.status === 'analyzing';

  return (
    <div className="editor">
      <div className="editor__label">
        <span>SQL</span>
        <span className="toolbar__spacer" />
        <span style={{ textTransform: 'none', letterSpacing: 0 }}>
          Ctrl/Cmd + Enter to analyze
        </span>
      </div>

      <div className="editor__surface">{children}</div>

      <div className="toolbar">
        <button
          type="button"
          className="button button--primary"
          onClick={onAnalyze}
          disabled={!engineReady || busy || empty}
          title={
            !engineReady
              ? 'The engine is still loading'
              : empty
                ? 'Write a query first'
                : 'Parse, plan, optimize and cost this query'
          }
          data-testid="analyze-button"
        >
          {busy ? 'Analyzing…' : 'Analyze query'}
        </button>

        <button
          type="button"
          className="button"
          onClick={onClear}
          disabled={empty && analysis.status === 'idle'}
          title="Empty the editor and clear the results"
        >
          Clear
        </button>

        <button
          type="button"
          className="button"
          onClick={onReset}
          title="Put back the sample query this started with"
        >
          Reset
        </button>

        <span className="toolbar__spacer" />

        {/* The advisory check. Only shown when it has something to say. */}
        {policy && !policy.allowed && !empty ? (
          <Tag tone="warn" title={policy.advisoryOnly}>
            {policy.kind} — the database features will refuse this
          </Tag>
        ) : null}
        {policy?.executesQuery ? (
          <Tag tone="warn" title="EXPLAIN ANALYZE runs the query.">
            would execute
          </Tag>
        ) : null}
      </div>

      {sample ? (
        <div className="sample">
          <strong>{sample.label}</strong>
          <p className="sample__note">{sample.demonstrates}</p>
        </div>
      ) : null}

      <AnalysisFeedback analysis={analysis} />
    </div>
  );
}

/**
 * What came back.
 *
 * A rejected query is not a crash and is not styled like one: the engine refusing
 * `LEFT JOIN` because it is outside the frozen subset is the engine working correctly,
 * so it is a warning with the diagnostic, not a red failure.
 */
function AnalysisFeedback({ analysis }: { analysis: AnalysisState }) {
  if (analysis.status === 'idle' || analysis.status === 'analyzing') return null;

  if (analysis.status === 'crashed') {
    return (
      <ErrorPanel
        title="The engine failed"
        message={analysis.message}
        detail={'This is a bug rather than a rejected query. The SQL above is unchanged.'}
      />
    );
  }

  const result: QueryAnalysisResult = analysis.result;
  if (result.success) {
    return (
      <div className="feedback feedback--ok" role="status">
        <div className="feedback__title">Analyzed</div>
        <div>
          {result.statementKind} · {result.costSummary.physicalNodeCount} physical
          operators · estimates from {result.costSummary.statisticsSource}
        </div>
      </div>
    );
  }

  // A failed analysis. The diagnostics carry the caret, so they go in a <pre>.
  // `rendered` already carries the caret under the offending span, composed by the
  // engine. Falling back to `message` keeps a diagnostic visible if a future stage
  // emits one without the rendered form.
  const diagnostics = (result.diagnostics ?? [])
    .map((diagnostic) => diagnostic.rendered || diagnostic.message)
    .filter((text): text is string => Boolean(text));

  return (
    <ErrorPanel
      title={errorTitle(result.error.type)}
      message={result.error.message}
      detail={diagnostics.length > 0 ? diagnostics.join('\n\n') : (result.error.hint ?? null)}
      tone={result.error.type === 'InternalError' ? 'error' : 'warn'}
    >
      {result.error.hint && diagnostics.length > 0 ? (
        <p style={{ margin: 'var(--s2) 0 0' }}>{result.error.hint}</p>
      ) : null}
      <p style={{ margin: 'var(--s2) 0 0', color: 'var(--text-muted)' }}>
        Your query is still in the editor.
      </p>
    </ErrorPanel>
  );
}

function errorTitle(type: string): string {
  switch (type) {
    case 'ParseError':
      return 'This SQL could not be parsed';
    case 'SemanticError':
      return 'Valid SQL, but it does not fit the schema';
    case 'UnsupportedQuery':
      return 'Outside the supported SQL subset';
    case 'OptimizationError':
      return 'The optimizer refused the rewritten plan';
    case 'DatabaseError':
      return 'The database layer failed';
    default:
      return 'The engine reported an internal error';
  }
}
