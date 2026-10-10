/**
 * The application shell.
 *
 * All shared state lives here, which is what makes the §11 and §12 requirements
 * structural rather than careful:
 *
 *   - the SQL text, so switching result tabs cannot lose it;
 *   - the selected tab, node and optimization event, so they survive a re-analysis;
 *   - the analysis state, via `useAnalysis`, which drops stale responses;
 *   - the database availability, fetched once from `/api/health` and refreshable.
 *
 * It holds no credential, no host and no port, and makes no request other than to its
 * own origin under `/api`.
 */

import { useCallback, useEffect, useMemo, useState } from 'react';

import type { OptimizationEvent, PolicyVerdict } from '@engine/contract';

import { fetchHealth } from './api/database';
import { isFailure } from './api/types';
import { Header, type DatabaseAvailability } from './components/Header';
import { QueryWorkspace } from './components/QueryWorkspace';
import { ResultsWorkspace, type TabId } from './components/ResultsWorkspace';
import { SqlEditor, PlainSqlEditor } from './components/SqlEditor';
import { defaultSample, sampleById, type SampleQuery } from './data/samples';
import { useEngine } from './engine/EngineContext';
import { useAnalysis } from './engine/useAnalysis';

export type Theme = 'dark' | 'light';

function readTheme(): Theme {
  try {
    const saved = localStorage.getItem('qpe.theme');
    if (saved === 'light' || saved === 'dark') return saved;
  } catch {
    // Private mode or blocked storage. The default stands; this is a convenience,
    // never state the app depends on.
  }
  return 'dark';
}

export interface AppProps {
  /**
   * Render a plain textarea instead of CodeMirror.
   *
   * Used by the component tests: CodeMirror needs real layout measurement, which jsdom
   * does not do, so a test rendering it would exercise the shim rather than the app.
   * The real editor is covered in a browser end to end instead.
   */
  plainEditor?: boolean;
  /** Skip the health request. Tests that are not about the database pass true. */
  skipHealthCheck?: boolean;
}

export function App({ plainEditor = false, skipHealthCheck = false }: AppProps) {
  const engineState = useEngine();
  const engine = engineState.status === 'ready' ? engineState.engine : null;

  const initialSample = useMemo(() => defaultSample(), []);
  const [sql, setSql] = useState(initialSample.sql);
  const [sample, setSample] = useState<SampleQuery | null>(initialSample);
  const [tab, setTab] = useState<TabId>('overview');
  const [selectedNodeId, setSelectedNodeId] = useState<string | null>(null);
  const [selectedEvent, setSelectedEvent] = useState<OptimizationEvent | null>(null);
  const [theme, setTheme] = useState<Theme>(readTheme);
  const [database, setDatabase] = useState<DatabaseAvailability>(
    skipHealthCheck ? { status: 'no-database' } : { status: 'checking' },
  );
  const [healthAttempt, setHealthAttempt] = useState(0);

  const { state: analysis, analyze, reset: resetAnalysis } = useAnalysis(engine);

  // -------------------------------------------------------------------- theme --
  useEffect(() => {
    document.documentElement.dataset.theme = theme;
    try {
      localStorage.setItem('qpe.theme', theme);
    } catch {
      // Nothing to do: the theme still applies for this session.
    }
  }, [theme]);

  // ------------------------------------------------------------------- health --
  useEffect(() => {
    if (skipHealthCheck) return;

    let cancelled = false;
    setDatabase({ status: 'checking' });

    void fetchHealth().then((response) => {
      if (cancelled) return;
      if (isFailure(response)) {
        setDatabase({ status: 'unreachable', message: response.message });
        return;
      }
      if (!response.databaseConfigured) {
        setDatabase({ status: 'no-database' });
        return;
      }
      // The health endpoint deliberately does not touch the database, so it cannot
      // report a server version. The status pill fills that in when the user runs
      // something, which is also when it matters.
      setDatabase({ status: 'ready', server: 'PostgreSQL', database: 'configured' });
    });

    return () => {
      cancelled = true;
    };
  }, [skipHealthCheck, healthAttempt]);

  // ------------------------------------------------------------------ actions --
  const runAnalysis = useCallback(() => {
    if (!engine || sql.trim() === '') return;
    // A new analysis invalidates a selection made against the previous plan. Keeping
    // it would highlight whichever node happened to inherit that id, which is the kind
    // of coincidence this UI is not allowed to present as a correspondence.
    setSelectedNodeId(null);
    setSelectedEvent(null);
    analyze(sql);
  }, [analyze, engine, sql]);

  const clearAll = useCallback(() => {
    setSql('');
    setSample(null);
    setSelectedNodeId(null);
    setSelectedEvent(null);
    resetAnalysis();
  }, [resetAnalysis]);

  const resetToSample = useCallback(() => {
    setSql(initialSample.sql);
    setSample(initialSample);
    setSelectedNodeId(null);
    setSelectedEvent(null);
    resetAnalysis();
  }, [initialSample, resetAnalysis]);

  const loadSample = useCallback(
    (id: string) => {
      const found = sampleById(id);
      if (!found) return;
      setSql(found.sql);
      setSample(found);
      setSelectedNodeId(null);
      setSelectedEvent(null);
      // The editor is populated and the result is cleared, deliberately: showing the
      // previous query's plan beside new SQL is the stale-result problem in a
      // different costume.
      resetAnalysis();
    },
    [resetAnalysis],
  );

  // The advisory policy check, re-run as the text changes. Cheap — it is a scan over a
  // string in WebAssembly — and clearly labelled in the UI as advisory, because the
  // gate that protects the database runs server-side.
  const policy = useMemo<PolicyVerdict | null>(() => {
    if (!engine || sql.trim() === '') return null;
    try {
      return engine.checkPolicy(sql);
    } catch {
      // An advisory check that fails is not worth surfacing; the real gate is
      // elsewhere and will speak for itself.
      return null;
    }
  }, [engine, sql]);

  const onSelectEvent = useCallback((event: OptimizationEvent | null) => {
    setSelectedEvent(event);
  }, []);

  return (
    <div className="app">
      <Header
        engine={engineState}
        database={database}
        theme={theme}
        onToggleTheme={() => setTheme(theme === 'dark' ? 'light' : 'dark')}
        selectedSampleId={sample?.id ?? ''}
        onSelectSample={loadSample}
      />

      <div className="app__body">
        <section className="app__workspace" aria-label="SQL workspace">
          <QueryWorkspace
            sql={sql}
            onSqlChange={setSql}
            onAnalyze={runAnalysis}
            onClear={clearAll}
            onReset={resetToSample}
            analysis={analysis}
            policy={policy}
            sample={sample}
            engineReady={engineState.status === 'ready'}
          >
            {plainEditor ? (
              <PlainSqlEditor
                value={sql}
                onChange={setSql}
                onSubmit={runAnalysis}
                disabled={engineState.status !== 'ready'}
              />
            ) : (
              <SqlEditor
                value={sql}
                onChange={setSql}
                onSubmit={runAnalysis}
                theme={theme}
                tables={TABLES}
                disabled={engineState.status !== 'ready'}
              />
            )}
          </QueryWorkspace>
        </section>

        <ResultsWorkspace
          engine={engineState}
          analysis={analysis}
          sql={sql}
          tab={tab}
          onTabChange={setTab}
          selectedNodeId={selectedNodeId}
          onSelectNode={setSelectedNodeId}
          selectedEvent={selectedEvent}
          onSelectEvent={onSelectEvent}
          database={database}
          onRecheckDatabase={() => setHealthAttempt((n) => n + 1)}
        />
      </div>
    </div>
  );
}

/**
 * Table names for editor completion.
 *
 * The fixture schema the WebAssembly engine binds against. Deliberately not fetched
 * from the database: the editor must work with no server, and these are the tables
 * every sample query uses. A mismatch with a connected database shows up as a binder
 * error with a position, which is the honest way to find out.
 */
const TABLES = ['users', 'orders', 'products', 'order_items', 'accounts'] as const;
