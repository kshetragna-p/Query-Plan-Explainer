/**
 * Formatting.
 *
 * One rule runs through this file: **a missing number is never printed as a number.**
 * Every formatter takes `number | null | undefined` and returns the string
 * `"Not available"` for the absent case, because a UI that showed `0` where
 * PostgreSQL reported nothing would be inventing a measurement. §6 of the brief asks
 * for exactly this, and it is also what the engine's own `std::optional` fields have
 * been protecting since Milestone 6.
 */

export const NOT_AVAILABLE = 'Not available';

export function isPresent(value: number | null | undefined): value is number {
  return typeof value === 'number' && Number.isFinite(value);
}

/** A row count. Thousands separators, no decimals below 1, two above. */
export function formatRows(value: number | null | undefined): string {
  if (!isPresent(value)) return NOT_AVAILABLE;
  if (Number.isInteger(value)) return value.toLocaleString('en-US');
  return value.toLocaleString('en-US', { maximumFractionDigits: 2 });
}

/** A cost, in whichever system's units — the caller labels it. */
export function formatCost(value: number | null | undefined): string {
  if (!isPresent(value)) return NOT_AVAILABLE;
  return value.toLocaleString('en-US', {
    minimumFractionDigits: 2,
    maximumFractionDigits: 2,
  });
}

export function formatMs(value: number | null | undefined): string {
  if (!isPresent(value)) return NOT_AVAILABLE;
  return `${value.toLocaleString('en-US', { maximumFractionDigits: 3 })} ms`;
}

export function formatInteger(value: number | null | undefined): string {
  if (!isPresent(value)) return NOT_AVAILABLE;
  return Math.round(value).toLocaleString('en-US');
}

/**
 * An estimated-rows ÷ actual-rows ratio.
 *
 * Shown as a multiplier with a direction, because "0.19" is harder to read than
 * "0.19x (5.3x under)". The reciprocal is spelled out for underestimates for the same
 * reason. This is the only division in the app between two quantities from different
 * systems, and it is allowed because both are row counts.
 */
export function formatRatio(value: number | null | undefined): string {
  if (!isPresent(value) || value <= 0) return NOT_AVAILABLE;
  const shown = value.toLocaleString('en-US', { maximumFractionDigits: 2 });
  if (value >= 0.95 && value <= 1.05) return `${shown}x`;
  if (value > 1) return `${shown}x over`;
  const times = (1 / value).toLocaleString('en-US', { maximumFractionDigits: 1 });
  return `${shown}x (${times}x under)`;
}

/** How far from 1.0 a ratio is, for colouring. Null when there is nothing to judge. */
export function ratioSeverity(
  value: number | null | undefined,
): 'good' | 'fair' | 'poor' | null {
  if (!isPresent(value) || value <= 0) return null;
  const factor = value >= 1 ? value : 1 / value;
  if (factor <= 1.5) return 'good';
  if (factor <= 4) return 'fair';
  return 'poor';
}

export function formatPercent(fraction: number | null | undefined): string {
  if (!isPresent(fraction)) return NOT_AVAILABLE;
  return `${(fraction * 100).toLocaleString('en-US', { maximumFractionDigits: 2 })}%`;
}

/** `Not available` for an empty string too: a blank cell reads as a bug. */
export function orNotAvailable(value: string | null | undefined): string {
  if (value === null || value === undefined || value.trim() === '') return NOT_AVAILABLE;
  return value;
}

export function pluralize(count: number, singular: string, plural = `${singular}s`): string {
  return `${count.toLocaleString('en-US')} ${count === 1 ? singular : plural}`;
}

/** Truncate for a fixed-width node label, with the full text left to a `title`. */
export function truncate(value: string, max = 46): string {
  if (value.length <= max) return value;
  return `${value.slice(0, max - 1)}…`;
}

export const CONFIDENCE_LABEL: Record<string, string> = {
  'from statistics': 'From statistics',
  'partially defaulted': 'Partly defaulted',
  defaulted: 'Defaulted',
};

/**
 * How to render a confidence marker.
 *
 * `defaulted` is deliberately a warning colour. The numbers look identical to the ones
 * derived from real statistics and mean something very different, and the Milestone 6
 * contract says a UI should distinguish them — this is where that promise is kept.
 */
export function confidenceTone(confidence: string): 'ok' | 'warn' | 'danger' {
  if (confidence === 'from statistics') return 'ok';
  if (confidence === 'partially defaulted') return 'warn';
  return 'danger';
}
