/** Theme token contract. A theme supplies COLOR ONLY — layout, spacing,
 *  radii, motion and components are identical across all themes
 *  (CONVENTIONS.md rule 2). All colors are `#RRGGBB` or `rgba()` strings.
 *
 *  Contrast requirements (CONVENTIONS.md rule 3, enforced by
 *  `themes/validate.ts` + `npm run themes:check` in CI):
 *   - text / muted / ok / warn / err vs bg AND surface: >= 4.5:1
 *   - onAccent vs accent: >= 4.5:1
 *   - onErr vs errFill: >= 4.5:1
 *   - accent / accentHover / focus / errFill vs bg and surface: >= 3:1
 *   - border vs bg AND surface: >= 3:1 (control boundary, non-text)
 *   - hairline vs bg: exempt (decorative rules never carry state alone)
 */
export type Appearance = 'dark' | 'light';

export interface ThemeTokens {
  /** window background */
  bg: string;
  /** raised surface: cards, sheets, menus, inputs fill */
  surface: string;
  /** one step above surface: hover fills, elevated rows */
  surfaceAlt: string;
  /** decorative 1px rules inside surfaces — NEVER a control boundary
   *  (controls use `border`); exempt from 3:1 because decorative rules
   *  never carry state alone */
  hairline: string;
  /** control boundary: input/select outlines and other borders that must
   *  be perceived — muted-leaning, >= 3:1 vs bg AND surface (non-text) */
  border: string;
  /** primary text */
  text: string;
  /** secondary/helper text — still a text pair, still >= 4.5:1 */
  muted: string;
  /** THE accent: active nav, primary action, focus ring. One per view. */
  accent: string;
  accentHover: string;
  /** transparent wash of the accent (list selection, soft chips) */
  accentSoft: string;
  /** text on accent fill (equals bg or surface in most themes) */
  onAccent: string;
  /** status words — always paired with the 8px status square */
  ok: string;
  warn: string;
  err: string;
  /** attention dot fill only, never text */
  errFill: string;
  /** text on an err fill (danger buttons, destructive fills) — a TEXT pair,
   *  >= 4.5:1 against errFill: dark ink on dark themes, white on light ones */
  onErr: string;
  /** modal scrim (rgba) */
  scrim: string;
  /** 0 = flat light theme, 1 = strong dark theme shadows */
  shadowStrength: number;
}

export interface ThemeDefinition {
  /** kebab-case id, used as body[data-theme="<id>"] */
  id: string;
  /** display name, Title Case */
  name: string;
  appearance: Appearance;
  /** short mood line shown in the gallery */
  blurb: string;
  /** Optional font-family override stack; undefined = app default. */
  fontBody?: string;
  fontDisplay?: string;
  /** provenance note: "theme-factory: exact palette" or "derived from …" */
  origin: string;
  tokens: ThemeTokens;
}

/** Registry contract (themes/registry.ts). */
export interface AppliedTheme {
  definition: ThemeDefinition;
  /** the body[data-theme] rule is written once per theme on first apply */
  applied: boolean;
}
