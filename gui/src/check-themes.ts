/** CI entry — validates every theme against the contrast policy.
 *  Run: `npm run themes:check` (plain Node, no DOM). Exit code 0 = all good,
 *  1 = at least one required pair failed. Structural violations (wrong count,
 *  duplicate ids, missing default) throw immediately. The table prints the
 *  two W6-D2 pairs per theme (onAccent/accentHover >= 4.5, ghost-hover
 *  >= 3) alongside the worst-pair summaries.
 */

import { THEMES } from './themes/definitions.js';
import { validateTheme } from './themes/validate.js';
import type { ThemeDefinition } from './themes/types.js';
import type { ValidationResult } from './themes/validate.js';

// @types/node is intentionally not a devDependency (zero runtime deps —
// CONVENTIONS.md rule 1); this module-scoped declaration types exactly what
// we use. If @types/node ever lands, it can simply shadow this.
declare const process: { exitCode: number };

interface ThemeFailure {
  theme: ThemeDefinition;
  result: ValidationResult;
}

/* ---- structural assertions (throw on violation) ---- */

if (THEMES.length !== 20) {
  throw new Error(`check-themes: expected exactly 20 themes, found ${THEMES.length}`);
}

const seenIds = new Set<string>();
for (const theme of THEMES) {
  if (seenIds.has(theme.id)) {
    throw new Error(`check-themes: duplicate theme id "${theme.id}"`);
  }
  seenIds.add(theme.id);
}

if (!seenIds.has('slate-noir')) {
  throw new Error('check-themes: default theme "slate-noir" is missing');
}

/* ---- contrast report ---- */

const COL_ID = 18;
const COL_MODE = 6;
const COL_RESULT = 7;
const COL_HOVER = 16;
const COL_GHOST = 9;
const pad = (s: string, n: number): string => (s.length >= n ? s : s + ' '.repeat(n - s.length));

/** The two W6-D2 pairs get their own columns: both were ungated at the
 *  W5-R3 audit (F1/F3), so the report keeps their per-theme ratios visible
 *  instead of only inside the worst-pair summaries. */
const pairRatio = (r: ValidationResult, name: string): string => {
  const pair = r.pairs.find((p) => p.name === name);
  return pair === undefined || pair.ratio < 0 ? '—' : `${pair.ratio.toFixed(2)}:1`;
};

const header =
  `${pad('THEME', COL_ID)}${pad('MODE', COL_MODE)}${pad('RESULT', COL_RESULT)}` +
  `${pad('ONACCENT/HOVER', COL_HOVER)}${pad('GHOST', COL_GHOST)}` +
  `${pad('WORST TEXT (>= 4.5)', 26)}WORST NON-TEXT (>= 3)`;
const rule = '-'.repeat(header.length);

const lines: string[] = [header, rule];
const failing: ThemeFailure[] = [];

for (const theme of THEMES) {
  const result = validateTheme(theme);
  const text = `${result.worstText.ratio.toFixed(2)}:1 ${result.worstText.name}`;
  const nonText = `${result.worstNonText.ratio.toFixed(2)}:1 ${result.worstNonText.name}`;
  const hover = pairRatio(result, 'onAccent/accentHover'); // 23rd pair (W6-D2)
  const ghost = pairRatio(result, 'accent/ghostHover'); // 24th pair (W6-D2)
  lines.push(
    `${pad(theme.id, COL_ID)}${pad(theme.appearance, COL_MODE)}` +
      `${pad(result.pass ? 'PASS' : 'FAIL', COL_RESULT)}` +
      `${pad(hover, COL_HOVER)}${pad(ghost, COL_GHOST)}` +
      `${pad(text, 26)}${nonText}`
  );
  if (!result.pass) {
    failing.push({ theme, result });
  }
  for (const note of result.notes) {
    lines.push(`${pad('', COL_ID)}  note: ${note}`);
  }
}

lines.push(rule);
if (failing.length === 0) {
  lines.push(`${THEMES.length}/${THEMES.length} themes pass the contrast policy.`);
} else {
  lines.push('FAILING PAIRS:');
  for (const { theme, result } of failing) {
    for (const pair of result.pairs) {
      if (pair.pass) continue;
      const actual =
        pair.ratio >= 0
          ? `${pair.ratio.toFixed(2)}:1`
          : `${pair.fg} on ${pair.bg} (unparseable)`;
      lines.push(
        `  ${theme.id}: ${pair.name} = ${actual}, required >= ${pair.required}:1`
      );
    }
  }
  lines.push(`${failing.length}/${THEMES.length} themes FAIL the contrast policy.`);
}

console.log(lines.join('\n'));
process.exitCode = failing.length === 0 ? 0 : 1;
