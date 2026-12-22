/** Shared motion helpers. Every interaction module imports from here —
 *  do not duplicate raf/lerp/spring logic (CONVENTIONS.md). */

/** True when animation is allowed (prefers-reduced-motion honored). */
export function motionOkay(): boolean {
  return !window.matchMedia('(prefers-reduced-motion: reduce)').matches;
}

/** requestAnimationFrame tween. Returns a cancel function. */
export function tween(opts: {
  from: number;
  to: number;
  durationMs: number;
  ease?: (t: number) => number;
  onUpdate: (v: number) => void;
  onDone?: () => void;
}): () => void {
  const { from, to, durationMs, onUpdate, onDone } = opts;
  const ease = opts.ease ?? ((t: number) => t);
  if (!motionOkay() || durationMs <= 0) {
    onUpdate(to);
    onDone?.();
    return () => undefined;
  }
  let raf = 0;
  const start = performance.now();
  const step = (now: number) => {
    const t = Math.min(1, (now - start) / durationMs);
    onUpdate(from + (to - from) * ease(t));
    if (t < 1) {
      raf = requestAnimationFrame(step);
    } else {
      onDone?.();
    }
  };
  raf = requestAnimationFrame(step);
  return () => cancelAnimationFrame(raf);
}

/** Critically-damped-ish spring used by magnetic + rubber-band. */
export function spring(t: number): number {
  return 1 - Math.pow(2, -10 * t); // expo-out approximation
}

/** Clamp helper. */
export function clamp(v: number, min: number, max: number): number {
  return Math.min(max, Math.max(min, v));
}
