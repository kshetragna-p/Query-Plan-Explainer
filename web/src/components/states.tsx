/**
 * The four states every panel has to be able to be in: loading, empty, error, and
 * "this particular figure is not available".
 *
 * They live together because they are the same design problem — telling the user what
 * is going on without pretending — and because a panel that imports one of them
 * usually needs two.
 */

import type { ReactNode } from 'react';

export function LoadingState({ label }: { label: string }) {
  return (
    <div className="loading" role="status" aria-live="polite">
      <div className="loading__bar" aria-hidden="true" />
      <span>{label}</span>
    </div>
  );
}

export function EmptyState({
  title,
  children,
}: {
  title: string;
  children?: ReactNode;
}) {
  return (
    <div className="empty">
      <h3>{title}</h3>
      {children ? <div>{children}</div> : null}
    </div>
  );
}

export type Tone = 'ok' | 'warn' | 'error';

/**
 * An error, with the user's own text preserved.
 *
 * `detail` is rendered in a `<pre>` because the engine's diagnostics are
 * caret-aligned — the `^^^^` under the offending token only means anything in a
 * monospaced block that has not been re-wrapped.
 */
export function ErrorPanel({
  title,
  message,
  detail,
  tone = 'error',
  children,
}: {
  title: string;
  message: string;
  detail?: string | null;
  tone?: Tone;
  children?: ReactNode;
}) {
  return (
    <div className={`feedback feedback--${tone}`} role="alert">
      <div className="feedback__title">{title}</div>
      <div>{message}</div>
      {detail ? <pre>{detail}</pre> : null}
      {children}
    </div>
  );
}

/** A labelled figure. One component so "Not available" cannot be styled two ways. */
export function Stat({
  label,
  value,
  unit,
  text = false,
}: {
  label: string;
  value: string;
  unit?: string;
  /** Prose rather than a figure: rendered in the body font, not the mono one. */
  text?: boolean;
}) {
  return (
    <div className="card">
      <span className="card__label">{label}</span>
      <div className={text ? 'card__value card__value--text' : 'card__value'}>{value}</div>
      {unit ? <span className="card__unit">{unit}</span> : null}
    </div>
  );
}

export function Tag({
  tone,
  children,
  title,
}: {
  tone?: 'ok' | 'warn' | 'danger' | 'accent';
  children: ReactNode;
  title?: string;
}) {
  return (
    <span className={tone ? `tag tag--${tone}` : 'tag'} title={title}>
      {children}
    </span>
  );
}

/** A persistent caveat. Used for the units disclaimer and the statistics warnings. */
export function Note({
  children,
  tone,
}: {
  children: ReactNode;
  tone?: 'warn';
}) {
  return <div className={tone ? `note note--${tone}` : 'note'}>{children}</div>;
}
