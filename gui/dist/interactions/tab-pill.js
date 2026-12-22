/** tab-pill.ts — micro-interaction #2 (CONVENTIONS.md): a single .tab-pill
 *  element glides under the active tab of every .tabnav strip. Geometry is
 *  transform-only (translateX + scaleX — never width/left). The shell owns
 *  aria-selected; this module only reflects .is-active geometry. */
import { motionOkay } from './motion.js';
const STRIP_SELECTOR = '.tabnav';
const PILL_SELECTOR = '.tab-pill';
const READY_CLASS = 'is-ready';
const BASE_WIDTH = 100; // px — inline base width; scaleX = tabWidth / BASE_WIDTH
const RESIZE_DEBOUNCE_MS = 100;
const wired = new WeakSet(); // strips that have pill + click listener
const strips = new Set(); // live strips for the global listeners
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
        moveTabPill(nav); // re-placement on every init: route renders change geometry
    }
    bindGlobals();
    // Ordering safety: the shell may init before the router paints the first
    // .is-active — one rAF re-check covers that (spec: "rAF once after init").
    requestAnimationFrame(recomputeAll);
}
/** Reflect the pill geometry of the active tab of one strip. Exported for
 *  this module's own listeners (index.ts is frozen — not re-exported there). */
export function moveTabPill(tabnav) {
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
    // left edge: transform-origin is left).
    const pillRect = pill.getBoundingClientRect();
    const x = tabRect.left - pillRect.left + readTranslateX(pill);
    // offsetWidth is the layout width (transforms do not affect it), so a
    // shell-created pill with a different base width still scales correctly.
    const base = pill.offsetWidth || BASE_WIDTH;
    pill.style.transform = `translateX(${x.toFixed(2)}px) scaleX(${(tabRect.width / base).toFixed(4)})`;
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
    window.setTimeout(() => moveTabPill(nav), 0);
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
        moveTabPill(nav);
}
function pruneDetached() {
    // strips is a strong Set: drop unmounted strips (route renders). `wired` is
    // NOT cleared — it prevents double-binding a re-inserted strip's listener.
    for (const nav of strips) {
        if (!nav.isConnected)
            strips.delete(nav);
    }
}
