/// <reference types="vitest" />
import { fileURLToPath } from 'node:url';

import { defineConfig } from 'vite';
import react from '@vitejs/plugin-react';

/** `../ts/src` — the engine wrapper and the published contract, imported, not copied. */
const engineDir = fileURLToPath(new URL('../ts/src', import.meta.url));

/**
 * Two things here are load-bearing.
 *
 * 1. The `/api` proxy. The browser talks to its own origin and Vite forwards to the
 *    Node server, so the frontend never holds an API base URL, never needs CORS, and
 *    — most importantly — there is no configuration knob a future change could point
 *    at a database instead. See SECURITY.md.
 *
 * 2. `assetsInclude` for .wasm plus the module living in `public/`. The engine is
 *    fetched at runtime rather than bundled: it is 3 MB, it changes only when the C++
 *    changes, and `scripts/sync-wasm.sh` is what copies it in. Bundling it would make
 *    every frontend build depend on a wasm toolchain.
 */
export default defineConfig({
  plugins: [react()],
  resolve: {
    // The contract and the WASM wrapper are shared with the Node smoke test rather
    // than duplicated here. A copied contract is a contract that drifts, and the
    // Milestone 7 report already lists hand-maintained types as the weak point — two
    // copies would make it two weak points.
    alias: { '@engine': engineDir },
  },
  server: {
    // `ts/` is outside this package, so Vite needs permission to read it.
    fs: { allow: ['..'] },
    port: 5173,
    proxy: {
      '/api': {
        target: process.env.QPE_API_TARGET ?? 'http://127.0.0.1:5174',
        changeOrigin: true,
      },
    },
  },
  preview: {
    port: 4173,
    proxy: {
      '/api': {
        target: process.env.QPE_API_TARGET ?? 'http://127.0.0.1:5174',
        changeOrigin: true,
      },
    },
  },
  assetsInclude: ['**/*.wasm'],
  build: {
    outDir: 'dist',
    sourcemap: true,
    rollupOptions: {
      output: {
        // Three vendor chunks, because they change on completely different schedules:
        // React almost never, the editor and the graph library when they are upgraded,
        // and the app on every commit. One 900 kB bundle would invalidate all of it
        // every time a label changed.
        manualChunks: {
          react: ['react', 'react-dom'],
          editor: ['@uiw/react-codemirror', '@codemirror/lang-sql'],
          graph: ['@xyflow/react', '@dagrejs/dagre'],
        },
      },
    },
  },
  test: {
    environment: 'jsdom',
    alias: { '@engine': engineDir },
    globals: true,
    setupFiles: ['./vitest.setup.ts'],
    include: ['src/**/*.test.{ts,tsx}'],
  },
});
