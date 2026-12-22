/** Theme contrast validation — DOM-free (runs in plain Node for CI).
 *
 *  Implements the contract in types.ts / CONVENTIONS.md rule 3:
 *   - text / muted / ok / warn / err vs bg AND surface: >= 4.5:1
 *   - onAccent vs accent AND accentHover: >= 4.5:1 (the primary button
 *     keeps its on-accent label on the hover fill — gated since W6-D2,
 *     was the ungated W5-R3 F1 pair)
 *   - onErr vs errFill: >= 4.5:1 (text on a danger fill is a text pair)
 *   - accent / accentHover / focus / errFill vs bg AND surface: >= 3:1
 *     (focus is emitted by the registry as `--c-focus: var(--c-accent)`,
 *      so the accent pairs cover it — reported here explicitly anyway)
 *   - border vs bg AND surface: >= 3:1 (control boundary, non-text)
 *   - accent on the accentSoft wash over bg ("ghost hover", the
 *     components.css .btn--ghost:hover state): >= 3:1 — the wash is
 *     composited over bg first, the accent text sits on that opaque
 *     composite (gated since W6-D2, was the ungated W5-R3 F3 pair;
 *     non-text because the hover is transient, the rest state is the
 *     gated accent/bg pair)
 *
 *  Documented exemptions (the full list; types.ts's contract block and
 *  tokens.css cross-reference it):
 *   - accentSoft / scrim / hairline as standalone fills: exempt (washes,
 *     overlays and decorative rules never carry state alone) — the soft
 *     wash is only gated where text/UI sits ON it (the ghost-hover pair)
 *   - ::selection (text on the accentSoft wash, base.css): exempt — a
 *     transient highlight; muted vs bg/surface is gated and the state
 *     disappears the moment the selection does (W5-R3 F4)
 *   - surfaceAlt vs bg (hover fills, elevated rows, skeleton shimmer):
 *     exempt — a supplementary state the cursor, labels and hairlines
 *     carry (W5-R3 F5)
 *
 *  Colors are `#RRGGBB` or `rgba(r, g, b, a)` (also `rgb(...)`). Translucent
 *  values in a required pair are composited over the pair's opaque background
 *  before computing the ratio (standard source-over blend in sRGB).
 */

import type { ThemeDefinition } from './types.js';

/** parsed sRGB color; channels 0-255, alpha 0-1 */
interface Rgba {
  r: number;
  g: number;
  b: number;
  a: number;
}

export interface PairResult {
  /** pair name, e.g. "text/surface" or "onAccent/accent" */
  name: string;
  fg: string;
  bg: string;
  /** actual ratio; -1 when a color could not be parsed */
  ratio: number;
  required: number;
  pass: boolean;
}

export interface ValidationResult {
  themeId: string;
  /** true only when every required pair passes */
  pass: boolean;
  /** every required pair, in check order */
  pairs: PairResult[];
  /** worst ratio among the >= 4.5:1 (text) pairs */
  worstText: PairResult;
  /** worst ratio among the >= 3:1 (non-text) pairs */
  worstNonText: PairResult;
  /** non-fatal anomalies (unparseable colors, out-of-range alpha, …) */
  notes: string[];
}

/* ------------------------------------------------------------------ */
/* color parsing + WCAG math                                           */
/* ------------------------------------------------------------------ */

const HEX_RE = /^#([0-9a-f]{6})$/i;
const RGBA_RE = /^rgba?\(\s*([0-9.]+)\s*[,\s]\s*([0-9.]+)\s*[,\s]\s*([0-9.]+)\s*(?:[,/]\s*([0-9.]+)\s*)?\)$/;

function parseColor(value: string): Rgba | null {
  const s = value.trim();
  const hex = HEX_RE.exec(s);
  if (hex !== null) {
    // regex guarantees 6 hex digits; ?? '' only satisfies noUncheckedIndexedAccess
    const n = hex[1] ?? '';
    return {
      r: parseInt(n.slice(0, 2), 16),
      g: parseInt(n.slice(2, 4), 16),
      b: parseInt(n.slice(4, 6), 16),
      a: 1,
    };
  }
  const rgba = RGBA_RE.exec(s);
  if (rgba !== null) {
    return {
      r: Number(rgba[1] ?? '0'),
      g: Number(rgba[2] ?? '0'),
      b: Number(rgba[3] ?? '0'),
      a: rgba[4] === undefined ? 1 : Number(rgba[4]),
    };
  }
  return null;
}

/** WCAG relative luminance of an opaque sRGB color. */
function luminance(c: Rgba): number {
  const lin = (ch: number): number => {
    const v = ch / 255;
    return v <= 0.04045 ? v / 12.92 : Math.pow((v + 0.055) / 1.055, 2.4);
  };
  return 0.2126 * lin(c.r) + 0.7152 * lin(c.g) + 0.0722 * lin(c.b);
}

/** source-over composite of `fg` onto `base` (both may carry alpha). */
function composite(fg: Rgba, base: Rgba): Rgba {
  const a = fg.a + base.a * (1 - fg.a);
  const mix = (f: number, b: number): number =>
    a === 0 ? 0 : (f * fg.a + b * base.a * (1 - fg.a)) / a;
  return { r: mix(fg.r, base.r), g: mix(fg.g, base.g), b: mix(fg.b, base.b), a };
}

/**
 * WCAG contrast ratio between two colors.
 *
 * `fg` may be translucent (`rgba(...)`), in which case it is composited over
 * `bg` — the way it would actually render. `bg` must itself be effectively
 * opaque; a translucent `bg` is composited over black so the number stays
 * deterministic (none of the required pairs use one).
 *
 * Throws on unparseable input — this is a developer tool; typos should fail
 * loudly. `validateTheme` catches parse problems per pair instead.
 */
export function ratio(fg: string, bg: string): number {
  const f = parseColor(fg);
  const b0 = parseColor(bg);
  if (f === null) throw new Error(`ratio(): cannot parse fg "${fg}"`);
  if (b0 === null) throw new Error(`ratio(): cannot parse bg "${bg}"`);
  const b = b0.a < 1 ? composite(b0, { r: 0, g: 0, b: 0, a: 1 }) : b0;
  const fSolid = f.a < 1 ? composite(f, b) : f;
  const l1 = luminance(fSolid);
  const l2 = luminance({ ...b, a: 1 });
  const hi = Math.max(l1, l2);
  const lo = Math.min(l1, l2);
  return (hi + 0.05) / (lo + 0.05);
}

/** `over` (possibly translucent) composited onto opaque `base`, returned as
 *  an opaque `#rrggbb` — how a translucent wash actually renders on the page,
 *  so it can be the background of a gated pair (the ghost-hover wash). */
function flatten(over: string, base: string): string | null {
  const o = parseColor(over);
  const b = parseColor(base);
  if (o === null || b === null) return null;
  const c = composite(o, b);
  const hex = (n: number): string => Math.round(n).toString(16).padStart(2, '0');
  return `#${hex(c.r)}${hex(c.g)}${hex(c.b)}`;
}

/* ------------------------------------------------------------------ */
/* theme validation                                                     */
/* ------------------------------------------------------------------ */

/** token keys whose value is a color string (excludes shadowStrength: number) */
type ColorKey = {
  [K in keyof ThemeDefinition['tokens']]: ThemeDefinition['tokens'][K] extends string ? K : never;
}[keyof ThemeDefinition['tokens']];

const TEXT_TOKENS: ReadonlyArray<{ key: ColorKey; label: string }> = [
  { key: 'text', label: 'text' },
  { key: 'muted', label: 'muted' },
  { key: 'ok', label: 'ok' },
  { key: 'warn', label: 'warn' },
  { key: 'err', label: 'err' },
];

const NONT_TEXT_TOKENS: ReadonlyArray<{ key: ColorKey; label: string }> = [
  { key: 'accent', label: 'accent' },
  { key: 'accentHover', label: 'accentHover' },
  { key: 'errFill', label: 'errFill' },
  { key: 'border', label: 'border' },
];

/** Validate one theme against the contrast policy. Never throws — malformed
 *  tokens are reported as failed pairs (ratio -1) plus a note. */
export function validateTheme(t: ThemeDefinition): ValidationResult {
  const c = t.tokens;
  const pairs: PairResult[] = [];
  const notes: string[] = [];

  const pushPair = (name: string, fg: string, bg: string, required: number): void => {
    if (parseColor(fg) === null) {
      notes.push(`unparseable color "${fg}" for ${name.split('/')[0] ?? name}`);
      pairs.push({ name, fg, bg, ratio: -1, required, pass: false });
      return;
    }
    if (parseColor(bg) === null) {
      notes.push(`unparseable color "${bg}" for ${name.split('/')[1] ?? name}`);
      pairs.push({ name, fg, bg, ratio: -1, required, pass: false });
      return;
    }
    const actual = ratio(fg, bg);
    pairs.push({
      name,
      fg,
      bg,
      ratio: actual,
      required,
      pass: actual >= required,
    });
  };

  // text-family pairs: >= 4.5:1 against both page levels
  for (const { key, label } of TEXT_TOKENS) {
    const fg = c[key];
    pushPair(`${label}/bg`, fg, c.bg, 4.5);
    pushPair(`${label}/surface`, fg, c.surface, 4.5);
  }
  pushPair('onAccent/accent', c.onAccent, c.accent, 4.5);
  // primary-button hover (components.css .btn--primary:hover): the label
  // stays --c-on-accent on the --c-accent-hover fill — a text pair on the
  // hover fill, gated since W6-D2 (was ungated W5-R3 F1)
  pushPair('onAccent/accentHover', c.onAccent, c.accentHover, 4.5);
  // text on a danger fill (btn--danger) is a text pair, not a wash
  pushPair('onErr/errFill', c.onErr, c.errFill, 4.5);

  // non-text pairs: >= 3:1 against both page levels
  for (const { key, label } of NONT_TEXT_TOKENS) {
    const fg = c[key];
    pushPair(`${label}/bg`, fg, c.bg, 3);
    pushPair(`${label}/surface`, fg, c.surface, 3);
    // focus ring follows the accent (registry emits --c-focus: var(--c-accent))
    if (key === 'accent') {
      pushPair('focus(=accent)/bg', fg, c.bg, 3);
      pushPair('focus(=accent)/surface', fg, c.surface, 3);
    }
  }

  // ghost hover (components.css .btn--ghost:hover): accent text on the
  // translucent accentSoft wash, composited over the page bg — gated
  // against that opaque composite since W6-D2 (was ungated W5-R3 F3);
  // non-text 3:1 because the hover is transient (rest state = accent/bg)
  const ghostWash = flatten(c.accentSoft, c.bg);
  pushPair('accent/ghostHover', c.accent, ghostWash ?? c.accentSoft, 3);

  const worstOf = (required: number): PairResult => {
    let worst: PairResult | undefined;
    for (const p of pairs) {
      if (p.required !== required) continue;
      if (worst === undefined || p.ratio < worst.ratio) worst = p;
    }
    // pairs always contains at least one entry of each class; guard anyway
    return (
      worst ?? { name: '(none)', fg: '-', bg: '-', ratio: Infinity, required, pass: true }
    );
  };

  const worstText = worstOf(4.5);
  const worstNonText = worstOf(3);

  return {
    themeId: t.id,
    pass: pairs.every((p) => p.pass),
    pairs,
    worstText,
    worstNonText,
    notes,
  };
}
