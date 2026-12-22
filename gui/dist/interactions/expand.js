/** expand.ts — interaction 5: expand THE SAME ELEMENT (CONVENTIONS.md).
 * A [data-expand] row grows in place — no navigation, no new window,
 * the row keeps its identity. Height runs as a measured pixel tween
 * (0 → scrollHeight → auto); the fade + chevron rotate run in CSS over the
 * same 240ms curve so all channels stay in lockstep. Only one row per
 * [data-expand-group] stays open.
 *
 * ESCAPE COLLAPSES (W5-R6-F1, the stage-focus/table-expand contract):
 * Escape collapses the expanded row that owns focus — the header surface
 * (the ledger row itself or its .tbl__disclose button) or the row whose
 * .row__detail contains focus (focus moves INTO the detail on expand) —
 * and returns focus to the toggle so keyboard users are never stranded.
 * An open dialog (stage-focus.ts) or open menu (origin-menu.ts) owns
 * Escape first; the collapse handler defers to their markers.
 *
 * TWO DISCLOSURE SURFACES drive the same animation + lifecycle:
 *  1. Ledger rows (components/controls.ts): no button inside — the row
 *     itself IS the button (role=button + tabindex + aria-expanded on the
 *     row; Enter/Space are handled here). Legacy/hand-written markup with
 *     aria-expanded on the [data-expand] element follows this surface too.
 *  2. Table rows (components/table.ts contract): the last cell renders a
 *     REAL disclosure button `.tbl__disclose[aria-controls=<detailId>]`. The
 *     tr KEEPS role=row — the BUTTON carries aria-expanded, its native
 *     Enter/Space click toggles it, and clicks on row cells OUTSIDE the
 *     button and outside other interactive elements toggle too (the same
 *     ownsEvent guard as surface 1). */
import { tween } from './motion.js';
const bound = new WeakSet(); // init idempotence (re-run per render)
const rows = new WeakMap();
/** Locate this row's detail container. Two supported shapes:
 *  1. Ledger rows (components/controls.ts): the detail is a DIRECT child of
 *     the [data-expand] element — `:scope >` keeps a nested expandable row's
 *     detail bound to its own row, never captured by the outer row.
 *  2. Table rows (components/table.ts contract): the detail lives in the
 *     FOLLOWING sibling `tr.row-detail > td > .row__detail`. The row keeps
 *     role=row; its .tbl__disclose button owns the toggle — only the detail
 *     container is relocated so the table can span it across columns. */
function findDetail(row) {
    const own = row.querySelector(':scope > .row__detail');
    if (own instanceof HTMLElement)
        return own;
    const sib = row.nextElementSibling;
    if (sib instanceof HTMLElement && sib.classList.contains('row-detail')) {
        const inner = sib.querySelector(':scope > td > .row__detail');
        if (inner instanceof HTMLElement)
            return inner;
    }
    return null;
}
/** Must mirror --dur-3 and the .row__chevron transform transition — the
 * single chevron owner is components.css (W5-R5-F3); expand.css owns the
 * detail fade only. */
const DURATION_MS = 240;
/* --ease-out is cubic-bezier(0.22, 1, 0.36, 1). The height runs in JS while
 * the chevron/fade run in CSS — this exact bezier twin keeps every channel
 * on the same curve. Both control points are inside [0,1], so x(u) is
 * monotonic and binary subdivision solves it exactly (12 steps ≈ 1/4096,
 * sub-pixel at row heights). */
function bezier(u, c1, c2) {
    const v = 1 - u;
    return 3 * v * v * u * c1 + 3 * v * u * u * c2 + u * u * u;
}
function easeOut(t) {
    if (t <= 0)
        return 0;
    if (t >= 1)
        return 1;
    let lo = 0;
    let hi = 1;
    for (let i = 0; i < 12; i++) {
        const mid = (lo + hi) / 2;
        if (bezier(mid, 0.22, 0.36) < t)
            lo = mid;
        else
            hi = mid;
    }
    return bezier((lo + hi) / 2, 1, 1);
}
export function initExpandable(root = document) {
    const opened = [];
    root.querySelectorAll('[data-expand]').forEach((node) => {
        if (!(node instanceof HTMLElement))
            return;
        const row = node;
        if (bound.has(row))
            return; // already bound on a previous pass
        // Shape 1 (direct child) or shape 2 (sibling table row) — see findDetail.
        const detail = findDetail(row);
        if (detail === null)
            return; // no detail → not expandable
        bound.add(row);
        // The disclosure surface (A2): a real .tbl__disclose button in this row's
        // OWN cells (table shape) — never one that lives inside the detail: a
        // nested expandable table inside a ledger row's detail owns its own
        // buttons. No button → the row-as-button pattern (ledger shape).
        const discloseEl = row.querySelector('.tbl__disclose');
        const disclose = discloseEl instanceof HTMLButtonElement && !detail.contains(discloseEl)
            ? discloseEl
            : null;
        const carrier = disclose ?? row; // where aria-expanded is managed
        if (disclose === null) {
            // Ledger shape: the row IS the button (disclosure pattern). The
            // builder normally sets these; we enforce them when missing.
            if (!row.hasAttribute('role'))
                row.setAttribute('role', 'button');
            if (!row.hasAttribute('tabindex'))
                row.setAttribute('tabindex', '0');
        }
        detail.tabIndex = -1; // programmatic target for the expand focus move
        const info = {
            row,
            carrier,
            disclose,
            detail,
            group: row.getAttribute('data-expand-group'),
            cancel: () => undefined,
        };
        rows.set(row, info);
        // Initial-open (builder signal) applies instantly: a page load is a
        // state, not a motion.
        const startsOpen = carrier.getAttribute('aria-expanded') === 'true' || row.hasAttribute('data-expand-open');
        if (startsOpen) {
            row.classList.add('is-expanded');
            carrier.setAttribute('aria-expanded', 'true');
            opened.push(info);
        }
        else {
            carrier.setAttribute('aria-expanded', 'false'); // managed attribute
        }
        // INVARIANT: every listener lives on the row, its disclose button or
        // its own detail — nothing global.
        if (disclose !== null) {
            // Table shape: the REAL button's click (pointer, or its native
            // Enter/Space) toggles. Enter/Space are deliberately NOT handled here
            // — a native button already dispatches that click, and double-handling
            // would toggle twice. Escape (below) is different: a button has no
            // native Escape behavior, so the row-level handler owns it.
            disclose.addEventListener('click', () => activate(info));
        }
        row.addEventListener('click', (e) => {
            const target = e.target instanceof Element ? e.target : null;
            if (target === null || !ownsEvent(info, target))
                return;
            activate(info);
        });
        row.addEventListener('keydown', (e) => {
            // role=button contract (ledger shape): Enter/Space activate; Space
            // must not scroll. On the table shape the tr is not focusable, and a
            // keydown that originates on the disclose button is already excluded
            // by ownsEvent — its native Enter/Space must run undisturbed.
            if (e.key !== 'Enter' && e.key !== ' ')
                return;
            const target = e.target instanceof Element ? e.target : null;
            if (target === null || !ownsEvent(info, target))
                return;
            e.preventDefault();
            activate(info);
        });
        // ESCAPE (W5-R6-F1): collapse the expanded row that owns focus. One
        // listener function on two hosts — the row (focus on the ledger row
        // itself or on the table .tbl__disclose button) and the detail (focus
        // was moved into it on expand; in the table shape the detail lives in
        // the sibling tr.row-detail and never bubbles through the row). The
        // detail host fires first for its own subtree, and stopPropagation()
        // keeps a nested expandable row's Escape from ALSO collapsing its
        // outer row — Escape always unwinds the innermost open row first.
        const escapeCollapse = (e) => {
            if (e.key !== 'Escape')
                return;
            // An open dialog (stage-focus) or open menu (origin-menu) owns
            // Escape: their handlers run first (focus trap / document capture)
            // and must win — never collapse a row underneath them.
            if (e.defaultPrevented || escapeOwnedByOverlay())
                return;
            if (carrier.getAttribute('aria-expanded') !== 'true')
                return;
            e.preventDefault();
            e.stopPropagation();
            // returnFocus → focus lands on the disclose button (table) or the
            // row (ledger); the tween itself is reduced-motion safe (motion.ts
            // jumps straight to the end state when motion is off).
            collapseRow(info, true, true);
        };
        row.addEventListener('keydown', escapeCollapse);
        detail.addEventListener('keydown', escapeCollapse);
    });
    // Enforce "one open row per group" even if the markup shipped several.
    const kept = new Set();
    for (const info of opened) {
        if (info.group === null || kept.has(info.group))
            collapseRow(info, false, false);
        else
            kept.add(info.group);
    }
}
/** True while a staged dialog or an origin menu is open — their own
 * Escape handlers own the key (stage-focus traps focus inside the dialog
 * panel and closes on a document-level twin; origin-menu closes on a
 * document-capture listener and keeps .is-open through its closing
 * animation). Markers are the open-state flags those modules own: the
 * dialog host ([data-dialog]) gets .is-open while open (stage-focus.ts),
 * the open/closing menu panel keeps .menu.is-open (origin-menu.ts). A
 * merely-mounted host (role=dialog may linger after close) is NOT open. */
function escapeOwnedByOverlay() {
    return document.querySelector('[data-dialog].is-open, .menu.is-open') !== null;
}
/** True when an event at `target` is THIS row's toggle to handle: not
 * inside the detail (its content owns its clicks), not on an interactive
 * header child (the .tbl__disclose button included — it has its own
 * listener), and not owned by a nested expandable row — a nested row
 * inside this row's detail must never toggle its outer row. The same
 * contract guards click and keyboard activation. */
function ownsEvent(info, target) {
    if (info.detail.contains(target))
        return false;
    // The nearest [data-expand] ancestor of the target must be this row.
    if (target.closest('[data-expand]') !== info.row)
        return false;
    // Interactive header children (e.g. a delete icon-button inside the row
    // header) own their events; the row toggle must not swallow them.
    const interactive = target.closest('button, a, input, select, textarea, label, [contenteditable], [data-expand-ignore]');
    return !(interactive !== null && interactive !== info.row && info.row.contains(interactive));
}
function activate(info) {
    if (info.carrier.getAttribute('aria-expanded') === 'true') {
        collapseRow(info, true, true); // user-collapsed → focus returns to the toggle
    }
    else {
        collapseGroupSiblings(info);
        expandRow(info);
    }
}
/** Same [data-expand-group] value → accordion: expanding one collapses the
 * siblings. Both animations run in parallel (240ms each). */
function collapseGroupSiblings(info) {
    if (info.group === null)
        return; // no group → independent row
    document.querySelectorAll('[data-expand]').forEach((node) => {
        if (!(node instanceof HTMLElement) || node === info.row)
            return;
        if (node.getAttribute('data-expand-group') !== info.group)
            return;
        const sibling = rows.get(node);
        if (sibling !== undefined) {
            // aria flips at toggle START, so a sibling mid-collapse (already
            // 'false') is left alone; a sibling mid-expand ('true') reverses
            // smoothly.
            if (sibling.carrier.getAttribute('aria-expanded') !== 'true')
                return;
            // No focus return here: the row being EXPANDED owns the focus move.
            collapseRow(sibling, false, true);
            return;
        }
        // Not bound here (init not run / no detail): flip the DOM truth — the
        // carrier is the row (ledger) or its .tbl__disclose button (table).
        const carrier = carrierOf(node);
        if (carrier.getAttribute('aria-expanded') !== 'true')
            return;
        node.classList.remove('is-expanded');
        carrier.setAttribute('aria-expanded', 'false');
    });
}
/** aria-expanded carrier of an UNBOUND [data-expand] node (bound rows read
 * it off their ExpandRow instead). */
function carrierOf(node) {
    const btn = node.querySelector('.tbl__disclose');
    return btn instanceof HTMLElement ? btn : node;
}
function expandRow(info) {
    info.cancel(); // reverse any in-flight collapse from its current height
    const { row, detail, carrier } = info;
    // Freeze the current height BEFORE the class flip — after the flip the
    // class says height:auto and offsetHeight would measure the open height.
    const from = detail.offsetHeight;
    detail.style.height = `${from}px`;
    row.classList.add('is-expanded');
    carrier.setAttribute('aria-expanded', 'true');
    const to = detail.scrollHeight; // full content height under overflow:hidden
    info.cancel = tween({
        from,
        to,
        durationMs: DURATION_MS,
        ease: easeOut,
        onUpdate: (v) => {
            detail.style.height = `${Math.round(v)}px`;
        },
        onDone: () => {
            // Back to the class's height:auto so later content changes resize it.
            detail.style.height = '';
        },
    });
    // INVARIANT: the expanded detail is keyboard reachable — focus moves in.
    // C4-3: focus() on an [inert] subtree is a silent no-op (accordion swaps
    // dropped focus to <body>), and watchExpandState's MutationObserver
    // removes [inert] only in a later microtask. We own the expand lifecycle:
    // clear it synchronously BEFORE the focus move; the observer's later
    // removeAttribute is then a harmless no-op.
    clearDetailInert(detail);
    detail.focus();
}
/** Synchronously drop [inert] from the detail surface: the .row__detail box
 * itself (ledger shape) and its wrapping tr.row-detail (table shape —
 * watchExpandState targets the WRAPPING tr there). */
function clearDetailInert(detail) {
    detail.removeAttribute('inert');
    const wrap = detail.closest('tr.row-detail');
    if (wrap !== null)
        wrap.removeAttribute('inert');
}
function collapseRow(info, returnFocus, animate) {
    info.cancel();
    const { row, detail, carrier } = info;
    if (!animate) {
        row.classList.remove('is-expanded');
        carrier.setAttribute('aria-expanded', 'false');
        detail.style.height = '';
        if (returnFocus)
            carrier.focus();
        return;
    }
    // Freeze the current (auto or mid-animation) height before removing the
    // class, or the box would snap to 0 before the tween's first frame.
    const from = detail.offsetHeight;
    detail.style.height = `${from}px`;
    row.classList.remove('is-expanded');
    carrier.setAttribute('aria-expanded', 'false');
    info.cancel = tween({
        from,
        to: 0,
        durationMs: DURATION_MS,
        ease: easeOut,
        onUpdate: (v) => {
            detail.style.height = `${Math.round(v)}px`;
        },
        onDone: () => {
            detail.style.height = ''; // the base rule's height:0 takes over
        },
    });
    // Focus returns to the toggle surface: the row (ledger) or the disclose
    // button (table — the tr has no tabindex, row.focus() would no-op).
    if (returnFocus)
        carrier.focus();
}
