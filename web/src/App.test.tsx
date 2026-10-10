/**
 * Application-level interaction tests.
 *
 * These cover the behaviours that only exist once the parts are assembled: analyzing,
 * switching tabs, loading a sample, and the two state rules that are easy to get
 * wrong — the SQL surviving everything, and a stale analysis never rendering.
 *
 * The engine is a stub (see `test/fixtures.ts`) because these tests are about the UI's
 * handling of a result, and loading 3 MB of WebAssembly into every one would make them
 * slow and would blur two kinds of failure. The real module is loaded for real in
 * `engine/engineLoader.test.ts`.
 */

import { render, screen, waitFor, within } from '@testing-library/react';
import userEvent from '@testing-library/user-event';
import { beforeEach, describe, expect, test, vi } from 'vitest';

import { App } from './App';
import { EngineProvider } from './engine/EngineContext';
import {
  joinAnalysis,
  scanAnalysis,
  stubEngine,
  unknownColumnAnalysis,
  unsupportedAnalysis,
} from './test/fixtures';
import type { EngineApi } from './engine/EngineContext';

function renderApp(engine: EngineApi = stubEngine()) {
  return render(
    <EngineProvider engine={engine}>
      <App plainEditor skipHealthCheck />
    </EngineProvider>,
  );
}

const editor = () => screen.getByTestId('sql-editor') as HTMLTextAreaElement;
const analyzeButton = () => screen.getByTestId('analyze-button');

beforeEach(() => {
  // The theme is persisted; a leftover from one test must not steer the next.
  localStorage.clear();
  document.documentElement.dataset.theme = 'dark';
});

describe('analyzing a query', () => {
  test('starts with a sample query loaded and nothing analyzed', () => {
    renderApp();
    expect(editor().value).toContain('JOIN orders');
    expect(screen.getByText('Nothing analyzed yet')).toBeInTheDocument();
  });

  test('pressing Analyze shows the overview built from the engine result', async () => {
    renderApp();
    await userEvent.click(analyzeButton());

    await waitFor(() => expect(screen.getByTestId('panel-overview')).toBeInTheDocument());
    const panel = screen.getByTestId('panel-overview');
    expect(within(panel).getByText('Query overview')).toBeInTheDocument();
    // The figure comes from the fixture, which came from the engine.
    expect(panel.textContent).toContain(
      joinAnalysis.costSummary.estimatedRows.toLocaleString('en-US', {
        maximumFractionDigits: 2,
      }),
    );
  });

  test('the engine is called with the SQL in the editor', async () => {
    const engine = stubEngine();
    renderApp(engine);
    await userEvent.clear(editor());
    await userEvent.type(editor(), 'SELECT name FROM users');
    await userEvent.click(analyzeButton());

    await waitFor(() => expect(engine.calls).toHaveLength(1));
    expect(engine.calls[0]?.sql).toBe('SELECT name FROM users');
  });

  test('Ctrl+Enter analyzes without reaching for the mouse', async () => {
    const engine = stubEngine();
    renderApp(engine);
    editor().focus();
    await userEvent.keyboard('{Control>}{Enter}{/Control}');
    await waitFor(() => expect(engine.calls.length).toBeGreaterThan(0));
  });

  test('Analyze is disabled for an empty editor', async () => {
    renderApp();
    await userEvent.clear(editor());
    expect(analyzeButton()).toBeDisabled();
  });

  test('an engine crash is reported as a bug, not as a rejected query', async () => {
    renderApp(stubEngine({ throwOnAnalyze: true }));
    await userEvent.click(analyzeButton());
    await waitFor(() => expect(screen.getAllByText('The engine failed').length).toBeGreaterThan(0));
    // And the user's SQL is untouched.
    expect(editor().value).toContain('JOIN orders');
  });
});

describe('failed analyses', () => {
  test('an unsupported query shows the engine diagnostic with its caret', async () => {
    renderApp(stubEngine({ resultFor: () => unsupportedAnalysis }));
    await userEvent.click(analyzeButton());

    await waitFor(() =>
      expect(screen.getByText(/Outside the supported SQL subset|could not be parsed/)).toBeInTheDocument(),
    );
    const alert = screen.getByRole('alert');
    // The rendered diagnostic carries the caret line.
    expect(alert.querySelector('pre')?.textContent).toMatch(/\^+/);
    expect(screen.getByText(/Your query is still in the editor/)).toBeInTheDocument();
  });

  test('an unknown column is reported as a semantic error', async () => {
    renderApp(stubEngine({ resultFor: () => unknownColumnAnalysis }));
    await userEvent.click(analyzeButton());
    await waitFor(() =>
      expect(
        screen.getAllByText(/does not fit the schema|Outside the supported/).length,
      ).toBeGreaterThan(0),
    );
  });

  test('a failed analysis leaves the plan tabs disabled rather than empty', async () => {
    renderApp(stubEngine({ resultFor: () => unsupportedAnalysis }));
    await userEvent.click(analyzeButton());
    await waitFor(() => expect(screen.getByRole('alert')).toBeInTheDocument());
    expect(screen.getByRole('tab', { name: /Physical plan/ })).toBeDisabled();
  });
});

describe('tabs', () => {
  test('tabs that need an analysis are disabled until there is one', () => {
    renderApp();
    expect(screen.getByRole('tab', { name: /Cost analysis/ })).toBeDisabled();
    // The PostgreSQL tab is not gated: EXPLAIN and statistics are useful on their own.
    expect(screen.getByRole('tab', { name: 'PostgreSQL' })).toBeEnabled();
  });

  test('switching tabs keeps the query', async () => {
    renderApp();
    const before = editor().value;
    await userEvent.click(analyzeButton());
    await waitFor(() => expect(screen.getByTestId('panel-overview')).toBeInTheDocument());

    await userEvent.click(screen.getByRole('tab', { name: /Physical plan/ }));
    await userEvent.click(screen.getByRole('tab', { name: /Optimization/ }));
    await userEvent.click(screen.getByRole('tab', { name: 'AST' }));

    expect(editor().value).toBe(before);
  });

  test('the optimization tab shows the engine events', async () => {
    renderApp();
    await userEvent.click(analyzeButton());
    await waitFor(() => expect(screen.getByTestId('panel-overview')).toBeInTheDocument());
    await userEvent.click(screen.getByRole('tab', { name: /Optimization/ }));

    const timeline = await screen.findByTestId('optimization-timeline');
    expect(within(timeline).getAllByRole('listitem')).toHaveLength(
      joinAnalysis.optimization.events.length,
    );
  });

  test('selecting an event reports which nodes it highlights', async () => {
    renderApp();
    await userEvent.click(analyzeButton());
    await waitFor(() => expect(screen.getByTestId('panel-overview')).toBeInTheDocument());
    await userEvent.click(screen.getByRole('tab', { name: /Optimization/ }));

    const highlight = (await screen.findAllByRole('button', { name: 'Highlight nodes' }))[0];
    await userEvent.click(highlight!);
    expect(await screen.findByText(/Highlighting node/)).toBeInTheDocument();
  });

  test('the tab badges count what the plans actually contain', async () => {
    renderApp();
    await userEvent.click(analyzeButton());
    await waitFor(() => expect(screen.getByTestId('panel-overview')).toBeInTheDocument());

    const physicalTab = screen.getByRole('tab', { name: /Physical plan/ });
    expect(physicalTab.textContent).toContain(
      String(joinAnalysis.costSummary.physicalNodeCount),
    );
  });
});

describe('plan node selection', () => {
  test('clicking a node fills the details panel', async () => {
    renderApp();
    await userEvent.click(analyzeButton());
    await waitFor(() => expect(screen.getByTestId('panel-overview')).toBeInTheDocument());
    await userEvent.click(screen.getByRole('tab', { name: /Physical plan/ }));

    const nodes = document.querySelectorAll('.plan-node');
    expect(nodes.length).toBeGreaterThan(0);
    await userEvent.click(nodes[0] as HTMLElement);

    await waitFor(() =>
      expect(screen.getByTestId('node-details').textContent).toContain('Operator'),
    );
  });

  test('a new analysis clears the previous selection', async () => {
    renderApp();
    await userEvent.click(analyzeButton());
    await waitFor(() => expect(screen.getByTestId('panel-overview')).toBeInTheDocument());
    await userEvent.click(screen.getByRole('tab', { name: /Physical plan/ }));
    await userEvent.click(document.querySelector('.plan-node') as HTMLElement);
    await waitFor(() =>
      expect(screen.getByTestId('node-details').textContent).toContain('Operator'),
    );

    await userEvent.click(analyzeButton());
    // Keeping it would highlight whichever node inherited that id — a coincidence
    // presented as a correspondence.
    await waitFor(
      () =>
        expect(screen.getByTestId('node-details').textContent).toContain(
          'Select a node in the graph',
        ),
      { timeout: 4000 },
    );
  });
});

describe('sample queries', () => {
  test('choosing a sample loads its SQL and its explanation', async () => {
    renderApp();
    await userEvent.selectOptions(screen.getByLabelText('Load a sample query'), 'aggregate');

    expect(editor().value).toContain('GROUP BY');
    expect(screen.getByText(/blocking operator/)).toBeInTheDocument();
  });

  test('loading a sample clears the previous result rather than leaving it beside new SQL', async () => {
    renderApp();
    await userEvent.click(analyzeButton());
    await waitFor(() => expect(screen.getByTestId('panel-overview')).toBeInTheDocument());

    await userEvent.selectOptions(screen.getByLabelText('Load a sample query'), 'scan');
    expect(screen.getByText('Nothing analyzed yet')).toBeInTheDocument();
  });

  test('Clear empties the editor and the results; Reset puts the sample back', async () => {
    renderApp();
    await userEvent.click(screen.getByRole('button', { name: 'Clear' }));
    expect(editor().value).toBe('');

    await userEvent.click(screen.getByRole('button', { name: 'Reset' }));
    expect(editor().value).toContain('JOIN orders');
  });
});

describe('the advisory policy check', () => {
  test('warns about a destructive statement as it is typed', async () => {
    renderApp();
    await userEvent.clear(editor());
    await userEvent.type(editor(), 'DROP TABLE users');

    expect(
      await screen.findByText(/the database features will refuse this/),
    ).toBeInTheDocument();
  });

  test('says nothing for an ordinary SELECT', async () => {
    renderApp();
    await userEvent.clear(editor());
    await userEvent.type(editor(), 'SELECT 1 FROM users');
    expect(screen.queryByText(/will refuse this/)).toBeNull();
  });
});

describe('stale results', () => {
  test('a slower earlier analysis cannot overwrite a newer one', async () => {
    // The engine is synchronous today, so this is a guard against a future worker
    // rather than a current bug — which is exactly when it is cheap to put in.
    let call = 0;
    const engine = stubEngine({
      resultFor: () => {
        call += 1;
        return call === 1 ? scanAnalysis : joinAnalysis;
      },
    });
    renderApp(engine);

    await userEvent.click(analyzeButton());
    await userEvent.click(analyzeButton());

    await waitFor(() => expect(engine.calls).toHaveLength(2));
    await waitFor(() => {
      const panel = screen.getByTestId('panel-overview');
      // The SECOND result is on screen, with the join plan's node count.
      expect(panel.textContent).toContain(
        `${joinAnalysis.costSummary.logicalNodeCount} → ${joinAnalysis.costSummary.physicalNodeCount}`,
      );
    });
  });
});

describe('the theme', () => {
  test('toggles and is remembered', async () => {
    renderApp();
    await userEvent.click(screen.getByRole('button', { name: /Switch to the light theme/ }));
    await waitFor(() => expect(document.documentElement.dataset.theme).toBe('light'));
    expect(localStorage.getItem('qpe.theme')).toBe('light');
  });

  test('a blocked localStorage does not break the app', async () => {
    const setItem = vi
      .spyOn(Storage.prototype, 'setItem')
      .mockImplementation(() => {
        throw new Error('blocked');
      });
    try {
      renderApp();
      await userEvent.click(screen.getByRole('button', { name: /Switch to the light theme/ }));
      // The theme still applies for this session; only persistence was lost.
      await waitFor(() => expect(document.documentElement.dataset.theme).toBe('light'));
    } finally {
      setItem.mockRestore();
    }
  });
});

describe('the engine lifecycle', () => {
  test('shows a loading state before the module is ready', () => {
    render(
      <EngineProvider wasmUrl="http://127.0.0.1:1/never-resolves.wasm">
        <App plainEditor skipHealthCheck />
      </EngineProvider>,
    );
    expect(screen.getByText(/Loading engine/)).toBeInTheDocument();
  });

  test('a failed load offers a retry rather than a blank screen', async () => {
    render(
      <EngineProvider wasmUrl="http://127.0.0.1:1/nope.wasm">
        <App plainEditor skipHealthCheck />
      </EngineProvider>,
    );
    await waitFor(
      () => expect(screen.getByText('Engine failed')).toBeInTheDocument(),
      { timeout: 10000 },
    );
    expect(screen.getByRole('button', { name: 'Try again' })).toBeInTheDocument();
  });
});
