/** Theme gallery entry (themes.html → dist/themes-gallery.js) — the 20-theme
 *  draft showcase, owner: gallery agent (W2-B1).
 *
 *  Every theme renders as a LIVE mini-preview of the real UI: a scaled-down
 *  app mock (topbar + ledger + action + status) whose theme tokens are scoped
 *  to the PREVIEW element as inline custom properties. The registry applies
 *  themes through body[data-theme] rules, which cannot vary per card — so
 *  each card scopes its own vars by hand, as ONE style.cssText write (no
 *  per-property set). Everything below the preview stays on the PAGE's theme,
 *  so the gallery chrome itself always follows the currently applied theme
 *  and "Use this theme" re-skins the whole page live.
 *
 *  Standalone by design — no shell, no router (CONVENTIONS.md lists this
 *  entry separately). One settings dependency (W5-R3 F2): the page boots
 *  the settings store and "Use this theme" goes through the switcher's
 *  shared activateTheme() (apply + registry persist + gui_theme mirror),
 *  so a gallery pick survives the next app boot instead of being silently
 *  reverted to the store's stale value.
 *
 *  Boot safety (W4-D3): themes.html ships a static seed inside #gallery-root
 *  (a .gallery-fallback placeholder + <noscript> line) so a failed module
 *  load never shows a blank page; main() removes the seed on success and any
 *  bootstrap throw is rendered as a readable error panel into the root
 *  (app.ts's showBootError pattern).
 */

import { currentThemeId, getThemes, restoreTheme } from './themes/registry.js';
import { activateTheme } from './themes/switcher.js';
import { store } from './settings/store.js';
import { validateTheme } from './themes/validate.js';
import type { ThemeDefinition, ThemeTokens } from './themes/types.js';
import { c, iconEl } from './components/index.js';
import { initAll } from './interactions/index.js';

/* ------------------------------------------------------------------ */
/* static copy + token maps                                             */
/* ------------------------------------------------------------------ */

/** The four uploaded palettes (ids verified against definitions.ts):
 *  Ocean Depths, Sunset Boulevard, Modern Minimalist, Midnight Galaxy.
 *  Palette fidelity, checked against upload/*.md (W5-R3 F7): Ocean Depths
 *  and Midnight Galaxy carry all four uploaded hexes verbatim; Modern
 *  Minimalist keeps three of four (slate gray deepened for 4.5:1) and
 *  Sunset Boulevard one of four (its deep-purple ink — accent deepened,
 *  bg derived along the warm-sand family). The definition's origin string
 *  documents every nudge and is the source of truth, so those four cards
 *  print it in the footer (as a details line carrying the full text in its
 *  title too). */
const FACTORY_PALETTE_IDS: ReadonlySet<string> = new Set([
  'ocean-depths',
  'sunset-boulevard',
  'modern-minimalist',
  'midnight-galaxy',
]);

/** The five swatch-row tokens: 14px square + mono hex label + title. */
const SWATCH_TOKENS: ReadonlyArray<{
  key: keyof Pick<ThemeTokens, 'bg' | 'surface' | 'accent' | 'text' | 'ok'>;
  label: string;
}> = [
  { key: 'bg', label: 'bg' },
  { key: 'surface', label: 'surface' },
  { key: 'accent', label: 'accent' },
  { key: 'text', label: 'text' },
  { key: 'ok', label: 'ok' },
];

/** Every custom property a theme owns, for the "How themes differ" section:
 *  the eighteen --c-* colors, the shadow strength, the optional font stacks. */
const THEME_VARS: readonly string[] = [
  '--c-bg',
  '--c-surface',
  '--c-surface-alt',
  '--c-hairline',
  '--c-border',
  '--c-text',
  '--c-muted',
  '--c-accent',
  '--c-accent-hover',
  '--c-accent-soft',
  '--c-on-accent',
  '--c-ok',
  '--c-warn',
  '--c-err',
  '--c-err-fill',
  '--c-on-err',
  '--c-focus',
  '--c-scrim',
  '--shadow-strength',
  '--font-body',
  '--font-display',
];

/** The four themes built from an uploaded palette — their cards print the
 *  origin provenance (which hexes were kept verbatim and every nudge). */
function hasFactoryOrigin(id: string): boolean {
  return FACTORY_PALETTE_IDS.has(id);
}

/* ------------------------------------------------------------------ */
/* tiny DOM helpers                                                     */
/* ------------------------------------------------------------------ */

function make<K extends keyof HTMLElementTagNameMap>(
  tag: K,
  className?: string,
): HTMLElementTagNameMap[K] {
  const el = document.createElement(tag);
  if (className !== undefined) el.className = className;
  return el;
}

/** One inline run of copy: a plain string, or a `{ code }` chip. */
function fillInline(target: HTMLElement, parts: ReadonlyArray<string | { code: string }>): void {
  for (const part of parts) {
    if (typeof part === 'string') {
      target.appendChild(document.createTextNode(part));
      continue;
    }
    const chip = document.createElement('code');
    chip.textContent = part.code;
    target.appendChild(chip);
  }
}

/* ------------------------------------------------------------------ */
/* preview scoping — the card's theme, as inline custom properties      */
/* ------------------------------------------------------------------ */

/** The full token set of `t` as a cssText value. Mirrors the registry's
 *  DECL_ORDER exactly, including the derived pair: ThemeTokens carries no
 *  `focus` field — the registry emits `--c-focus: var(--c-accent)` and this
 *  scoped twin does the same (it resolves against the scoped accent). */
function previewCssText(t: ThemeDefinition): string {
  const k = t.tokens;
  const decls: string[] = [
    `--c-bg: ${k.bg}`,
    `--c-surface: ${k.surface}`,
    `--c-surface-alt: ${k.surfaceAlt}`,
    `--c-hairline: ${k.hairline}`,
    `--c-border: ${k.border}`,
    `--c-text: ${k.text}`,
    `--c-muted: ${k.muted}`,
    `--c-accent: ${k.accent}`,
    `--c-accent-hover: ${k.accentHover}`,
    `--c-accent-soft: ${k.accentSoft}`,
    `--c-on-accent: ${k.onAccent}`,
    `--c-ok: ${k.ok}`,
    `--c-warn: ${k.warn}`,
    `--c-err: ${k.err}`,
    `--c-err-fill: ${k.errFill}`,
    `--c-on-err: ${k.onErr}`,
    '--c-focus: var(--c-accent)',
    `--c-scrim: ${k.scrim}`,
    `--shadow-strength: ${String(k.shadowStrength)}`,
  ];
  if (t.fontBody !== undefined) decls.push(`--font-body: ${t.fontBody}`);
  if (t.fontDisplay !== undefined) decls.push(`--font-display: ${t.fontDisplay}`);
  return decls.join('; ');
}

/* ------------------------------------------------------------------ */
/* the mini app mock                                                    */
/* ------------------------------------------------------------------ */

function miniRow(label: string, value: string): HTMLElement {
  const row = make('div', 'mini__row');
  const labelEl = make('span', 'mini__label');
  labelEl.textContent = label;
  const valueEl = make('span', 'mini__value');
  valueEl.textContent = value;
  row.append(labelEl, valueEl);
  return row;
}

/** The miniature app window — pure HTML/CSS at 11px, no interactive
 *  controls. Deliberately NOT .tabnav/[role=tab] markup: the tab-pill
 *  interaction must not adopt these (they are inert labels in a draft). */
function buildPreview(t: ThemeDefinition): HTMLElement {
  const preview = make('div', 'theme-card__preview');
  // Illustrative miniature: keep it out of the accessibility tree — the card
  // meta (name, appearance, blurb, ratios, action) carries the meaning.
  preview.setAttribute('aria-hidden', 'true');
  // ONE cssText write scopes the whole theme token set to this element.
  preview.style.cssText = previewCssText(t);

  // topbar strip: brand dot + word, then three mini tabs (active = pill)
  const bar = make('div', 'mini__topbar');
  const brand = make('span', 'mini__brand');
  const brandDot = make('span', 'mini__dot');
  const brandLocal = make('span', 'mini__brand-local');
  brandLocal.textContent = 'Local';
  brand.append(brandDot, brandLocal, document.createTextNode(' WisperFlow'));

  const tabs = make('span', 'mini__tabs');
  const activeTab = make('span', 'mini__tab mini__tab--active');
  activeTab.textContent = 'Speech';
  const tabHistory = make('span', 'mini__tab');
  tabHistory.textContent = 'History';
  const tabSnippets = make('span', 'mini__tab');
  tabSnippets.textContent = 'Snippets';
  tabs.append(activeTab, tabHistory, tabSnippets);
  bar.append(brand, tabs);

  // two ledger rows, hairline separated — label in text, value in muted
  const rows = make('div', 'mini__rows');
  rows.append(miniRow('Model', 'small.en'), miniRow('Words today', '1,204'));

  // action row: one primary pill + the 8px status square with its word
  const foot = make('div', 'mini__foot');
  const primary = make('span', 'mini__btn');
  primary.textContent = 'Start dictation';
  const status = make('span', 'mini__status');
  const statusDot = make('span', 'mini__status-dot');
  status.append(statusDot, document.createTextNode('Ready'));
  foot.append(primary, status);

  preview.append(bar, rows, foot);
  return preview;
}

/* ------------------------------------------------------------------ */
/* the card                                                             */
/* ------------------------------------------------------------------ */

/** Live per-card state for the active-theme swap (both footer actions are
 *  prebuilt; only the hidden flag flips, so magnetic stays attached from the
 *  single initAll call and no re-init is ever needed). */
interface CardEntry {
  root: HTMLElement;
  theme: ThemeDefinition;
  useButton: HTMLButtonElement;
  activeBadge: HTMLSpanElement;
}

const entries: CardEntry[] = [];

/** 4.9 → "4.9"; the validator's (unreachable) empty-fallback ratio becomes an
 *  honest dash instead of "Infinity". Never invented — always validator data. */
function ratioLabel(r: number): string {
  return Number.isFinite(r) ? r.toFixed(1) : '—';
}

function buildCard(t: ThemeDefinition, index: number): HTMLElement {
  const card = make('article', 'theme-card');
  card.dataset.themeId = t.id;
  // programmatically focusable only (no tab stop): after "Use this theme"
  // hides the clicked button, focus anchors on the card instead of body
  card.tabIndex = -1;
  // mask reveal, staggered 0-3 and cycling across the twenty cards
  card.dataset.reveal = '';
  card.dataset.revealDelay = String(index % 4);

  const meta = make('div', 'theme-card__meta');

  // title row: theme name + appearance chip
  const titlebar = make('div', 'theme-card__titlebar');
  const name = make('h3', 'theme-card__name');
  name.textContent = t.name;
  const appearance = make('span', 'theme-card__appearance');
  appearance.textContent = t.appearance;
  appearance.title = `Appearance: ${t.appearance}`;
  titlebar.append(name, appearance);

  const blurb = make('p', 'theme-card__blurb');
  blurb.textContent = t.blurb;

  // swatch row: five 14px squares (bg, surface, accent, text, ok), hairline
  // framed, hex labels in mono — the squares carry titles
  const swatches = make('ul', 'theme-card__swatches');
  for (const s of SWATCH_TOKENS) {
    const item = make('li', 'theme-card__swatch');
    const hex = t.tokens[s.key];
    const square = make('span', 'theme-card__swatch-square');
    square.style.background = hex;
    square.title = `${s.label} — ${hex}`;
    const hexLabel = make('span', 'theme-card__swatch-hex');
    hexLabel.textContent = hex;
    item.append(square, hexLabel);
    swatches.appendChild(item);
  }

  // footer: provenance line (uploaded palettes), then action + ratios
  const footer = make('div', 'theme-card__footer');
  if (hasFactoryOrigin(t.id)) {
    const origin = make('p', 'theme-card__origin');
    origin.textContent = t.origin; // documents every lightness nudge
    origin.title = t.origin;
    footer.appendChild(origin);
  }

  const actionRow = make('div', 'theme-card__action-row');
  const action = make('span', 'theme-card__action');
  const useButton = c.button(
    'Use this theme',
    () => {
      // the app-menu switcher's own activation path (themes/switcher.ts):
      // applies + persists (registry) AND mirrors gui_theme into the
      // settings store, so the next app boot keeps this pick (W5-R3 F2)
      activateTheme(t.id);
      syncActive();
      // the clicked button disappears behind the Active badge — keep the
      // keyboard/AT context anchored on this card, not document.body
      card.focus({ preventScroll: true });
    },
    {
      variant: 'ghost', // ghost carries data-magnetic (components/button.ts)
      // C2-A8: twenty identical visible labels are ambiguous for voice
      // control / screen-reader rosters — the accessible name carries the
      // theme; the visible label stays short.
      ariaLabel: `Use ${t.name}`,
    },
  );
  const activeBadge = c.statusBadge('accent', 'Active');
  action.append(useButton, activeBadge);
  actionRow.appendChild(action);

  const verdict = validateTheme(t); // real numbers from the validator
  const ratios = make('span', 'theme-card__ratios');
  const text = verdict.worstText;
  const nonText = verdict.worstNonText;
  ratios.textContent = `${ratioLabel(text.ratio)}:1 text · ${ratioLabel(nonText.ratio)}:1 UI`;
  ratios.title =
    `Worst text pair ${text.name} at ${ratioLabel(text.ratio)}:1 · ` +
    `worst non-text pair ${nonText.name} at ${ratioLabel(nonText.ratio)}:1`;
  actionRow.appendChild(ratios);

  footer.appendChild(actionRow);

  meta.append(titlebar, blurb, swatches, footer);
  card.append(buildPreview(t), meta);

  entries.push({ root: card, theme: t, useButton, activeBadge });
  return card;
}

/** Reflect the applied theme on every card: the current one shows the Active
 *  badge, the others the Use button (both prebuilt — only hidden flips). */
function syncActive(): void {
  const current = currentThemeId();
  for (const entry of entries) {
    const isCurrent = entry.theme.id === current;
    entry.root.classList.toggle('is-current', isCurrent);
    entry.useButton.hidden = isCurrent;
    entry.activeBadge.hidden = !isCurrent;
  }
}

/* ------------------------------------------------------------------ */
/* page blocks                                                          */
/* ------------------------------------------------------------------ */

function buildHeader(): HTMLElement {
  const header = make('header', 'gallery-header');
  const h1 = make('h1');
  h1.textContent = 'Theme gallery';

  const lead = make('p', 'gallery-header__lead');
  lead.textContent = 'All 20 themes. Color only — layout, motion and components stay identical.';

  const note = make('p', 'gallery-header__note');
  const noteIcon = make('span', 'gallery-note__icon');
  noteIcon.setAttribute('aria-hidden', 'true');
  noteIcon.appendChild(iconEl('info'));
  const noteText = make('span');
  fillInline(noteText, [
    'Every theme passes WCAG: text >= 4.5:1, non-text >= 3:1 — enforced in CI via ',
    { code: 'npm run themes:check' },
    '.',
  ]);
  note.append(noteIcon, noteText);

  header.append(h1, lead, note);
  return header;
}

/** One group: h2 section header (with its hairline) + a grid of 10 cards. */
function buildSection(
  title: string,
  lead: string,
  themes: readonly ThemeDefinition[],
  startIndex: number,
): HTMLElement {
  const section = make('section', 'gallery-section');
  section.appendChild(c.section(title, lead));
  const grid = make('div', 'theme-grid');
  themes.forEach((t, i) => {
    grid.appendChild(buildCard(t, startIndex + i));
  });
  section.appendChild(grid);
  return section;
}

function buildDiffer(): HTMLElement {
  const section = make('section', 'gallery-section');
  section.appendChild(
    c.section('How themes differ', 'What changes between two themes — and what never does.'),
  );
  const body = make('div', 'gallery-differ');

  const colorOnly = make('p');
  colorOnly.textContent =
    'A theme is color and nothing more. Every definition supplies the same ' +
    'eighteen color tokens, a shadow strength and — only when a theme speaks ' +
    'with its own type — a body and display font stack. Layout, spacing, ' +
    'radii, motion and every component stay identical: swap the variables and ' +
    'the whole interface re-skins in place, which is exactly what the twenty ' +
    'mini-previews above demonstrate.';

  const vars = make('div', 'gallery-vars');
  vars.setAttribute('aria-label', 'Theme-owned custom properties');
  for (const name of THEME_VARS) {
    const chip = document.createElement('code');
    chip.textContent = name;
    vars.appendChild(chip);
  }

  const palettes = make('p');
  palettes.textContent =
    'Of the four uploaded palettes, Ocean Depths and Midnight Galaxy carry ' +
    'their hexes verbatim; Modern Minimalist keeps three of four (its slate ' +
    'gray deepened to pass the 4.5:1 text law) and Sunset Boulevard one of ' +
    'four (its deep-purple ink — the accent was deepened and the background ' +
    'derived along the warm-sand family). Every nudge is recorded in the ' +
    "definition's origin field — the source of truth for palette fidelity — " +
    'and those four cards print it in their footers.';

  body.append(colorOnly, vars, palettes);
  section.appendChild(body);
  return section;
}

/* ------------------------------------------------------------------ */
/* bootstrap                                                            */
/* ------------------------------------------------------------------ */

async function main(): Promise<void> {
  const root = document.querySelector<HTMLElement>('#gallery-root');
  if (root === null) return;

  // Frame FIRST: even a bootstrap throw below renders the boot-error panel
  // inside the padded page frame.
  root.classList.add('gallery');

  // Boot the settings store BEFORE rendering (W5-R3 F2). "Use this theme"
  // mirrors the pick into gui_theme through the shared activateTheme()
  // path, and the mirror silently skips an un-booted store — so the store
  // must be up before the first click. init() also applies gui_theme, the
  // same value the app itself boots with (app.ts store.init() re-applies
  // it and rewrites the registry key), so the gallery opens in the theme
  // the app will use; when the store is unavailable (host failure, blocked
  // storage) the registry's persisted localStorage choice stands instead.
  try {
    await store.init();
  } catch {
    restoreTheme();
  }

  // Drop the static seed (themes.html .gallery-fallback): it stays only
  // when this module never runs (module-load failure = outside JS reach).
  root.replaceChildren();
  root.appendChild(buildHeader());

  const all = getThemes();
  // definitions.ts order (verified): 0-9 theme-factory (ocean-depths …
  // midnight-galaxy), 10-19 the originals (slate-noir … deep-emerald).
  const factoryTen = all.slice(0, 10);
  const originalTen = all.slice(10);

  root.append(
    buildSection(
      'Theme-factory ten',
      'Generated by the theme factory from the four uploaded palettes and ' +
        'their color families — two kept verbatim, two nudged where the ' +
        'contrast law demanded it, every change documented on the card.',
      factoryTen,
      0,
    ),
    buildSection(
      'Original ten',
      'The hand-built Hairline set that shipped with the design language — ' +
        'the default plus nine companions, all under the same contrast law.',
      originalTen,
      factoryTen.length,
    ),
    buildDiffer(),
  );

  syncActive();
  initAll(root); // magnetic buttons attach; cards themselves are not magnetic
}

/** W4-D3 (C1-F3): a fully JS-rendered page must never blank-screen on a
 *  bootstrap throw — render a readable error into the root (app.ts's
 *  showBootError pattern; .boot-error is styled by pages/home.css, which
 *  themes.html loads through pages.css). */
function showBootError(err: unknown): void {
  const message =
    err instanceof Error ? `${err.name}: ${err.message}\n\n${err.stack ?? ''}` : String(err);
  const root = document.querySelector<HTMLElement>('#gallery-root');
  if (root === null) {
    document.body.textContent = message;
    return;
  }
  root.replaceChildren();
  // the page h1 (buildHeader) never rendered — the error title IS the page
  // title, so it takes the h1; same element classes, base.css scales h1
  const title = document.createElement('h1');
  title.textContent = 'The theme gallery failed to start';
  const lead = document.createElement('p');
  lead.className = 'muted';
  lead.textContent =
    'Bootstrap stopped early. Details below; the developer console may have more.';
  const pre = document.createElement('pre');
  pre.className = 'boot-error';
  pre.textContent = message;
  root.append(title, lead, pre);
}

// main() awaits the settings store, so a boot failure arrives as a promise
// rejection instead of a sync throw — same treatment it always got: never a
// blank page.
void main().catch((err: unknown): void => showBootError(err));
