import { vi } from 'vitest';

import '@testing-library/jest-dom/vitest';

/**
 * React Flow measures the DOM to lay a graph out, and jsdom reports every element as
 * 0x0. Without a size the graph renders no nodes and every graph test would assert on
 * an empty canvas — so the container is given a size here rather than in each test.
 *
 * This is a jsdom limitation, not a graph bug: the real browser behaviour is verified
 * end to end with Playwright instead, which is the honest division of labour between
 * the two kinds of test.
 */
const rect = { x: 0, y: 0, width: 1200, height: 800, top: 0, left: 0, right: 1200, bottom: 800 };

Object.defineProperties(HTMLElement.prototype, {
  offsetWidth: { get: () => 1200, configurable: true },
  offsetHeight: { get: () => 800, configurable: true },
  clientWidth: { get: () => 1200, configurable: true },
  clientHeight: { get: () => 800, configurable: true },
});

HTMLElement.prototype.getBoundingClientRect = function getBoundingClientRect() {
  return { ...rect, toJSON: () => rect } as DOMRect;
};

if (!('ResizeObserver' in globalThis)) {
  class ResizeObserverStub {
    observe(): void {}
    unobserve(): void {}
    disconnect(): void {}
  }
  (globalThis as unknown as { ResizeObserver: unknown }).ResizeObserver = ResizeObserverStub;
}

if (!('DOMMatrixReadOnly' in globalThis)) {
  class DOMMatrixReadOnlyStub {
    m22 = 1;
    constructor(_transform?: string) {}
  }
  (globalThis as unknown as { DOMMatrixReadOnly: unknown }).DOMMatrixReadOnly =
    DOMMatrixReadOnlyStub;
}

/**
 * React Flow's canvas is replaced in jsdom. `src/test/reactFlowStub.tsx` explains why
 * at length: in short, jsdom cannot lay out a canvas, and d3-zoom throws on Testing
 * Library's synthetic mouse events. The real canvas is exercised in a browser.
 */
vi.mock('@xyflow/react', async () => {
  const { reactFlowStub } = await import('./src/test/reactFlowStub');
  return reactFlowStub;
});
