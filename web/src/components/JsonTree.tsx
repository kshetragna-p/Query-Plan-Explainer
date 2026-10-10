/**
 * A collapsible view of an arbitrary JSON value, used for the AST tab.
 *
 * The AST is typed `unknown` in the contract, on purpose: it is the one structure a
 * frontend has no business making decisions from, and giving it a type would invite
 * exactly that. So it is rendered structurally — keys, values, nesting — with no
 * knowledge of what a `SelectStatement` is. That also means a grammar addition shows
 * up here immediately instead of being silently dropped by a renderer that only knew
 * the old node kinds.
 *
 * `location` objects are collapsed by default: every expression node carries one, and
 * expanded they treble the height of the tree for information a reader rarely wants.
 */

import { useState } from 'react';

export interface JsonTreeProps {
  value: unknown;
  /** Depth at which nodes start collapsed. */
  collapseBelow?: number;
}

export function JsonTree({ value, collapseBelow = 3 }: JsonTreeProps) {
  return (
    <div className="mono" style={{ lineHeight: 1.6 }} data-testid="json-tree">
      <JsonNode name={null} value={value} depth={0} collapseBelow={collapseBelow} />
    </div>
  );
}

function isRecord(value: unknown): value is Record<string, unknown> {
  return typeof value === 'object' && value !== null && !Array.isArray(value);
}

function JsonNode({
  name,
  value,
  depth,
  collapseBelow,
}: {
  name: string | null;
  value: unknown;
  depth: number;
  collapseBelow: number;
}) {
  const isLocation = name === 'location';
  const [open, setOpen] = useState(!isLocation && depth < collapseBelow);

  const label = name === null ? null : <span style={{ color: 'var(--accent)' }}>{name}</span>;
  const indent = { paddingLeft: depth === 0 ? 0 : 'var(--s4)' };

  if (Array.isArray(value)) {
    if (value.length === 0) {
      return (
        <div style={indent}>
          {label}
          {label ? ': ' : ''}
          <span style={{ color: 'var(--text-faint)' }}>[] (empty)</span>
        </div>
      );
    }
    return (
      <div style={indent}>
        <Toggle open={open} onToggle={() => setOpen(!open)}>
          {label}
          {label ? ': ' : ''}
          <span style={{ color: 'var(--text-faint)' }}>[{value.length}]</span>
        </Toggle>
        {open
          ? value.map((item, index) => (
              <JsonNode
                key={index}
                name={String(index)}
                value={item}
                depth={depth + 1}
                collapseBelow={collapseBelow}
              />
            ))
          : null}
      </div>
    );
  }

  if (isRecord(value)) {
    const entries = Object.entries(value);
    // `type` first: it is what identifies an AST node, and reading it should not mean
    // scanning an alphabetised list.
    entries.sort(([a], [b]) => (a === 'type' ? -1 : b === 'type' ? 1 : 0));

    const typeName = typeof value.type === 'string' ? value.type : null;

    return (
      <div style={indent}>
        <Toggle open={open} onToggle={() => setOpen(!open)}>
          {label}
          {label ? ': ' : ''}
          <span style={{ fontWeight: 600 }}>{typeName ?? 'object'}</span>
          {!open ? (
            <span style={{ color: 'var(--text-faint)' }}> {`{${entries.length}}`}</span>
          ) : null}
        </Toggle>
        {open
          ? entries
              .filter(([key]) => key !== 'type' || !typeName)
              .map(([key, child]) => (
                <JsonNode
                  key={key}
                  name={key}
                  value={child}
                  depth={depth + 1}
                  collapseBelow={collapseBelow}
                />
              ))
          : null}
      </div>
    );
  }

  return (
    <div style={indent}>
      {label}
      {label ? ': ' : ''}
      <Scalar value={value} />
    </div>
  );
}

function Scalar({ value }: { value: unknown }) {
  if (value === null) {
    // Distinguished from the string "null" and from absence, both of which occur in
    // this AST.
    return <span style={{ color: 'var(--text-faint)', fontStyle: 'italic' }}>null</span>;
  }
  if (typeof value === 'string') {
    return <span style={{ color: 'var(--ok)' }}>&quot;{value}&quot;</span>;
  }
  if (typeof value === 'number') {
    return <span style={{ color: 'var(--op-aggregate)' }}>{value}</span>;
  }
  if (typeof value === 'boolean') {
    return <span style={{ color: 'var(--op-project)' }}>{String(value)}</span>;
  }
  return <span>{String(value)}</span>;
}

function Toggle({
  open,
  onToggle,
  children,
}: {
  open: boolean;
  onToggle: () => void;
  children: React.ReactNode;
}) {
  return (
    <button
      type="button"
      onClick={onToggle}
      aria-expanded={open}
      style={{
        background: 'none',
        border: 0,
        padding: 0,
        font: 'inherit',
        textAlign: 'left',
        color: 'inherit',
      }}
    >
      <span aria-hidden="true" style={{ color: 'var(--text-faint)', marginRight: 4 }}>
        {open ? '▾' : '▸'}
      </span>
      {children}
    </button>
  );
}
