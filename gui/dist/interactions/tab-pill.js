/** tab-pill.ts — micro-interaction #2 (CONVENTIONS.md): a single .tab-pill
 *  element glides under the active tab of every .tabnav strip. Geometry is
 *  transform-only (translateX + scaleX — never width/left). The shell owns
 *  aria-selected; this module only reflects .is-active geometry.
 *
 *  C4-1: the pill's stylesheet may carry its OWN base transform — home.css
 *  centers the topbar pill with `top: 50%; transform: translateY(-50%)`. An
 *  inline translateX/scaleX alone would clobber that Y and drop the pill
 *  ~half its height (the strip then grows a scrollable overhang: scrollHeight
 *  65 > 51). The base Y is therefore read from the computed matrix BEFORE
 *  the first placement — once per strip — and re-emitted ahead of every
 *  inline write. */
import { motionOkay } from './motion.js';
const STRIP_SELECTOR = '.tabnav';
const PILL_SELECTOR = '.tab-pill';
const READY_CLASS = 'is-ready';
const BASE_WIDTH = 100; // px — inline base width; scaleX = tabWidth / BASE_WIDTH
const RESIZE_DEBOUNCE_MS = 100;
const wired = new WeakSet(); // strips that have pill + click listener
const strips = new Set(); // live strips for the global listeners
/** Base translateY per strip (px), captured once — strictly BEFORE the first
 *  placement. After it the computed transform is OUR inline value, never the
 *  stylesheet's, so it must not be re-read. */
const baseY = new WeakMap();
let globalsBound = false;
let resizeTimer = 0;
export function initTabPills(root) {
    const found = [];
    // DECISION: also match the root itself — init(document) vs init(el) both work.
    if (root instanceof Element && root.matches(STRIP_SELECTOR)) {
        found.push(root);
    }
    root.querySelectorAll(STRIP_SELECTOR).forEach((el) => found.push(el));
    if (found.length === 0)
        return;
    pruneDetached();
    for (const nav of found) {
        // INVARIANT: one click listener per strip, ever (the WeakSet guard outlives
        // unmounts so a re-inserted strip never double-binds).
        if (!wired.has(nav)) {
            wired.add(nav);
            ensurePill(nav);
            nav.addEventListener('click', onStripClick);
        }
        strips.add(nav); // (re-)join the live registry; Set.add is idempotent
        placeTabPill(nav); // re-placement on every init: route renders change geometry
    }
    bindGlobals();
    // Ordering safety: the shell may init before the router paints the first
    // .is-active — one rAF re-check covers that (spec: "rAF once after init").
    requestAnimationFrame(recomputeAll);
}
/** Reflect the pill geometry of the active tab of one strip.
 *  Module-internal (C3-F13: no external callers — index.ts does not
 *  re-export it). */
function placeTabPill(tabnav) {
    const pill = tabnav.querySelector(PILL_SELECTOR);
    if (!pill)
        return;
    const active = tabnav.querySelector('[data-tab].is-active');
    if (!active) {
        pill.classList.remove(READY_CLASS); // no active tab: keep the pill dark
        return;
    }
    const tabRect = active.getBoundingClientRect();
    if (tabRect.width <= 0 || tabRect.height <= 0) {
        pill.classList.remove(READY_CLASS); // hidden strip — never show a bogus pill
        return;
    }
    // x is measured against the pill's own pre-transform left edge, in the same
    // viewport space as the tab — self-correcting for strip borders, padding and
    // a horizontally scrolled strip. getBoundingClientRect() includes the
    // current translateX, so it is subtracted back out (scaleX never moves the
    // left edge: transform-origin is left; the leading translateY below moves
    // nothing horizontally either).
    const pillRect = pill.getBoundingClientRect();
    const x = tabRect.left - pillRect.left + readTranslateX(pill);
    // offsetWidth is the layout width (transforms do not affect it), so a
    // shell-created pill with a different base width still scales correctly.
    const base = pill.offsetWidth || BASE_WIDTH;
    const y = baseTranslateY(tabnav, pill);
    // The leading translateY re-emits the stylesheet's vertical centering
    // (C4-1). Translations stay AHEAD of scaleX so they are never scaled.
    pill.style.transform = `translateY(${y.toFixed(2)}px) translateX(${x.toFixed(2)}px) scaleX(${(tabRect.width / base).toFixed(4)})`;
    if (pill.classList.contains(READY_CLASS))
        return;
    if (!motionOkay()) {
        pill.classList.add(READY_CLASS); // reduced motion: place directly, no glide
        return;
    }
    // First placement must not animate from x=0: reveal one frame AFTER the
    // transform lands, so the .is-ready transition only applies to later moves.
    requestAnimationFrame(() => {
        pill.classList.add(READY_CLASS);
    });
}
/** The pill's base translateY (px) as the stylesheet set it — home.css
 *  centers with `translateY(-50%)`; tab-pill.css's own twin sets none (Y=0).
 *  Read from the computed matrix (DOMMatrixReadOnly.m42) ONCE per strip,
 *  strictly before the first inline placement; none / unparsable / identity
 *  → 0. Early-return paths above never reach this, so a hidden strip is
 *  never cached. */
function baseTranslateY(nav, pill) {
    const cached = baseY.get(nav);
    if (cached !== undefined)
        return cached;
    let y = 0;
    const t = getComputedStyle(pill).transform;
    if (t && t !== 'none') {
        try {
            const m = new DOMMatrixReadOnly(t);
            if (!m.isIdentity)
                y = m.m42;
        }
        catch {
            y = 0; // unparsable value — treat as no base transform
        }
    }
    baseY.set(nav, y);
    return y;
}
/** The pill is a single child of the strip; the shell may create it itself —
 *  never duplicate. */
function ensurePill(nav) {
    if (nav.querySelector(PILL_SELECTOR))
        return;
    const pill = document.createElement('span');
    pill.className = 'tab-pill';
    pill.style.width = BASE_WIDTH + 'px';
    pill.setAttribute('aria-hidden', 'true'); // decorative geometry
    nav.append(pill);
}
/** Delegated click listener on the strip (not per tab). */
function onStripClick(e) {
    const nav = e.currentTarget;
    if (!(nav instanceof HTMLElement))
        return;
    const target = e.target;
    if (!(target instanceof Element) || !target.closest('[data-tab]'))
        return;
    // The tab's own click handler navigates; .is-active flips inside the
    // hashchange task (which runs before this timeout) — re-check one task later.
    window.setTimeout(() => placeTabPill(nav), 0);
}
function bindGlobals() {
    if (globalsBound)
        return;
    globalsBound = true;
    // route changes toggle .is-active inside the router's hashchange handler —
    // a rAF runs after every hashchange listener has finished, whichever order
    // the router's listener and ours were registered in.
    window.addEventListener('hashchange', () => requestAnimationFrame(recomputeAll));
    window.addEventListener('resize', () => {
        window.clearTimeout(resizeTimer);
        resizeTimer = window.setTimeout(recomputeAll, RESIZE_DEBOUNCE_MS);
    });
    // font swaps change tab label widths — re-measure once fonts settle
    void document.fonts.ready.then(() => recomputeAll());
}
/** The pill's current translateX (0 when it has never been placed). */
function readTranslateX(el) {
    const t = getComputedStyle(el).transform;
    if (!t || t === 'none')
        return 0;
    try {
        return new DOMMatrixReadOnly(t).m41;
    }
    catch {
        return 0;
    }
}
function recomputeAll() {
    pruneDetached();
    for (const nav of strips)
        placeTabPill(nav);
}
function pruneDetached() {
    // strips is a strong Set: drop unmounted strips (route renders). `wired` is
    // NOT cleared — it prevents double-binding a re-inserted strip's listener.
    for (const nav of strips) {
        if (!nav.isConnected)
            strips.delete(nav);
    }
}
