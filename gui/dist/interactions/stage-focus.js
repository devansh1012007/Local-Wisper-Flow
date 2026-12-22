/** stage-focus.ts — interaction 9: stage the focus (CONVENTIONS.md).
 * Opening a dialog dims + blurs the whole app frame while the dialog panel
 * keeps full contrast; focus is trapped inside the panel until dismissal and
 * returns to the caller afterwards. Dialogs layer ABOVE menus
 * (--z-dialog > --z-menu); menus are not touched here. */
let current = null;
const marked = new WeakSet(); // init idempotence for hosts
let delegated = false; // ONE document click listener, installed once
const FOCUSABLE = 'a[href], button:not([disabled]), input:not([disabled]), select:not([disabled]), ' +
    'textarea:not([disabled]), [tabindex]:not([tabindex="-1"])';
/** ONE delegated listener for [data-dialog-close] buttons. Flag-guarded so
 * initStageFocus and openDialog (dynamic hosts created before any init
 * pass) share a single registration. */
function ensureDelegated() {
    if (delegated)
        return;
    delegated = true;
    document.addEventListener('click', (e) => {
        if (current === null)
            return;
        const target = e.target;
        if (!(target instanceof Element))
            return;
        const closer = target.closest('[data-dialog-close]');
        // Only closers inside the OPEN dialog count — a stale host's buttons
        // must not close somebody else's dialog.
        if (closer !== null && current.host.contains(closer))
            closeDialog();
    });
}
export function initStageFocus(root = document) {
    root.querySelectorAll('[data-dialog]').forEach((node) => {
        if (node instanceof HTMLElement)
            marked.add(node); // idempotent marking
    });
    ensureDelegated();
    // Escape and the Tab wrap are owned by the open dialog's own listeners
    // (installed in openDialog, on the host plus a document-level twin) —
    // deliberately not delegated.
}
export function openDialog(el) {
    if (current !== null && current.host === el)
        return; // already open
    if (current !== null)
        closeCurrent(false); // one dialog at a time, instantly
    ensureDelegated();
    let owned = false;
    if (!el.isConnected) {
        // On-demand host (built, never mounted): openDialog mounts it and
        // owns its removal on close.
        document.body.append(el);
        owned = true;
    }
    // Lift the host out of #app while staged: #app gets a `filter`, and a
    // filter creates a containing block for position:fixed — the overlay
    // would anchor to #app's (page-scrolling) box instead of the viewport.
    // #page-root also goes inert while staged, which would disable the host.
    let restore = null;
    const app = document.getElementById('app');
    if (!owned && app !== null && app.contains(el)) {
        restore = { parent: el.parentNode ?? document.body, next: el.nextSibling };
        document.body.append(el);
    }
    const prevFocus = document.activeElement instanceof HTMLElement ? document.activeElement : null;
    // Stage the background: dim + blur the frame, inert the interactive rest.
    document.body.classList.add('is-staged');
    for (const target of dimTargets())
        target.classList.add('stage-dim');
    for (const target of inertTargets())
        target.setAttribute('inert', '');
    const panel = panelOf(el);
    ensureDialogA11y(el);
    const onKeydown = (e) => {
        if (e.key === 'Escape') {
            e.preventDefault();
            closeDialog();
            return;
        }
        if (e.key !== 'Tab' || panel === null)
            return;
        // Trap: Tab / Shift+Tab wrap within the panel (staged focus).
        const list = focusablesIn(panel);
        const first = list[0];
        const last = list[list.length - 1];
        if (first === undefined || last === undefined) {
            e.preventDefault(); // nothing focusable inside: the panel holds focus
            panel.focus();
            return;
        }
        const active = document.activeElement;
        const atStart = active === first || active === panel || active === el;
        const atEnd = active === last || active === panel || active === el;
        if (e.shiftKey && atStart) {
            e.preventDefault();
            last.focus();
        }
        else if (!e.shiftKey && atEnd) {
            e.preventDefault();
            first.focus();
        }
    };
    const onClick = (e) => {
        if (panel === null) {
            closeDialog(); // no panel in markup: any click dismisses
            return;
        }
        const target = e.target;
        if (target instanceof Node && panel.contains(target))
            return;
        closeDialog(); // scrim / host-outside-panel = dismiss
    };
    // C4-6: the host-level listener only sees events that pass THROUGH the
    // host — if focus sits on <body> (nothing in the panel was focusable, or
    // focus was moved away), an Escape there would be dead. A document-level
    // twin runs the SAME handler; events that already bubbled through the
    // host are skipped so the Tab wrap never double-fires.
    const onDocKeydown = (e) => {
        const t = e.target;
        if (t instanceof Node && el.contains(t))
            return; // host listener ran first
        onKeydown(e);
    };
    el.addEventListener('keydown', onKeydown);
    el.addEventListener('click', onClick);
    document.addEventListener('keydown', onDocKeydown);
    current = { host: el, prevFocus, onKeydown, onDocKeydown, onClick, restore, owned };
    el.classList.add('is-open'); // visible BEFORE focusing (hidden can't focus)
    if (panel !== null) {
        const list = focusablesIn(panel);
        const first = list[0];
        if (first !== undefined)
            first.focus();
        else
            panel.focus();
    }
}
export function closeDialog() {
    if (current === null)
        return;
    closeCurrent(true);
}
function closeCurrent(animate) {
    const state = current;
    if (state === null)
        return;
    current = null; // re-entrancy guard: nested closes must no-op
    state.host.removeEventListener('keydown', state.onKeydown);
    state.host.removeEventListener('click', state.onClick);
    document.removeEventListener('keydown', state.onDocKeydown); // C4-6 twin
    if (!animate) {
        // "Opening a second closes the first instantly": suppress the exit
        // transition, commit it with a reflow, then re-enable transitions.
        state.host.classList.add('is-instant');
        state.host.classList.remove('is-open');
        void state.host.offsetWidth;
        state.host.classList.remove('is-instant');
    }
    else {
        state.host.classList.remove('is-open'); // CSS reverses at the same durations
    }
    // Un-stage the background.
    document.body.classList.remove('is-staged');
    for (const target of dimTargets())
        target.classList.remove('stage-dim');
    for (const target of inertTargets())
        target.removeAttribute('inert');
    // Restore DOM position: back where the page put it — unless that branch
    // was torn down while the dialog was open (route change), in which case
    // the host must not linger as a ghost overlay.
    if (state.restore !== null) {
        const { parent, next } = state.restore;
        if (parent.isConnected) {
            if (next !== null && next.parentNode === parent)
                parent.insertBefore(state.host, next);
            else
                parent.appendChild(state.host); // appendChild: Node API (append is ParentNode-only)
        }
        else {
            state.host.remove();
        }
    }
    else if (state.owned) {
        state.host.remove();
    }
    // The whole point of staging: focus returns to the stored caller.
    const prev = state.prevFocus;
    if (prev !== null && prev.isConnected)
        prev.focus();
}
function panelOf(host) {
    const panel = host.querySelector('.dialog__panel');
    return panel instanceof HTMLElement ? panel : null;
}
/** The panel carries the dialog semantics (it is the focus-trap target). */
function ensureDialogA11y(host) {
    const panel = panelOf(host);
    if (panel === null)
        return;
    if (!panel.hasAttribute('role'))
        panel.setAttribute('role', 'dialog');
    if (!panel.hasAttribute('aria-modal'))
        panel.setAttribute('aria-modal', 'true');
    if (!panel.hasAttribute('tabindex'))
        panel.tabIndex = -1; // focus fallback
}
function focusablesIn(panel) {
    const found = [];
    panel.querySelectorAll(FOCUSABLE).forEach((node) => {
        if (!(node instanceof HTMLElement))
            return;
        if (node.closest('[inert]') !== null)
            return; // disabled subtree
        if (node.getClientRects().length === 0)
            return; // display:none etc.
        found.push(node);
    });
    return found;
}
/** The frame layers that get .stage-dim: #app plus the topbar. The topbar
 * sits inside #app, so the CSS neutralizes the nested double dim — see
 * stage-focus.css. */
function dimTargets() {
    const out = new Set();
    const app = document.getElementById('app');
    if (app instanceof HTMLElement)
        out.add(app);
    document.querySelectorAll('.topbar').forEach((el) => {
        if (el instanceof HTMLElement)
            out.add(el);
    });
    return [...out];
}
/** The interactive rest that goes inert while a dialog is staged. */
function inertTargets() {
    const out = new Set();
    document.querySelectorAll('.topbar, #topbar, #page-root, .page-root').forEach((el) => {
        if (el instanceof HTMLElement)
            out.add(el);
    });
    return [...out];
}
