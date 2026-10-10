/**
 * Loading the WebAssembly engine, once, for the whole app.
 *
 * `QueryEngine` is a pure function from string to string with no state between calls,
 * so one instance is safe to share and there is nothing to tear down. It is held in
 * context rather than module scope so that loading is explicit, failure is renderable,
 * and a test can supply a stub instead of a 3 MB module.
 */

import { createContext, useCallback, useContext, useEffect, useMemo, useState } from 'react';
import type { ReactNode } from 'react';

import { QueryEngine } from '@engine/queryEngine';
import type { AnalyzeOptions, PolicyVerdict, QueryAnalysisResult } from '@engine/contract';

/** What the app needs from the engine. A stub in tests implements exactly this. */
export interface EngineApi {
  analyzeQuery(sql: string, options?: AnalyzeOptions): QueryAnalysisResult;
  checkPolicy(sql: string): PolicyVerdict;
  info(): { engineVersion: string; contractVersion: number; toolchain: string };
}

export type EngineState =
  | { status: 'loading' }
  | { status: 'ready'; engine: EngineApi; info: ReturnType<EngineApi['info']> }
  | { status: 'failed'; message: string; retry: () => void };

const EngineContext = createContext<EngineState>({ status: 'loading' });

export interface EngineProviderProps {
  children: ReactNode;
  /**
   * Supplied by tests, and by any host that has already instantiated a module. When
   * absent the provider fetches `/qpe.wasm`.
   */
  engine?: EngineApi;
  wasmUrl?: string;
}

export function EngineProvider({ children, engine, wasmUrl }: EngineProviderProps) {
  const [attempt, setAttempt] = useState(0);
  const retry = useCallback(() => setAttempt((n) => n + 1), []);

  const [state, setState] = useState<EngineState>(() =>
    engine ? { status: 'ready', engine, info: engine.info() } : { status: 'loading' },
  );

  useEffect(() => {
    if (engine) {
      setState({ status: 'ready', engine, info: engine.info() });
      return;
    }

    let cancelled = false;
    setState({ status: 'loading' });

    // An absolute URL, not '/qpe.wasm'. The wrapper reads a leading slash as a
    // filesystem path when it is running under Node, and being explicit here means the
    // app does not depend on getting that guess right.
    const url =
      wasmUrl ??
      (typeof window !== 'undefined'
        ? new URL('/qpe.wasm', window.location.origin).href
        : '/qpe.wasm');

    QueryEngine.load({ wasmUrl: url, toolchain: 'wasi' })
      .then((loaded) => {
        if (cancelled) return;
        setState({ status: 'ready', engine: loaded, info: loaded.info() });
      })
      .catch((error: unknown) => {
        if (cancelled) return;
        setState({
          status: 'failed',
          message:
            error instanceof Error
              ? error.message
              : 'The analysis engine could not be loaded.',
          retry,
        });
      });

    return () => {
      cancelled = true;
    };
  }, [engine, wasmUrl, attempt, retry]);

  // `state` is referentially stable between renders unless it actually changed, so
  // consumers do not re-render on every parent render.
  const value = useMemo(() => state, [state]);

  return <EngineContext.Provider value={value}>{children}</EngineContext.Provider>;
}

export function useEngine(): EngineState {
  return useContext(EngineContext);
}
