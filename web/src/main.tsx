import { StrictMode } from 'react';
import { createRoot } from 'react-dom/client';

import { App } from './App';
import { EngineProvider } from './engine/EngineContext';
import './styles/app.css';

const container = document.getElementById('root');
if (!container) {
  throw new Error('No #root element: index.html and this entry point disagree.');
}

createRoot(container).render(
  <StrictMode>
    {/* The provider fetches /qpe.wasm and instantiates it once. Everything below it
        gets a loaded engine, a loading state or a failure with a retry — never an
        undefined engine, which is the case a component would forget to handle. */}
    <EngineProvider>
      <App />
    </EngineProvider>
  </StrictMode>,
);
