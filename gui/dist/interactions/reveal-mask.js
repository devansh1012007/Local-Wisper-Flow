/** reveal-mask — sections reveal on entry through a mask sweep
 *  (micro-interaction 8). Mask ONLY: no opacity fade, no translateY
 *  (CONVENTIONS.md #8) — the element's layout never moves.
 *
 * MARKUP CONTRACT (pages): <section data-reveal data-reveal-delay="0..3"> …
 *   - .reveal-hidden (added here, synchronously with render, so the mask is on
 *     before the first paint) applies the closed mask.
 *   - .is-revealed (added by the per-element observer — instantly under
 *     reduced motion, and at init for sections already fully on screen, see
 *     C4-4 below) sweeps the mask open over 400ms.
 *   - data-reveal-delay: 0 (default) / 1 / 2 / 3 → 0 / 90 / 180 / 270ms.
 *   - one-shot per element: WeakSet + class check make re-init safe; fresh
 *     page renders produce fresh elements, so every route entry reveals.
 *
 * OBSERVER: one IntersectionObserver per element. The threshold must be
 * per-element (C4-7): a fixed 0.15 is unreachable for sections taller than
 * ~6.67 viewports (the visible slice can never make 15% of the section), so
 * the "meaningful slice" is min(15% of the section, half a viewport). Each
 * observer is one-shot and disconnects itself on reveal — nothing
 * accumulates across route renders. */
import { motionOkay } from './motion.js';
const seen = new WeakSet();
/** The reveal threshold for one element: min(0.15, viewportH / height * 0.5).
 *  An unmeasurable box/viewport falls back to the plain 0.15; a computed 0
 *  clamps up to 0.01 so it stays strictly > 0. */
function thresholdFor(el) {
    const vh = window.innerHeight || document.documentElement.clientHeight || 0;
    const h = el.getBoundingClientRect().height;
    if (vh <= 0 || h <= 0)
        return 0.15;
    const t = Math.min(0.15, (vh / h) * 0.5);
    return t > 0 ? t : 0.01;
}
/** Observe one element with ITS threshold; reveal + self-disconnect on the
 *  first intersecting callback. Also disconnects when the element was
 *  discarded by a route change (an observer with no live target collects
 *  with it). */
function observeEl(el) {
    const io = new IntersectionObserver((entries, obs) => {
        for (const entry of entries) {
            if (!entry.target.isConnected) {
                obs.disconnect();
                continue;
            }
            if (entry.isIntersecting) {
                entry.target.classList.add('is-revealed');
                obs.disconnect();
            }
        }
    }, { threshold: thresholdFor(el) });
    io.observe(el);
}
/** True when the element's whole box is inside the viewport right now. */
function fullyVisible(el) {
    const r = el.getBoundingClientRect();
    const vh = window.innerHeight || document.documentElement.clientHeight || 0;
    return r.height > 0 && r.top >= 0 && r.bottom <= vh;
}
export function initReveals(root) {
    const els = root.querySelectorAll('[data-reveal]');
    if (!motionOkay()) {
        // reduced motion: everything jumps to the final state; no observer, no sweep
        for (const el of els) {
            el.classList.add('is-revealed');
            seen.add(el);
        }
        return;
    }
    for (const el of els) {
        if (seen.has(el) || el.classList.contains('is-revealed'))
            continue;
        seen.add(el);
        // C4-4: already FULLY on screen at init (e.g. an instant-scroll skip
        // landed past this section) — reveal at once, no observer round-trip and
        // no masked first paint. Partially visible sections still sweep: the
        // observer fires on the first frame with the threshold satisfied.
        if (fullyVisible(el)) {
            el.classList.add('is-revealed');
            continue;
        }
        el.classList.add('reveal-hidden'); // mask from first paint — no content flash
        observeEl(el);
    }
}
