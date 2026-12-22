/** skeleton — loading placeholders + crossfade handoff (micro-interaction 3).
 *
 * MARKUP CONTRACT (integrator / components / pages):
 *   <div data-skeleton data-skeleton-template="rows|table|cards|detail"> … </div>
 *   - data-skeleton marks a loading region; data-skeleton-template picks the
 *     geometry (default "rows"):
 *       rows   — 6 shimmer lines, the last one 60% wide
 *       table  — head bar + 5 row bars
 *       cards  — 3 card blocks in a 3-column grid
 *       detail — hero block + 4 lines (last one 60%)
 *   - a page may hand-write static blocks inside (class "skeleton" + variant
 *     .skeleton--line / --block / --row / --head / --short); initSkeletons
 *     then leaves them alone (CSS shimmers them as-is).
 *   - EMPTY [data-skeleton] containers get template blocks injected
 *     (shimmer only — no load state machine; that is skeletonHandoff's job).
 *   - .skeleton-layer (handoff overlay) and .skeleton-stack (declarative
 *     wrapper) are generated here — never hand-write them.
 *   - NEVER fake content: geometry placeholders only (CONVENTIONS.md #3).
 */
import { tween } from './motion.js';
import { initMagnetic } from './magnetic.js';
/** Containers already managed (handoff started or init-scanned). */
const started = new WeakSet();
/** Retry source: the load fn stays reachable from its container. */
const loads = new WeakMap();
/** In-flight handoff cancel handle, keyed by container. */
const active = new WeakMap();
const TEMPLATES = new Set(['rows', 'table', 'cards', 'detail']);
/** Close enough to --ease-out for JS-driven frames (motion.ts has no bezier). */
function easeOutCubic(t) {
    return 1 - Math.pow(1 - t, 3);
}
function templateKind(container) {
    const t = container.getAttribute('data-skeleton-template');
    return t !== null && TEMPLATES.has(t) ? t : 'rows';
}
function makeBlock(variants) {
    const el = document.createElement('div');
    el.className = ['skeleton', ...variants].join(' ');
    return el;
}
function buildBlocks(kind) {
    const blocks = [];
    if (kind === 'table') {
        blocks.push(makeBlock(['skeleton--row', 'skeleton--head']));
        for (let i = 0; i < 5; i++)
            blocks.push(makeBlock(['skeleton--row']));
    }
    else if (kind === 'cards') {
        for (let i = 0; i < 3; i++)
            blocks.push(makeBlock(['skeleton--block']));
    }
    else if (kind === 'detail') {
        blocks.push(makeBlock(['skeleton--block']));
        for (let i = 0; i < 4; i++) {
            blocks.push(makeBlock(i === 3 ? ['skeleton--line', 'skeleton--short'] : ['skeleton--line']));
        }
    }
    else {
        // 'rows' (default): 6 lines, the last one 60% wide
        for (let i = 0; i < 6; i++) {
            blocks.push(makeBlock(i === 5 ? ['skeleton--line', 'skeleton--short'] : ['skeleton--line']));
        }
    }
    return blocks;
}
/** Direct children this module owns (stale artifacts of a previous run). */
function isStale(child) {
    if (!(child instanceof HTMLElement))
        return false;
    return (child.classList.contains('skeleton-layer') ||
        child.classList.contains('skeleton-stack') ||
        child.classList.contains('skeleton-error') ||
        child.classList.contains('skeleton'));
}
export function skeletonHandoff(container, load) {
    // INVARIANT: a fresh call fully replaces any in-flight handoff on this container.
    const cancelPrev = active.get(container);
    if (cancelPrev)
        cancelPrev();
    started.add(container);
    loads.set(container, load); // Retry re-runs the SAME load fn
    if (!container.hasAttribute('data-skeleton'))
        container.setAttribute('data-skeleton', '');
    for (const child of Array.from(container.children)) {
        if (isStale(child))
            child.remove();
    }
    const kind = templateKind(container);
    const layer = document.createElement('div');
    layer.className =
        'skeleton-layer skeleton-stack' + (kind === 'cards' ? ' skeleton-stack--cards' : '');
    layer.setAttribute('aria-hidden', 'true');
    layer.append(...buildBlocks(kind));
    container.append(layer);
    container.classList.add('is-loading');
    container.setAttribute('aria-busy', 'true');
    // DECISION: the layer is an absolute overlay (it must never add height of its
    // own), so a minHeight lock — measured from the skeleton geometry — carries
    // the container height through load AND fade. Content that ends up shorter
    // cannot collapse the box mid-handoff; the lock is cleared after the fade.
    const h0 = Math.ceil(layer.getBoundingClientRect().height);
    container.style.minHeight = `${h0}px`;
    const prevPosition = container.style.position;
    if (getComputedStyle(container).position === 'static') {
        container.style.position = 'relative'; // anchor the overlay to the container
    }
    let contentNodes = [];
    let cancelTween;
    let cancelled = false;
    const teardown = () => {
        layer.remove();
        container.classList.remove('is-loading');
        container.style.minHeight = '';
        container.style.position = prevPosition;
        container.removeAttribute('aria-busy');
    };
    const cancel = () => {
        if (cancelled)
            return;
        cancelled = true;
        if (cancelTween)
            cancelTween();
        for (const node of contentNodes)
            node.style.opacity = '';
        teardown();
        active.delete(container);
    };
    active.set(container, cancel);
    const onOk = () => {
        if (cancelled)
            return;
        contentNodes = Array.from(container.children).filter((n) => n instanceof HTMLElement && n !== layer);
        // Hide content BEFORE dropping .is-loading — same task, so no first-paint pop.
        for (const node of contentNodes)
            node.style.opacity = '0';
        container.classList.remove('is-loading');
        // Crossfade at identical geometry: overlay 1→0, content 0→1 (240ms,
        // ease-out). Reduced motion: tween jumps straight to the end state
        // (motion.ts honors prefers-reduced-motion internally).
        cancelTween = tween({
            from: 0,
            to: 1,
            durationMs: 240,
            ease: easeOutCubic,
            onUpdate: (v) => {
                layer.style.opacity = String(1 - v);
                for (const node of contentNodes)
                    node.style.opacity = String(v);
            },
            onDone: () => {
                if (cancelled)
                    return;
                layer.remove();
                container.style.minHeight = '';
                container.style.position = prevPosition;
                for (const node of contentNodes)
                    node.style.opacity = '';
                container.removeAttribute('aria-busy');
                active.delete(container);
            },
        });
    };
    const onErr = () => {
        if (cancelled)
            return;
        teardown();
        active.delete(container);
        // Inline retry block replaces the skeleton (WeakMap keeps the load fn).
        const box = document.createElement('div');
        box.className = 'skeleton-error';
        box.setAttribute('role', 'alert');
        const msg = document.createElement('span');
        msg.className = 'skeleton-error__msg';
        msg.textContent = 'Could not load';
        const retry = document.createElement('button');
        retry.type = 'button';
        retry.className = 'skeleton-error__retry';
        retry.setAttribute('data-magnetic', '');
        retry.textContent = 'Retry';
        retry.addEventListener('click', () => {
            const fn = loads.get(container);
            if (fn)
                skeletonHandoff(container, fn);
        });
        box.append(msg, retry);
        container.prepend(box);
        // C4-5: the retry button carries data-magnetic, but initAll never re-runs
        // on this error path — attach the magnet directly (module-internal import).
        initMagnetic(box);
    };
    try {
        Promise.resolve(load()).then(onOk, onErr);
    }
    catch {
        onErr(); // load() threw synchronously
    }
}
export function initSkeletons(root) {
    for (const el of root.querySelectorAll('[data-skeleton]')) {
        if (!(el instanceof HTMLElement) || started.has(el))
            continue;
        started.add(el);
        // Shimmer only — never a load state machine here. Empty declarative
        // containers get template blocks; pages that shipped their own static
        // .skeleton markup keep it untouched (CSS does the shimmering).
        if (el.children.length === 0) {
            const kind = templateKind(el);
            const stack = document.createElement('div');
            stack.className = 'skeleton-stack' + (kind === 'cards' ? ' skeleton-stack--cards' : '');
            stack.setAttribute('aria-hidden', 'true');
            stack.append(...buildBlocks(kind));
            el.append(stack);
        }
    }
}
