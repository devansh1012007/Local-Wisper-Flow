/** crossfade-icon.ts — interaction 6: crossfade icon with blur
 * (CONVENTIONS.md). An icon host keeps every state layer inline (one svg per
 * data-icon-state); a state change fades the outgoing layer out through
 * blur(2px) while the incoming layer fades in out of blur(2px), 60ms
 * staggered so the layers crossfade. Only opacity/filter change — never
 * layout, never the DOM. */

import { motionOkay } from './motion.js';

/** A swap's pending timers so a rapid next swap can cancel them. */
interface PendingSwap {
  join: number; // incoming layer joins, staggered late
  settle: number; // outgoing layer returns to its rest state
}

const pending = new WeakMap<HTMLElement, PendingSwap>();

interface IconLayer {
  svg: SVGSVGElement;
  state: string;
}

/** Must mirror crossfade-icon.css: --dur-2 (180ms) + the 60ms stagger. */
const JOIN_MS = 60;
const SETTLE_MS = 240; // 60 + 180

function layersOf(host: HTMLElement): IconLayer[] {
  const out: IconLayer[] = [];
  host.querySelectorAll('svg[data-icon-state]').forEach((svg) => {
    if (!(svg instanceof SVGSVGElement)) return;
    const state = svg.getAttribute('data-icon-state');
    if (state === null || state === '') return;
    out.push({ svg, state });
  });
  return out;
}

/** Lay every layer to its rest state for `state` — no animation, no timers. */
function applyInstant(host: HTMLElement, state: string): void {
  layersOf(host).forEach(({ svg, state: s }) => {
    svg.classList.remove('icon-out', 'icon-prep', 'icon-instant');
    svg.classList.toggle('icon-on', s === state);
    svg.classList.toggle('icon-off', s !== state);
  });
}

/** Cancel any in-flight swap and snap the host to its recorded state.
 * A rapid second swap must never fight the first one's timers. */
function settle(host: HTMLElement): void {
  const swap = pending.get(host);
  if (swap !== undefined) {
    window.clearTimeout(swap.join);
    window.clearTimeout(swap.settle);
    pending.delete(host);
  }
  const current = host.dataset.iconStateCurrent;
  if (current !== undefined) applyInstant(host, current);
}

export function setIconState(el: HTMLElement, state: string): void {
  if (!el.hasAttribute('data-icon-swap')) {
    // The CSS contract keys off the host attribute — enforce it so the
    // layers crossfade even when the builder forgot it.
    el.setAttribute('data-icon-swap', '');
  }
  if (el.dataset.iconStateCurrent === state) return; // already showing it
  const layers = layersOf(el);
  const incoming = layers.find((l) => l.state === state);
  if (incoming === undefined) return; // no such layer → no-op (spec)

  settle(el); // normalize any in-flight swap before starting this one
  const prev = el.dataset.iconStateCurrent;
  el.dataset.iconStateCurrent = state; // optimistic: repeat calls no-op

  const outgoing = prev === undefined ? undefined : layers.find((l) => l.state === prev);
  if (prev === undefined || outgoing === undefined || !motionOkay()) {
    // First paint, missing outgoing layer, or reduced motion: a state
    // change without motion — swap instantly.
    applyInstant(el, state);
    return;
  }

  // Outgoing: opacity 1→0 while blur(0)→blur(2px). One class; the CSS
  // transition on [data-icon-swap] svg runs it.
  outgoing.svg.classList.remove('icon-on');
  outgoing.svg.classList.add('icon-out');
  // Incoming: parked at blur(2px), still invisible, transition disabled —
  // its fade must START from blur(2px), not from the blur(0) rest state.
  incoming.svg.classList.remove('icon-off');
  incoming.svg.classList.add('icon-prep');

  const join = window.setTimeout(() => {
    // 60ms late: the outgoing layer is half-way out, so they crossfade.
    incoming.svg.classList.remove('icon-prep');
    incoming.svg.classList.add('icon-on');
  }, JOIN_MS);
  const settleTimer = window.setTimeout(() => {
    // No residue: the outgoing layer returns to blur(0) at opacity 0 —
    // instantly, so no invisible filter work lingers on the compositor.
    outgoing.svg.classList.remove('icon-out');
    outgoing.svg.classList.add('icon-off', 'icon-instant');
    void outgoing.svg.getBoundingClientRect(); // commit the no-transition state
    outgoing.svg.classList.remove('icon-instant'); // re-enable transitions
    pending.delete(el);
  }, SETTLE_MS);
  pending.set(el, { join, settle: settleTimer });
}

export function initCrossfadeIcons(root: ParentNode = document): void {
  root.querySelectorAll('[data-icon-swap]').forEach((node) => {
    if (!(node instanceof HTMLElement)) return;
    const host = node;

    // Fixed icon size as inline px (spec): 16/20/24 supported, 20 default.
    // Inline beats the CSS default and survives theme changes.
    const raw = Number.parseInt(host.getAttribute('data-icon-size') ?? '', 10);
    const size = Number.isFinite(raw) && raw > 0 ? raw : 20;
    host.style.width = `${size}px`;
    host.style.height = `${size}px`;

    // Initial state = the host's data-icon-state; fall back to the first
    // layer so a host without the attribute never paints stacked layers.
    const declared = host.getAttribute('data-icon-state');
    const fallback = layersOf(host)[0]?.state;
    const initial = declared !== null && declared !== '' ? declared : fallback;
    if (initial === undefined) return;
    if (host.dataset.iconStateCurrent === initial) return; // already reconciled
    settle(host);
    host.dataset.iconStateCurrent = initial;
    applyInstant(host, initial); // init applies instantly (no animation)
  });
}
