/** Theme switcher — trigger[data-menu] + .menu sibling (the origin-menu
 *  markup contract), fully standalone: plain DOM, no components-library
 *  import. The panel uses the shared .menu / .menu__item / is-open /
 *  body.menu-open conventions so the origin-menu interaction and the shared
 *  menu styles attach transparently; everything the switcher needs to work
 *  on its own is injected as scoped .theme-switcher* styles.
 *
 *  Behavior:
 *   - trigger click toggles the panel (reconciled in a microtask so a
 *     separately attached origin-menu toggle cannot double-flip it)
 *   - panel opens from the pointer origin (--origin-x/--origin-y) and
 *     focuses the active theme item
 *   - selecting a theme applies it immediately (applyTheme persists to
 *     localStorage), updates the trigger label + is-active states, and
 *     closes the panel
 *   - Escape, outside pointer, arrow/Home/End keys work even when no menu
 *     module is attached
 */
import { applyTheme, currentThemeId, getThemes } from './registry.js';
const BASE_STYLE_ID = 'theme-switcher-rules';
/** Scoped presentation only — colors come from --c-* tokens, metrics from
 *  the shared app tokens with safe fallbacks for standalone use. */
const BASE_CSS = `
.theme-switcher { position: relative; display: inline-block; }
.theme-switcher__trigger { display: inline-flex; align-items: center; gap: 6px; }
.theme-switcher__chevron { transition: transform 180ms cubic-bezier(0.22, 1, 0.36, 1); }
.theme-switcher__trigger[aria-expanded="true"] .theme-switcher__chevron { transform: rotate(180deg); }
.theme-switcher__menu { position: absolute; top: calc(100% + 6px); left: 0; z-index: var(--z-menu, 100); min-width: 280px; max-height: 60vh; overflow-y: auto; display: none; }
.theme-switcher__menu.is-open { display: block; }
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
    /* ---- trigger (origin-menu markup: [data-menu] + .menu sibling) ---- */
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
    /* ---- panel + items ---- */
    const panel = document.createElement('div');
    panel.className = 'menu theme-switcher__menu';
    panel.setAttribute('role', 'menu');
    panel.setAttribute('aria-label', 'Themes');
    const items = [];
    for (const theme of themes) {
        const item = document.createElement('button');
        item.type = 'button';
        item.className = 'menu__item';
        item.setAttribute('role', 'menuitemradio');
        item.setAttribute('data-theme-id', theme.id);
        // W1 finding 2 fix: the accessible name is the theme NAME only — the
        // visible name + blurb spans would otherwise concatenate into one
        // string for screen readers and voice control.
        item.setAttribute('aria-label', theme.name);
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
        item.addEventListener('click', () => {
            selectTheme(theme);
            closeMenu();
            trigger.focus();
        });
        items.push({ el: item, theme });
        panel.append(item);
    }
    container.append(trigger, panel);
    /* ---- state helpers ---- */
    const isOpen = () => panel.classList.contains('is-open');
    /** Update label + is-active/aria-checked markers only — no side effects. */
    function syncSelection(themeId, themeName) {
        label.textContent = `Theme: ${themeName}`;
        for (const item of items) {
            const active = item.theme.id === themeId;
            item.el.classList.toggle('is-active', active);
            item.el.setAttribute('aria-checked', active ? 'true' : 'false');
        }
    }
    function selectTheme(theme) {
        applyTheme(theme.id); // applies + persists to localStorage
        syncSelection(theme.id, theme.name);
    }
    function openMenu(x, y) {
        const rect = trigger.getBoundingClientRect();
        // keyboard activation reports 0,0 — open from the trigger instead
        const px = x === 0 && y === 0 ? rect.left + rect.width / 2 : x;
        const py = y === 0 && y === 0 ? rect.bottom : y;
        panel.style.setProperty('--origin-x', `${Math.round(px)}px`);
        panel.style.setProperty('--origin-y', `${Math.round(py)}px`);
        panel.classList.add('is-open');
        document.body.classList.add('menu-open');
        trigger.setAttribute('aria-expanded', 'true');
        const initial = items.find((i) => i.el.classList.contains('is-active')) ?? items[0];
        initial?.el.focus();
    }
    function closeMenu() {
        panel.classList.remove('is-open');
        document.body.classList.remove('menu-open');
        trigger.setAttribute('aria-expanded', 'false');
    }
    // Initial state: reflect whatever is currently applied — WITHOUT applying
    // anything, so mounting cannot clobber a persisted theme before
    // restoreTheme() has run.
    const initial = themes.find((t) => t.id === currentId);
    syncSelection(currentId, initial !== undefined ? initial.name : currentId);
    /* ---- events ---- */
    // Toggle is reconciled AFTER all click listeners (ours + any menu module's)
    // have run: remember the pre-click state, then enforce "toggled once" in a
    // microtask. This keeps the switcher standalone AND safe next to a menu
    // module that toggles .is-open itself.
    trigger.addEventListener('click', (e) => {
        const wasOpen = isOpen();
        window.queueMicrotask(() => {
            if (isOpen() !== !wasOpen) {
                if (wasOpen) {
                    closeMenu();
                }
                else {
                    openMenu(e.clientX, e.clientY);
                }
            }
        });
    });
    // Escape closes even when no menu module is attached.
    document.addEventListener('keydown', (e) => {
        if (!isOpen())
            return;
        if (e.key === 'Escape') {
            closeMenu();
            trigger.focus();
            return;
        }
        if (e.key === 'Home') {
            e.preventDefault();
            const first = items[0];
            first?.el.focus();
            return;
        }
        if (e.key === 'End') {
            e.preventDefault();
            const last = items[items.length - 1];
            last?.el.focus();
            return;
        }
        if (e.key !== 'ArrowDown' && e.key !== 'ArrowUp')
            return;
        e.preventDefault();
        const dir = e.key === 'ArrowDown' ? 1 : -1;
        const count = items.length;
        if (count === 0)
            return;
        const idx = items.findIndex((i) => i.el === document.activeElement);
        const base = idx === -1 ? (dir === 1 ? -1 : 0) : idx;
        const next = items[(base + dir + count) % count];
        next?.el.focus();
    });
    // Click outside closes (menu modules may do this too; closing is idempotent).
    document.addEventListener('pointerdown', (e) => {
        if (!isOpen())
            return;
        if (e.target instanceof Node && container.contains(e.target))
            return;
        closeMenu();
    });
}
