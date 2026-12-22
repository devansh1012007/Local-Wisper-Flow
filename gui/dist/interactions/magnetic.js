/** magnetic.ts — micro-interaction #1 (CONVENTIONS.md): [data-magnetic]
 *  buttons, chips and pills translate toward the cursor while it is within a
 *  proximity radius, and spring back on leave. Geometry is JS-owned inline
 *  transform:translate() ONLY; the release spring is a CSS class so the
 *  transition never fights the per-frame JS writes (see magnetic.css).
 *
 *  Pure DOM utility — imports only from ./motion.js. */
import { motionOkay, clamp } from './motion.js';
const SELECTOR = '[data-magnetic]';
const RELEASE_CLASS = 'is-releasing';
const DEFAULT_RADIUS = 48; // px of proximity around the element rect
const DEFAULT_STRENGTH = 0.18; // pull = distance-to-center * strength
const MAX_DISPLACEMENT = 6; // px — CONVENTIONS.md: max displacement ~6px
const FOLLOW = 0.3; // per-frame lerp toward the target (ease-out follow)
const RELEASE_SETTLE_MS = 240; // var(--dur-2) = 180ms transition + margin
/* Module-level state = per document (one module instance per document). */
const attached = new WeakSet(); // idempotency guard on re-render
const magnets = new Set(); // live registry for the ONE shared rAF loop
let globalsBound = false;
let raf = 0;
export function initMagnetic(root) {
    const found = [];
    // DECISION: also match the root itself, not just its descendants — pages
    // may hand us the marked element as the root.
    if (root instanceof Element && root.matches(SELECTOR)) {
        found.push(root);
    }
    root.querySelectorAll(SELECTOR).forEach((el) => found.push(el));
    if (found.length === 0)
        return;
    pruneDetached(); // route renders replace whole subtrees — drop the dead ones
    for (const el of found) {
        if (attached.has(el))
            continue; // INVARIANT: init is idempotent
        attached.add(el);
        magnets.add({
            el,
            radius: positiveAttr(el, 'data-magnetic-radius', DEFAULT_RADIUS),
            strength: clamp(finiteAttr(el, 'data-magnetic-strength', DEFAULT_STRENGTH), 0, 1),
            targetX: 0,
            targetY: 0,
            currentX: 0,
            currentY: 0,
            active: false,
            releasing: false,
            releaseTimer: 0,
        });
    }
    bindGlobals();
}
/* Document-level listeners (attached once): the proximity radius extends
 * OUTSIDE each element, so per-element enter/leave can never see it. */
function bindGlobals() {
    if (globalsBound)
        return;
    globalsBound = true;
    document.addEventListener('pointermove', onPointerMove, { passive: true });
    document.addEventListener('pointercancel', onPointerCancel);
    document.addEventListener('pointerout', onPointerOut);
    window.addEventListener('blur', onWindowBlur);
}
function onPointerMove(e) {
    // Touch pointers never attract (spec); pen hovers like a mouse.
    if (e.pointerType !== 'mouse' && e.pointerType !== 'pen')
        return;
    // DECISION: re-check per move so a mid-session preference change flattens
    // instantly (CONVENTIONS.md rule 4) instead of waiting for a re-render.
    if (!motionOkay()) {
        releaseAll();
        return;
    }
    if (magnets.size === 0)
        return;
    pruneDetached();
    const menuOpen = document.body?.classList.contains('menu-open') ?? false;
    let needsFrame = false;
    for (const m of magnets) {
        if (menuOpen || isMuted(m.el)) {
            deactivate(m); // disabled controls / open menus do not attract
            continue;
        }
        const rect = m.el.getBoundingClientRect();
        // hidden/zero-size elements cannot attract (their rect degenerates to 0,0)
        if (rect.width <= 0 || rect.height <= 0) {
            deactivate(m);
            continue;
        }
        // proximity = distance from the pointer to the closest point of the rect
        const dx = e.clientX - clamp(e.clientX, rect.left, rect.right);
        const dy = e.clientY - clamp(e.clientY, rect.top, rect.bottom);
        if (dx * dx + dy * dy > m.radius * m.radius) {
            deactivate(m); // left the proximity → spring back (CSS class)
            continue;
        }
        // pull toward the cursor, capped at MAX_DISPLACEMENT
        let tx = (e.clientX - (rect.left + rect.width / 2)) * m.strength;
        let ty = (e.clientY - (rect.top + rect.height / 2)) * m.strength;
        const len = Math.hypot(tx, ty);
        if (len > MAX_DISPLACEMENT) {
            const k = MAX_DISPLACEMENT / len;
            tx *= k;
            ty *= k;
        }
        if (!m.active) {
            m.active = true;
            // W5-R5-F7: promote the compositor layer for the engagement only —
            // the transform is written every frame from here until the release
            // spring settles; finishRelease drops the hint again. No static
            // will-change in magnetic.css anymore (no idle layers).
            m.el.style.willChange = 'transform';
            if (m.releasing)
                takeOverFromRelease(m);
        }
        m.targetX = tx;
        m.targetY = ty;
        needsFrame = true;
    }
    if (needsFrame && raf === 0)
        raf = requestAnimationFrame(tick);
}
/** The one shared rAF loop (per document) — never one loop per element.
 *  Self-terminates when every engaged magnet has converged; the next
 *  pointermove restarts it. */
function tick() {
    let running = false;
    for (const m of magnets) {
        if (!m.active || m.releasing)
            continue; // CSS owns a releasing magnet
        // ease-out follow: lerp current toward target each frame
        m.currentX += (m.targetX - m.currentX) * FOLLOW;
        m.currentY += (m.targetY - m.currentY) * FOLLOW;
        if (Math.abs(m.targetX - m.currentX) < 0.1 && Math.abs(m.targetY - m.currentY) < 0.1) {
            m.currentX = m.targetX; // snap the residue: no sub-pixel jitter at rest
            m.currentY = m.targetY;
        }
        else {
            running = true;
        }
        m.el.style.transform = `translate(${m.currentX.toFixed(2)}px, ${m.currentY.toFixed(2)}px)`;
    }
    raf = running ? requestAnimationFrame(tick) : 0;
}
function deactivate(m) {
    if (!m.active && !m.releasing)
        return;
    m.active = false;
    m.targetX = 0;
    m.targetY = 0;
    if (m.releasing)
        return; // already springing back
    m.releasing = true;
    // CSS owns the release (see magnetic.css): the transition exists only while
    // this class is present, so it never fights the JS follow writes.
    m.el.classList.add(RELEASE_CLASS);
    m.el.style.transform = 'translate(0px, 0px)';
    // Fallback timer instead of transitionend: that event does not fire when
    // the element is hidden or unmounted mid-transition.
    m.releaseTimer = window.setTimeout(() => finishRelease(m), RELEASE_SETTLE_MS);
}
function finishRelease(m) {
    if (!m.releasing)
        return;
    m.releasing = false;
    m.currentX = 0;
    m.currentY = 0;
    window.clearTimeout(m.releaseTimer);
    m.el.classList.remove(RELEASE_CLASS);
    // Clear the inline transform so CSS-only states (e.g. the .btn--ghost:hover
    // scale) are not overridden by a stale translate.
    m.el.style.transform = '';
    // W5-R5-F7: engagement over — drop the compositor-layer hint too, so
    // released magnets do not keep a layer promoted.
    m.el.style.willChange = '';
}
/** Pointer re-entered the radius while a release is in flight: adopt the
 *  visual mid-release position so the hand-off does not jump. */
function takeOverFromRelease(m) {
    const t = getComputedStyle(m.el).transform;
    if (t && t !== 'none') {
        try {
            const mtx = new DOMMatrixReadOnly(t);
            m.currentX = mtx.m41;
            m.currentY = mtx.m42;
        }
        catch {
            // unparsable matrix (should not happen): keep the last JS-known values
        }
    }
    m.releasing = false;
    window.clearTimeout(m.releaseTimer);
    m.el.classList.remove(RELEASE_CLASS); // BEFORE the JS writes resume
}
function releaseAll() {
    for (const m of magnets)
        deactivate(m);
}
function onPointerCancel() {
    releaseAll();
}
function onPointerOut(e) {
    // relatedTarget null = the pointer left the window entirely
    if (e.relatedTarget === null)
        releaseAll();
}
function onWindowBlur() {
    releaseAll(); // alt-tab: the cursor is gone, nothing should stay pulled
}
function isMuted(el) {
    return el.hasAttribute('disabled') || el.getAttribute('aria-disabled') === 'true';
}
function pruneDetached() {
    // The registry is a strong Set: drop unmounted magnets so route renders
    // cannot leak, and delete from the WeakSet so a re-inserted element can
    // re-register (magnets carry no per-element listeners).
    for (const m of magnets) {
        if (!m.el.isConnected) {
            window.clearTimeout(m.releaseTimer);
            magnets.delete(m);
            attached.delete(m.el);
        }
    }
}
function positiveAttr(el, name, fallback) {
    const v = parseFloat(el.getAttribute(name) ?? '');
    return Number.isFinite(v) && v > 0 ? v : fallback;
}
function finiteAttr(el, name, fallback) {
    const v = parseFloat(el.getAttribute(name) ?? '');
    return Number.isFinite(v) ? v : fallback;
}
