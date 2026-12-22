/** rubber-band.ts — micro-interaction #7 (CONVENTIONS.md): [data-rubber]
 *  scrollables resist past the top/bottom edge. Pointer drags stretch 0.35x
 *  of the drag overflow (max 64px) and spring back via a motion.ts tween;
 *  wheel overscroll applies a damped (0.4x) stretch with a faster 120ms
 *  snap-back. Native scrolling ALWAYS wins: listeners are passive, we never
 *  preventDefault, and we never stretch while the content can still scroll
 *  in the drag/wheel direction. */

import { motionOkay, tween, spring, clamp } from './motion.js';

const SELECTOR = '[data-rubber]';
const STRETCH_CLASS = 'is-stretching'; // tracking the input 1:1 (transition: none)
const RELEASE_CLASS = 'is-releasing'; // wheel snap-back (CSS transition, 120ms)
const DRAG_RATIO = 0.35; // stretch = 0.35 * drag overflow
const MAX_STRETCH = 64; // px clamp
const WHEEL_DAMPING = 0.4; // stretch = 0.4 * accumulated wheel delta
const WHEEL_IDLE_MS = 120; // snap back 120ms after the last wheel tick
const WHEEL_SETTLE_MS = 200; // var(--dur-1) = 120ms transition + margin
const DRAG_RELEASE_MS = 240; // spring snap-back via motion.ts tween (spec)
const EDGE_EPS = 0.5; // sub-pixel tolerance for "at the edge"

interface RubberState {
  readonly canScrollY: boolean; // set at attach: overflow-y auto/scroll
  press: { id: number; startY: number } | null;
  stretch: number; // current applied translateY (signed px)
  wheelAccum: number; // accumulated wheel delta at the edge (signed)
  wheelTimer: number;
  settleTimer: number;
  cancelTween: (() => void) | null;
  onMove: ((e: PointerEvent) => void) | null;
  onEnd: ((e: PointerEvent) => void) | null;
}

/* Per-element gesture state keyed by a WeakMap: state dies with the element.
 * Per-element listeners (pointerdown/wheel) live on the element itself — no
 * teardown API needed, no leaks. Window listeners exist only mid-gesture. */
const attached = new WeakSet<Element>();
const states = new WeakMap<HTMLElement, RubberState>();

export function initRubberBands(root: ParentNode): void {
  const found: HTMLElement[] = [];
  if (root instanceof Element && root.matches(SELECTOR)) {
    found.push(root as HTMLElement); // the page root itself is often the scroller
  }
  root.querySelectorAll(SELECTOR).forEach((el) => found.push(el as HTMLElement));
  for (const el of found) {
    if (attached.has(el)) continue; // INVARIANT: no double-attach on re-render
    attached.add(el);
    states.set(el, {
      canScrollY: isScrollContainer(el),
      press: null,
      stretch: 0,
      wheelAccum: 0,
      wheelTimer: 0,
      settleTimer: 0,
      cancelTween: null,
      onMove: null,
      onEnd: null,
    });
    // passive: never preventDefault — native scrolling must always win
    el.addEventListener('pointerdown', onPointerDown);
    el.addEventListener('wheel', onWheel, { passive: true });
  }
}

function onPointerDown(e: PointerEvent): void {
  const el = e.currentTarget;
  if (!(el instanceof HTMLElement)) return;
  if (e.button !== 0) return;
  // Touch pans belong to native scrolling (the browser claims the gesture and
  // fires pointercancel); mouse/pen drags have no native scroll — safe to band.
  if (e.pointerType === 'touch') return;
  if (!motionOkay()) return; // reduced motion: no stretch at all
  const target = e.target;
  if (!(target instanceof Element)) return;
  // a nested [data-rubber] owns its own edge — never double-stretch
  if (target.closest(SELECTOR) !== el) return;
  // drag-select guardrail: form fields, editable regions, draggables
  if (target.closest('input, textarea, select, [contenteditable], [draggable]')) return;
  const st = states.get(el);
  if (!st || st.press) return; // one pointer at a time per element
  if (!st.canScrollY) return; // non-scrollers would fight ancestor scrolling
  // a release may still be in flight — cancel it and adopt the visual position
  if (st.cancelTween) {
    st.cancelTween();
    st.cancelTween = null;
    st.stretch = readTranslateY(el);
  }
  st.press = { id: e.pointerId, startY: e.clientY };
  const onMove = (ev: PointerEvent): void => onDragMove(el, ev);
  const onEnd = (): void => endDrag(el);
  st.onMove = onMove;
  st.onEnd = onEnd;
  window.addEventListener('pointermove', onMove);
  window.addEventListener('pointerup', onEnd);
  window.addEventListener('pointercancel', onEnd);
}

function onDragMove(el: HTMLElement, e: PointerEvent): void {
  const st = states.get(el);
  if (!st || !st.press || st.press.id !== e.pointerId) return;
  if (!el.isConnected) {
    endDrag(el); // unmounted mid-drag: stop tracking
    return;
  }
  // drag-select abort: a live text selection means the user is selecting text,
  // not panning (covers plain-text drags the target guard cannot see).
  const sel = document.getSelection();
  if (sel && !sel.isCollapsed) {
    endDrag(el);
    return;
  }
  const dy = e.clientY - st.press.startY;
  // INVARIANT: only the overscroll direction stretches; the scrollable
  // direction is left to native scrolling (mouse drags never scroll anyway).
  const atTop = el.scrollTop <= EDGE_EPS;
  const atBottom = el.scrollTop + el.clientHeight >= el.scrollHeight - EDGE_EPS;
  let s = 0;
  if (dy > 0 && atTop) s = dy * DRAG_RATIO; // pull down reveals the gap above
  else if (dy < 0 && atBottom) s = dy * DRAG_RATIO; // pull up reveals the gap below
  s = clamp(s, -MAX_STRETCH, MAX_STRETCH);
  if (s !== st.stretch) applyStretch(el, st, s);
}

function endDrag(el: HTMLElement): void {
  const st = states.get(el);
  if (!st) return;
  // WeakMap-keyed teardown of the mid-gesture window listeners
  const onMove = st.onMove;
  const onEnd = st.onEnd;
  if (onMove) window.removeEventListener('pointermove', onMove);
  if (onEnd) {
    window.removeEventListener('pointerup', onEnd);
    window.removeEventListener('pointercancel', onEnd);
  }
  st.press = null;
  st.onMove = null;
  st.onEnd = null;
  if (st.stretch !== 0) releaseWithTween(el, st);
}

/** Apply a stretch (0 = rest) while owning any in-flight release. */
function applyStretch(el: HTMLElement, st: RubberState, s: number): void {
  if (s === 0) {
    settle(el, st); // reversed back to the edge: rest immediately, still clean
    return;
  }
  if (st.cancelTween) {
    st.cancelTween();
    st.cancelTween = null;
  }
  if (el.classList.contains(RELEASE_CLASS)) {
    el.classList.remove(RELEASE_CLASS); // stop the CSS snap-back before writing
    window.clearTimeout(st.settleTimer);
    st.stretch = readTranslateY(el); // continue from the visual position
  }
  st.stretch = s;
  el.classList.add(STRETCH_CLASS); // transition: none — track the input 1:1
  el.style.willChange = 'transform';
  el.style.transform = `translateY(${s.toFixed(2)}px)`;
}

/** Drag release: spring back via motion.ts tween (~240ms, spring ease). */
function releaseWithTween(el: HTMLElement, st: RubberState): void {
  if (st.cancelTween) st.cancelTween();
  const from = st.stretch;
  if (from === 0) {
    settle(el, st);
    return;
  }
  el.classList.remove(STRETCH_CLASS);
  st.cancelTween = tween({
    from,
    to: 0,
    durationMs: DRAG_RELEASE_MS,
    ease: spring,
    onUpdate: (v: number): void => {
      el.style.transform = v === 0 ? '' : `translateY(${v.toFixed(2)}px)`;
    },
    onDone: (): void => settle(el, st),
  });
  // tween() itself jumps to the end state when !motionOkay() — a mid-drag
  // preference flip flattens this release for free.
}

/** Wheel release: faster snap-back via the CSS release class (120ms). */
function releaseWithCss(el: HTMLElement, st: RubberState): void {
  if (st.cancelTween) {
    st.cancelTween();
    st.cancelTween = null;
  }
  if (st.stretch === 0) {
    settle(el, st);
    return;
  }
  st.stretch = 0;
  el.classList.remove(STRETCH_CLASS);
  el.classList.add(RELEASE_CLASS); // transition: transform var(--dur-1) ...
  el.style.transform = 'translateY(0px)';
  // Timeout instead of transitionend: that event does not fire when the
  // element is hidden or unmounted mid-transition.
  window.clearTimeout(st.settleTimer);
  st.settleTimer = window.setTimeout(() => settle(el, st), WHEEL_SETTLE_MS);
}

/** Full rest: clear every stretch artifact (classes, inline styles, timers). */
function settle(el: HTMLElement, st: RubberState): void {
  window.clearTimeout(st.settleTimer);
  window.clearTimeout(st.wheelTimer);
  if (st.cancelTween) {
    st.cancelTween();
    st.cancelTween = null;
  }
  el.classList.remove(STRETCH_CLASS, RELEASE_CLASS);
  el.style.transform = '';
  el.style.willChange = '';
  st.stretch = 0;
  st.wheelAccum = 0;
}

function onWheel(e: WheelEvent): void {
  const el = e.currentTarget;
  if (!(el instanceof HTMLElement)) return;
  if (e.ctrlKey) return; // ctrl+wheel is a pinch-zoom gesture — leave it alone
  if (!motionOkay()) return; // reduced motion: no stretch at all
  const target = e.target;
  if (target instanceof Element && target.closest(SELECTOR) !== el) return; // innermost rubber owns it
  const st = states.get(el);
  if (!st) return;
  // GUARDRAIL: only real scroll containers rubber on wheel — a non-container
  // would stretch AND chain the scroll to an ancestor (double action).
  if (!st.canScrollY) return;
  // deltaMode normalization: Firefox line/page wheels report non-pixel units
  const unit = e.deltaMode === 1 ? 16 : e.deltaMode === 2 ? el.clientHeight : 1;
  const dy = e.deltaY * unit;
  const atTop = el.scrollTop <= EDGE_EPS;
  const atBottom = el.scrollTop + el.clientHeight >= el.scrollHeight - EDGE_EPS;
  const overscrolling = (dy > 0 && atBottom) || (dy < 0 && atTop);
  if (!overscrolling) {
    // back inside the scrollable range: hand the stretch back immediately
    if (st.wheelAccum !== 0 || el.classList.contains(STRETCH_CLASS)) {
      st.wheelAccum = 0;
      if (!st.press) releaseWithCss(el, st);
    }
    return;
  }
  window.clearTimeout(st.wheelTimer);
  st.wheelAccum = clamp(
    st.wheelAccum + dy,
    -MAX_STRETCH / WHEEL_DAMPING,
    MAX_STRETCH / WHEEL_DAMPING,
  );
  applyStretch(el, st, clamp(-st.wheelAccum * WHEEL_DAMPING, -MAX_STRETCH, MAX_STRETCH));
  st.wheelTimer = window.setTimeout(() => {
    st.wheelAccum = 0;
    if (!st.press) releaseWithCss(el, st); // a held press owns the transform
  }, WHEEL_IDLE_MS);
}

/** Visual translateY of an element whose release is still in flight. */
function readTranslateY(el: HTMLElement): number {
  const t = getComputedStyle(el).transform;
  if (!t || t === 'none') return 0;
  try {
    return new DOMMatrixReadOnly(t).m42;
  } catch {
    return 0;
  }
}

function isScrollContainer(el: HTMLElement): boolean {
  const oy = getComputedStyle(el).overflowY;
  return oy === 'auto' || oy === 'scroll';
}
