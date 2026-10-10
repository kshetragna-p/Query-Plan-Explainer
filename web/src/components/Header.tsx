/**
 * The header: identity, engine state, database state, sample picker, theme toggle.
 *
 * The two status pills are the most important thing up here. A user needs to know, at
 * a glance, whether the thing analysing their SQL is loaded and whether the database
 * features are available — and those are independent, because analysis runs in the
 * browser and the database does not. A single "connected" light would conflate them.
 */

import type { EngineState } from '../engine/EngineContext';
import { SAMPLE_QUERIES } from '../data/samples';

export type DatabaseAvailability =
  | { status: 'checking' }
  | { status: 'ready'; server: string; database: string }
  | { status: 'no-database' }
  | { status: 'unreachable'; message: string };

export interface HeaderProps {
  engine: EngineState;
  database: DatabaseAvailability;
  theme: 'dark' | 'light';
  onToggleTheme: () => void;
  selectedSampleId: string;
  onSelectSample: (id: string) => void;
}

export function Header({
  engine,
  database,
  theme,
  onToggleTheme,
  selectedSampleId,
  onSelectSample,
}: HeaderProps) {
  return (
    <header className="app__header">
      <div className="app__brand">
        Query Plan Explainer
        <span>C++ engine · WebAssembly · PostgreSQL comparison</span>
      </div>

      <span className="app__header-spacer" />

      <label className="sr-only" htmlFor="sample-select">
        Load a sample query
      </label>
      <select
        id="sample-select"
        className="select"
        value={selectedSampleId}
        onChange={(event) => onSelectSample(event.target.value)}
        title="Load a sample query"
      >
        <option value="">Sample queries…</option>
        {SAMPLE_QUERIES.map((sample) => (
          <option key={sample.id} value={sample.id}>
            {sample.label}
          </option>
        ))}
      </select>

      <EngineStatus engine={engine} />
      <DatabaseStatus database={database} />

      <button
        type="button"
        className="button button--sm"
        onClick={onToggleTheme}
        aria-label={`Switch to the ${theme === 'dark' ? 'light' : 'dark'} theme`}
        title={`Switch to the ${theme === 'dark' ? 'light' : 'dark'} theme`}
      >
        <span aria-hidden="true">{theme === 'dark' ? '☀' : '☾'}</span>
        {theme === 'dark' ? 'Light' : 'Dark'}
      </button>
    </header>
  );
}

function EngineStatus({ engine }: { engine: EngineState }) {
  if (engine.status === 'loading') {
    return (
      <span className="status status--busy" data-testid="engine-status">
        <span className="status__dot" />
        Loading engine…
      </span>
    );
  }
  if (engine.status === 'failed') {
    return (
      <span className="status status--error" data-testid="engine-status" title={engine.message}>
        <span className="status__dot" />
        Engine failed
      </span>
    );
  }
  return (
    <span
      className="status status--ok"
      data-testid="engine-status"
      title={`WebAssembly module, ${engine.info.toolchain} build, contract v${engine.info.contractVersion}`}
    >
      <span className="status__dot" />
      Engine {engine.info.engineVersion}
    </span>
  );
}

/**
 * The database pill.
 *
 * "No database" is a normal state with its own wording, not an error: the whole
 * analysis path works without one, and a red light would suggest otherwise.
 */
function DatabaseStatus({ database }: { database: DatabaseAvailability }) {
  switch (database.status) {
    case 'checking':
      return (
        <span className="status status--busy" data-testid="database-status">
          <span className="status__dot" />
          Checking database…
        </span>
      );
    case 'ready':
      return (
        <span
          className="status status--ok"
          data-testid="database-status"
          title={`${database.server} — ${database.database}`}
        >
          <span className="status__dot" />
          {database.server}
        </span>
      );
    case 'no-database':
      return (
        <span
          className="status status--warn"
          data-testid="database-status"
          title="The API is running but has no connection settings. Analysis is unaffected."
        >
          <span className="status__dot" />
          No database
        </span>
      );
    case 'unreachable':
      return (
        <span
          className="status status--warn"
          data-testid="database-status"
          title={database.message}
        >
          <span className="status__dot" />
          Analysis only
        </span>
      );
  }
}
