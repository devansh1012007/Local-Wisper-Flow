/** Theme switcher — trigger[data-menu] + .menu sibling (the origin-menu /
 *  select-component markup contract), plain DOM, no components-library import.
 *  The panel uses the shared .menu / .menu__item / is-open / body.menu-open
 *  conventions so the origin-menu interaction and the shared menu styles
 *  attach transparently; everything the switcher needs on its own is injected
 *  as scoped .theme-switcher* styles.
 *
 *  W4-D3 rewrite (arrow keys double-stepped): this module previously kept its
 *  own document-level keydown listener plus standalone open/close focus logic
 *  next to origin-menu's, so every arrow moved two items. All of that is gone
 *  — origin-menu OWNS open/close, arrows/Home/End/Escape, typeahead, roving
 *  focus, body.menu-open and the trigger's aria-expanded (it attaches because
 *  the shell runs initAll() on the topbar right after mounting us; shell.ts).
 *  This module owns only content and state: rendering the items, applying +
 *  persisting the picked theme, and marking the active one (is-active + the
 *  leading check glyph, like the select component — color never carries the
 *  selected state alone).
 *
 *  Behavior (open/close mechanics are all origin-menu):
 *   - trigger click / Enter / Space / ArrowDown opens; Escape, outside
 *     pointer, Tab or a pick closes; arrows, Home/End and typeahead move
 *   - selecting a theme applies it immediately through activateTheme()
 *     (below) — the registry persists to localStorage and the settings
 *     store's gui_theme is mirrored fire-and-forget; the trigger label +
 *     is-active states update
 */
import { store } from '../settings/store.js';
import { applyTheme, currentThemeId, getThemes } from './registry.js';
const BASE_STYLE_ID = 'theme-switcher-rules';
/** Scoped presentation only — colors come from --c-* tokens, metrics from
 *  the shared app tokens with safe fallbacks for standalone use. Show/hide
 *  is NOT here: origin-menu.css owns `.menu` display (is-open/is-closing),
 *  so the 140ms close fade is never cut. */
const BASE_CSS = `
.theme-switcher { position: relative; display: inline-block; }
.theme-switcher__trigger { display: inline-flex; align-items: center; gap: 6px; }
.theme-switcher__chevron { transition: transform 180ms cubic-bezier(0.22, 1, 0.36, 1); }
.theme-switcher__trigger[aria-expanded="true"] .theme-switcher__chevron { transform: rotate(180deg); }
.theme-switcher__menu { position: absolute; top: calc(100% + 6px); left: 0; z-index: var(--z-menu, 100); min-width: 280px; max-height: 60vh; overflow-y: auto; }
.theme-switcher__swatches { display: inline-flex; gap: 2px; margin-right: 8px; flex: none; }
.theme-switcher__swatch { width: 10px; height: 10px; border-radius: 2px; box-shadow: inset 0 0 0 1px var(--c-hairline); }
.theme-switcher__meta { display: flex; flex-direction: column; align-items: flex-start; gap: 1px; min-width: 0; text-align: left; }
.theme-switcher__name { font-family: var(--font-display); color: var(--c-text); }
.theme-switcher__blurb { color: var(--c-muted); }
`;
function injectBaseStyles() {
    if (document.getElementById(BASE_STYLE_ID) !== null)
        return;
    const style = document.createElement('style');
    style.id = BASE_STYLE_ID;
    style.textContent = BASE_CSS;
    document.head.append(style);
}
function buildChevron() {
    const svg = document.createElementNS('http://www.w3.org/2000/svg', 'svg');
    svg.setAttribute('class', 'theme-switcher__chevron');
    svg.setAttribute('width', '12');
    svg.setAttribute('height', '12');
    svg.setAttribute('viewBox', '0 0 12 12');
    svg.setAttribute('aria-hidden', 'true');
    const path = document.createElementNS('http://www.w3.org/2000/svg', 'path');
    path.setAttribute('d', 'M2.5 4.5 6 8l3.5-3.5');
    path.setAttribute('fill', 'none');
    path.setAttribute('stroke', 'currentColor');
    path.setAttribute('stroke-width', '1.5');
    path.setAttribute('stroke-linecap', 'round');
    path.setAttribute('stroke-linejoin', 'round');
    svg.append(path);
    return svg;
}
/** Leading check glyph on the active item (inline twin of the select
 *  component's .menu__check — no components import, same 12px shape that
 *  components.css shows via `.menu__item.is-active .menu__check`). */
function buildCheck() {
    const svg = document.createElementNS('http://www.w3.org/2000/svg', 'svg');
    svg.setAttribute('class', 'menu__check');
    svg.setAttribute('width', '12');
    svg.setAttribute('height', '12');
    svg.setAttribute('viewBox', '0 0 12 12');
    svg.setAttribute('aria-hidden', 'true');
    const path = document.createElementNS('http://www.w3.org/2000/svg', 'path');
    path.setAttribute('d', 'M2 6.5 4.8 9.2 10 3.4');
    path.setAttribute('fill', 'none');
    path.setAttribute('stroke', 'currentColor');
    path.setAttribute('stroke-width', '1.5');
    path.setAttribute('stroke-linecap', 'round');
    path.setAttribute('stroke-linejoin', 'round');
    svg.append(path);
    return svg;
}
/** Mirror the pick into the settings store's gui_theme — fire-and-forget. The
 *  registry's localStorage write is the instant path; this keeps the store's
 *  snapshot in step, and gui_theme is what the next app boot re-applies
 *  (store.init → applyThemeSafely), so a pick from ANY surface — this
 *  topbar switcher or the theme gallery — survives the restart instead of
 *  being silently reverted to the store's stale value (W5-R3 F2). Skipped
 *  when the store has not booted (get() throws until init()) and when the
 *  host rejects the save — a host failure must never block a theme switch.
 *  No import cycle: the store imports themes/registry.js, never this
 *  module. */
function persistToStore(id) {
    try {
        store.get(); // throws before init(): nothing to sync yet
    }
    catch {
        return;
    }
    void store.save({ gui_theme: id }).catch(() => undefined);
}
/** The single-owner theme activation path, shared by this topbar switcher
 *  and the theme gallery (themes-gallery.ts imports it — one code path, no
 *  copy of the mirror logic). BOTH writes happen here: the registry applies
 *  + persists to localStorage, and the settings store's gui_theme is
 *  mirrored, so the next app boot agrees with the pick instead of silently
 *  reverting a gallery pick to the store's stale value (W5-R3 F2). */
export function activateTheme(id) {
    applyTheme(id); // applies + persists to localStorage (registry)
    persistToStore(id); // fire-and-forget settings mirror
}
let switcherSeq = 0;
/** Render the theme switcher into `container` (idempotent). The container
 *  becomes .theme-switcher holding the trigger button + .menu panel. */
export function mountThemeSwitcher(container) {
    if (container.dataset.themeSwitcherMounted === '1')
        return; // idempotent
    container.dataset.themeSwitcherMounted = '1';
    container.classList.add('theme-switcher');
    injectBaseStyles();
    const themes = getThemes();
    const currentId = currentThemeId();
    switcherSeq += 1;
    /* ---- trigger (origin-menu markup: [data-menu] + .menu sibling) ----
     * aria-expanded starts "false" and is managed from here on BY origin-menu
     * (its open/close and init fixups write it); this module never writes it
     * during open/close cycles — that was the double-toggle fight. */
    const trigger = document.createElement('button');
    trigger.type = 'button';
    trigger.className = 'theme-switcher__trigger';
    trigger.setAttribute('data-menu', '');
    trigger.setAttribute('data-magnetic', '');
    trigger.setAttribute('aria-haspopup', 'menu');
    trigger.setAttribute('aria-expanded', 'false');
    const label = document.createElement('span');
    label.className = 'theme-switcher__label';
    trigger.append(label, buildChevron());
    /* ---- panel + items (select-component shape: menuitem + is-active) ---- */
    const panel = document.createElement('div');
    panel.className = 'menu theme-switcher__menu';
    panel.id = `theme-switcher-menu-${switcherSeq}`;
    panel.setAttribute('role', 'menu');
    panel.setAttribute('aria-label', 'Themes');
    trigger.setAttribute('aria-controls', panel.id);
    const items = [];
    for (const theme of themes) {
        const item = document.createElement('button');
        item.type = 'button';
        item.className = 'menu__item';
        // origin-menu's ARIA fixup normalizes any non-menuitem role to menuitem,
        // so the selected state is carried by is-active + the check glyph, not by
        // menuitemradio/aria-checked (which it would strip on first open).
        item.setAttribute('role', 'menuitem');
        item.setAttribute('data-theme-id', theme.id);
        // W1 finding 2 fix: the accessible name is the theme NAME only — the
        // visible name + blurb spans would otherwise concatenate into one
        // string for screen readers and voice control.
        item.setAttribute('aria-label', theme.name);
        item.append(buildCheck());
        const swatches = document.createElement('span');
        swatches.className = 'theme-switcher__swatches';
        swatches.setAttribute('aria-hidden', 'true');
        for (const color of [theme.tokens.bg, theme.tokens.surface, theme.tokens.accent, theme.tokens.hairline]) {
            const swatch = document.createElement('span');
            swatch.className = 'theme-switcher__swatch';
            swatch.style.background = color;
            swatches.append(swatch);
        }
        const meta = document.createElement('span');
        meta.className = 'theme-switcher__meta';
        const name = document.createElement('span');
        name.className = 'theme-switcher__name text-sm';
        name.textContent = theme.name;
        const blurb = document.createElement('span');
        blurb.className = 'theme-switcher__blurb text-xs muted';
        blurb.textContent = theme.blurb;
        meta.append(name, blurb);
        item.append(swatches, meta);
        items.push({ el: item, theme });
        panel.append(item);
    }
    container.append(trigger, panel);
    /* ---- state helpers ---- */
    /** Update label + is-active markers only — no side effects. */
    function syncSelection(themeId, themeName) {
        label.textContent = `Theme: ${themeName}`;
        for (const item of items) {
            item.el.classList.toggle('is-active', item.theme.id === themeId);
        }
    }
    function selectTheme(theme) {
        activateTheme(theme.id); // shared path: registry persist + store mirror
        syncSelection(theme.id, theme.name);
    }
    // Initial state: reflect whatever is currently applied — WITHOUT applying
    // anything, so mounting cannot clobber a persisted theme before
    // restoreTheme() has run.
    const initial = themes.find((t) => t.id === currentId);
    syncSelection(currentId, initial !== undefined ? initial.name : currentId);
    /* ---- events ----
     * The trigger needs NO listener here: origin-menu's wireTrigger owns the
     * click/Enter/Space/Arrow toggle (verified cycle: click opens → item click
     * closes via its document-capture listener and refocuses the trigger →
     * Escape/outside/Tab close). Selection is delegated on the panel, like the
     * select component: the theme applies everywhere, and the close is a
     * no-op-when-origin-menu-already-closed fallback for standalone use. */
    panel.addEventListener('click', (e) => {
        const target = e.target;
        if (!(target instanceof Element))
            return;
        const itemEl = target.closest('.menu__item');
        if (!(itemEl instanceof HTMLElement))
            return;
        const entry = items.find((i) => i.el === itemEl);
        if (entry === undefined)
            return;
        selectTheme(entry.theme);
        // idempotent fallback close — same values origin-menu's document-capture
        // listener already wrote a tick earlier; when it ran, .is-closing keeps
        // the panel mounted until its fade timer finishes
        trigger.setAttribute('aria-expanded', 'false');
        panel.classList.remove('is-open');
    });
}
