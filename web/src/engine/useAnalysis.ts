/**
 * Analysis state, with the one property that is easy to get wrong: a stale response
 * can never render.
 *
 * The engine is synchronous, so today a stale result is impossible by construction.
 * That is not a reason to leave the guard out — the moment analysis moves into a Web
 * Worker (which it should, for a large plan) every call becomes a promise, and the
 * failure mode is a user typing a second query and being shown the first query's plan.
 * A sequence number costs four lines now and makes that change safe.
 *
 * The rule: a completion only commits if its sequence number is still the latest one
 * requested. `requestRef` is a ref rather than state because it must be read and
 * written synchronously, without waiting for a render.
 */

import { useCallback, useRef, useState } from 'react';

import type { AnalyzeOptions, QueryAnalysisResult } from '@engine/contract';

import type { EngineApi } from './EngineContext';

export type AnalysisState =
  | { status: 'idle' }
  | { status: 'analyzing'; sql: string }
  | { status: 'done'; sql: string; result: QueryAnalysisResult }
  /** The engine threw, which is a bug rather than a rejected query. */
  | { status: 'crashed'; sql: string; message: string };

export interface UseAnalysis {
  state: AnalysisState;
  /** The SQL of the last analysis that committed, for "you are looking at" labels. */
  analyze(sql: string, options?: AnalyzeOptions): void;
  reset(): void;
}

const DEFAULT_OPTIONS: AnalyzeOptions = {
  includeTokens: false,
  includeRelationalAlgebra: true,
  includeCostBreakdown: true,
  // The enumeration trace is hundreds of lines for a four-table join and nothing in
  // this UI renders it yet. Asked for explicitly where it is needed.
  includeEnumerationTrace: false,
};

export function useAnalysis(engine: EngineApi | null): UseAnalysis {
  const [state, setState] = useState<AnalysisState>({ status: 'idle' });
  const requestRef = useRef(0);

  const analyze = useCallback(
    (sql: string, options?: AnalyzeOptions) => {
      if (!engine) return;

      const sequence = ++requestRef.current;
      setState({ status: 'analyzing', sql });

      // Deferred by a microtask so the "analyzing" state actually paints before a
      // synchronous engine call blocks the thread. Without this, a user clicking
      // Analyze on a large query sees nothing happen until the plan appears.
      void Promise.resolve().then(() => {
        if (sequence !== requestRef.current) return;

        try {
          const result = engine.analyzeQuery(sql, { ...DEFAULT_OPTIONS, ...options });
          if (sequence !== requestRef.current) return; // a newer request won
          setState({ status: 'done', sql, result });
        } catch (error) {
          if (sequence !== requestRef.current) return;
          setState({
            status: 'crashed',
            sql,
            message:
              error instanceof Error
                ? error.message
                : 'The engine failed in a way it does not have an error type for.',
          });
        }
      });
    },
    [engine],
  );

  const reset = useCallback(() => {
    // Bumping the sequence is what makes reset actually cancel: an in-flight analysis
    // that completes afterwards finds its number stale and discards itself.
    requestRef.current += 1;
    setState({ status: 'idle' });
  }, []);

  return { state, analyze, reset };
}
