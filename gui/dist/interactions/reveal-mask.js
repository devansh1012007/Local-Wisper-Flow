/** reveal-mask — sections reveal on entry through a mask sweep
 *  (micro-interaction 8). Mask ONLY: no opacity fade, no translateY
 *  (CONVENTIONS.md #8) — the element's layout never moves.
 *
 * MARKUP CONTRACT (pages): <section data-reveal data-reveal-delay="0..3"> …
 *   - .reveal-hidden (added here, synchronously with render, so the mask is on
 *     before the first paint) applies the closed mask.
 *   - .is-revealed (added by the observer, or instantly under reduced motion)
 *     sweeps the mask open over 400ms.
 *   - data-reveal-delay: 0 (default) / 1 / 2 / 3 → 0 / 90 / 180 / 270ms.
 *   - one-shot per element: WeakSet + class check make re-init safe; fresh
 *     page renders produce fresh elements, so every route entry reveals.
 */
import { motionOkay } from './motion.js';
const seen = new WeakSet();
let io = null;
function observer() {
    if (io)
        return io;
    // threshold 0.15: reveal once a meaningful slice is on screen; one-shot.
    io = new IntersectionObserver((entries) => {
        for (const entry of entries) {
            // route changes discard sections — drop detached targets so the
            // shared observer never accumulates them
            if (!entry.target.isConnected) {
                io?.unobserve(entry.target);
                continue;
            }
            if (entry.isIntersecting) {
                entry.target.classList.add('is-revealed');
                io?.unobserve(entry.target);
            }
        }
    }, { threshold: 0.15 });
    return io;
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
        el.classList.add('reveal-hidden'); // mask from first paint — no content flash
        observer().observe(el);
    }
}
