/** CI entry — validates every theme against the contrast policy.
 *  Run: `npm run themes:check` (plain Node, no DOM). Exit code 0 = all good,
 *  1 = at least one required pair failed. Structural violations (wrong count,
 *  duplicate ids, missing default) throw immediately.
 */
import { THEMES } from './themes/definitions.js';
import { validateTheme } from './themes/validate.js';
/* ---- structural assertions (throw on violation) ---- */
if (THEMES.length !== 20) {
    throw new Error(`check-themes: expected exactly 20 themes, found ${THEMES.length}`);
}
const seenIds = new Set();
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
const pad = (s, n) => (s.length >= n ? s : s + ' '.repeat(n - s.length));
const header = `${pad('THEME', COL_ID)}${pad('MODE', COL_MODE)}${pad('RESULT', COL_RESULT)}` +
    `${pad('WORST TEXT (>= 4.5)', 26)}WORST NON-TEXT (>= 3)`;
const rule = '-'.repeat(header.length);
const lines = [header, rule];
const failing = [];
for (const theme of THEMES) {
    const result = validateTheme(theme);
    const text = `${result.worstText.ratio.toFixed(2)}:1 ${result.worstText.name}`;
    const nonText = `${result.worstNonText.ratio.toFixed(2)}:1 ${result.worstNonText.name}`;
    lines.push(`${pad(theme.id, COL_ID)}${pad(theme.appearance, COL_MODE)}` +
        `${pad(result.pass ? 'PASS' : 'FAIL', COL_RESULT)}` +
        `${pad(text, 26)}${nonText}`);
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
}
else {
    lines.push('FAILING PAIRS:');
    for (const { theme, result } of failing) {
        for (const pair of result.pairs) {
            if (pair.pass)
                continue;
            const actual = pair.ratio >= 0
                ? `${pair.ratio.toFixed(2)}:1`
                : `${pair.fg} on ${pair.bg} (unparseable)`;
            lines.push(`  ${theme.id}: ${pair.name} = ${actual}, required >= ${pair.required}:1`);
        }
    }
    lines.push(`${failing.length}/${THEMES.length} themes FAIL the contrast policy.`);
}
console.log(lines.join('\n'));
process.exitCode = failing.length === 0 ? 0 : 1;
