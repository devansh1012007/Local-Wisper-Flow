/** Shared motion helpers. Every interaction module imports from here —
 *  do not duplicate raf/lerp/spring logic (CONVENTIONS.md). */
/** True when animation is allowed (prefers-reduced-motion honored). */
export function motionOkay() {
    return !window.matchMedia('(prefers-reduced-motion: reduce)').matches;
}
/** requestAnimationFrame tween. Returns a cancel function. */
export function tween(opts) {
    const { from, to, durationMs, onUpdate, onDone } = opts;
    const ease = opts.ease ?? ((t) => t);
    if (!motionOkay() || durationMs <= 0) {
        onUpdate(to);
        onDone?.();
        return () => undefined;
    }
    let raf = 0;
    const start = performance.now();
    const step = (now) => {
        const t = Math.min(1, (now - start) / durationMs);
        onUpdate(from + (to - from) * ease(t));
        if (t < 1) {
            raf = requestAnimationFrame(step);
        }
        else {
            onDone?.();
        }
    };
    raf = requestAnimationFrame(step);
    return () => cancelAnimationFrame(raf);
}
/** Critically-damped-ish spring used by magnetic + rubber-band. */
export function spring(t) {
    return 1 - Math.pow(2, -10 * t); // expo-out approximation
}
/** Clamp helper. */
export function clamp(v, min, max) {
    return Math.min(max, Math.max(min, v));
}
