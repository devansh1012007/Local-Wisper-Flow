/** History — recent dictations ledger: live search, expand-in-place details
 *  (copy / delete per entry), clear-all confirm. Owner: W2-B5 (Wave B).
 *
 *  DATA HONESTY: the HostBridge is read-only for lists (getHistory only;
 *  no saveHistory exists — persistence ships with the WebView2 host). Every
 *  mutation below (delete, clear) therefore operates on a module-level
 *  IN-MEMORY copy of the host data: it survives page navigation within the
 *  session and resets on reload. On the mock host the toolbar badges this
 *  explicitly. Never fake persistence. */
import { registerPage } from '../router.js';
import { c } from '../components/index.js';
import { store } from '../settings/store.js';
import { initAll, openDialog, closeDialog, skeletonHandoff } from '../interactions/index.js';
/* ============================ session state ============================ */
/** In-memory copy of the host history; null until the first load resolves. */
let entries = null;
/** Current search query, raw as typed. */
let query = '';
/** Pending search debounce; always cleared at the top of render(). */
let debounceTimer = null;
/* ================================ helpers ============================== */
/** ISO timestamp → local HH:MM (24h, zero-padded); bad input passes through. */
function fmtTime(iso) {
    const d = new Date(iso);
    if (Number.isNaN(d.getTime()))
        return iso;
    const hh = String(d.getHours()).padStart(2, '0');
    const mm = String(d.getMinutes()).padStart(2, '0');
    return `${hh}:${mm}`;
}
/** Case-insensitive match on the dictation text or the app name. */
function matches(e, q) {
    return e.text.toLowerCase().includes(q) || e.app.toLowerCase().includes(q);
}
/** Write `text` to the clipboard. On any failure the button label swaps to
 *  "Copy failed" for 1.5s; the function NEVER throws (navigator.clipboard is
 *  undefined on insecure contexts and writeText can reject or throw). */
function copyToClipboard(text, btn) {
    const label = btn.querySelector('.btn__label');
    const setLabel = (s) => {
        if (label !== null)
            label.textContent = s;
    };
    const fail = () => {
        setLabel('Copy failed');
        window.setTimeout(() => {
            if (btn.isConnected)
                setLabel('Copy');
        }, 1500);
    };
    try {
        const clip = navigator.clipboard;
        if (clip === undefined || typeof clip.writeText !== 'function') {
            fail(); // no clipboard API here (e.g. insecure context)
            return;
        }
        void clip.writeText(text).then(() => undefined, // success stays quiet — the paste target is the feedback
        fail);
    }
    catch {
        fail(); // synchronous throw: still never propagates
    }
}
/** Wrap the Text cell's raw text node in an ellipsis clip (`.cell-clip`).
 *  The row chevron lives in the SAME last cell (c.table contract), so the
 *  clip must reserve its width — a td-level overflow would swallow it. */
function clipTextCell(td) {
    const first = td.firstChild;
    if (first === null || first.nodeType !== Node.TEXT_NODE)
        return;
    const clip = document.createElement('span');
    clip.className = 'cell-clip';
    td.insertBefore(clip, first);
    clip.appendChild(first);
}
/** TEMPORARY table-expand shim (self-retiring). expand.ts wires only rows
 *  whose .row__detail is a DIRECT child (ledger rows); the c.table contract
 *  (components/table.ts) renders the detail in a FOLLOWING SIBLING row
 *  (<tr class="row-detail">) and expand.ts has not implemented that
 *  documented sibling lookup yet — so expandable table rows have no toggle
 *  today. This shim flips aria-expanded for unwired rows (the CSS resting
 *  states plus watchExpandState's [inert] sync take it from there; only the
 *  height tween is missing) and SELF-RETIRES the moment expand.ts handles
 *  sibling rows: expand.ts marks every wired detail with tabIndex = -1, and
 *  this shim uses that same sentinel — renderList always calls initAll
 *  BEFORE the shim, so once the real module claims the row the shim never
 *  attaches. Remove this shim when expand.ts grows the sibling lookup. */
function shimTableExpand(tbl) {
    tbl.querySelectorAll('tbody > tr[data-expand]').forEach((node) => {
        if (!(node instanceof HTMLTableRowElement))
            return;
        const sibling = node.nextElementSibling;
        const detail = sibling instanceof HTMLElement ? sibling.querySelector('.row__detail') : null;
        if (!(detail instanceof HTMLElement))
            return;
        if (detail.tabIndex === -1)
            return; // expand.ts owns the row — stay out
        detail.tabIndex = -1; // sentinel: this row is wired (by the shim)
        const toggle = () => {
            const open = node.getAttribute('aria-expanded') === 'true';
            if (!open) {
                // one open row per group, like expand.ts enforces
                tbl.querySelectorAll('tbody > tr[data-expand]').forEach((other) => {
                    if (other !== node)
                        other.setAttribute('aria-expanded', 'false');
                });
            }
            node.setAttribute('aria-expanded', open ? 'false' : 'true');
        };
        node.addEventListener('click', toggle);
        node.addEventListener('keydown', (e) => {
            if (e.key !== 'Enter' && e.key !== ' ')
                return;
            e.preventDefault(); // Space must not scroll the list
            toggle();
        });
    });
}
/* ================================= page ================================ */
function render(root) {
    // A pending debounce from the previous render must not fire into a page
    // that is being torn down (route change).
    if (debounceTimer !== null) {
        window.clearTimeout(debounceTimer);
        debounceTimer = null;
    }
    query = ''; // a fresh visit starts unfiltered; the data itself survives
    const sec = c.section('History', 'Your latest dictations, most recent first.');
    // history_enabled off: warn, but keep rendering what already exists.
    if (store.get().history_enabled === false) {
        const note = document.createElement('div');
        note.className = 'hist-note';
        note.append(c.statusBadge('warn', 'History disabled'));
        const hint = document.createElement('span');
        hint.className = 'muted hist-note__hint';
        hint.textContent = 'Enable it in Privacy to keep future dictations.';
        note.append(hint);
        sec.append(note);
    }
    // List container: inner scroll when long; rubber-band past the edges.
    const list = document.createElement('div');
    list.className = 'hist-list';
    list.setAttribute('data-rubber', '');
    const count = document.createElement('span');
    count.className = 'hist-count';
    count.textContent = '\u2014'; // until the first load settles
    /** Expanded detail for one entry: full text, cleanup state, actions. */
    const detailFor = (e) => {
        const box = document.createElement('div');
        box.className = 'hist-detail';
        const text = document.createElement('p');
        text.className = 'hist-detail__text';
        text.textContent = e.text;
        box.append(text);
        const meta = document.createElement('div');
        meta.className = 'hist-detail__meta';
        const metaLabel = document.createElement('span');
        metaLabel.className = 'hist-detail__meta-label';
        metaLabel.textContent = 'Cleanup';
        const metaValue = document.createElement('span');
        metaValue.textContent = e.cleanup ? 'on' : 'off';
        meta.append(metaLabel, metaValue);
        box.append(meta);
        const actions = document.createElement('div');
        actions.className = 'hist-detail__actions';
        const copy = c.button('Copy', () => {
            copyToClipboard(e.text, copy);
        }, { variant: 'quiet' });
        actions.append(copy, c.button('Delete', () => {
            if (entries === null)
                return;
            entries = entries.filter((x) => x.id !== e.id);
            renderList(); // in place; the expanded row disappears with its entry
        }, { variant: 'quiet' }));
        box.append(actions);
        return box;
    };
    /** Append the current list INTO `list` (append-only — safe mid-handoff:
     *  skeleton.ts owns the overlay layer and removes it after the crossfade,
     *  so the load callback must not clear the container). */
    const buildList = () => {
        const all = entries;
        if (all === null)
            return;
        const q = query.trim().toLowerCase();
        const rows = q === '' ? all : all.filter((e) => matches(e, q));
        count.textContent = `${rows.length} of ${all.length}`;
        if (all.length === 0) {
            list.append(c.emptyState('history', 'No history yet', 'Dictations appear here when history is enabled.'));
            initAll(sec);
            return;
        }
        if (rows.length === 0) {
            const line = document.createElement('p');
            line.className = 'hist-no-match';
            line.textContent = `No matches for \u201C${query}\u201D.`;
            list.append(line);
            initAll(sec);
            return;
        }
        const tbl = c.table([
            { key: 'time', label: 'Time', mono: true, width: '80px' },
            { key: 'app', label: 'App', width: '120px' },
            { key: 'words', label: 'Words', align: 'right', mono: true, width: '64px' },
            { key: 'text', label: 'Text' },
        ], rows.map((e) => ({
            id: e.id,
            cells: {
                time: fmtTime(e.at),
                app: e.app,
                words: String(e.words),
                text: e.text,
            },
            expandDetail: () => detailFor(e),
        })));
        // fixed layout: the three width'd columns hold, Text takes the rest
        tbl.classList.add('tbl--ellip');
        const body = tbl.tBodies.item(0);
        if (body !== null) {
            for (const tr of Array.from(body.rows)) {
                if (tr.classList.contains('row-detail'))
                    continue;
                const td = tr.cells.item(3); // the Text cell
                if (td !== null)
                    clipTextCell(td);
            }
        }
        list.append(tbl);
        // In-place re-renders (search / delete / clear) create fresh [data-expand]
        // and [data-magnetic] DOM. The router only runs initAll after FULL page
        // renders, so re-attach here; initAll is idempotent (WeakSet guards), so
        // re-running it over the section is safe.
        initAll(sec);
        shimTableExpand(tbl); // AFTER initAll — the shim yields to expand.ts
    };
    /** Rebuild the list area in place (search / delete / clear mutations). */
    const renderList = () => {
        if (entries === null)
            return; // debounce can fire before the first load
        list.replaceChildren();
        buildList();
    };
    // Search: c.input commits on change; live filtering needs the input event,
    // debounced 150ms so the table is not rebuilt on every keystroke.
    const search = c.input(query, () => scheduleFilter(), {
        placeholder: 'Search text or app',
        width: '260px',
    });
    search.setAttribute('aria-label', 'Search history');
    const scheduleFilter = () => {
        if (debounceTimer !== null)
            window.clearTimeout(debounceTimer);
        debounceTimer = window.setTimeout(() => {
            debounceTimer = null;
            if (!list.isConnected)
                return; // page torn down mid-debounce
            query = search.value;
            renderList();
        }, 150);
    };
    search.addEventListener('input', scheduleFilter);
    // Clear-history confirm (stage-focus dialog contract: [data-dialog] host
    // with .dialog__scrim + .dialog__panel; closers carry data-dialog-close).
    const dialogHost = document.createElement('div');
    dialogHost.setAttribute('data-dialog', '');
    const scrim = document.createElement('div');
    scrim.className = 'dialog__scrim';
    const panel = document.createElement('div');
    panel.className = 'dialog__panel';
    panel.setAttribute('role', 'dialog');
    panel.setAttribute('aria-modal', 'true');
    panel.setAttribute('aria-label', 'Clear all history');
    const title = document.createElement('h3');
    title.textContent = 'Clear all history?';
    const bodyCopy = document.createElement('p');
    bodyCopy.textContent =
        'This removes every transcript from the local history file. There is no undo.';
    const dialogActions = document.createElement('div');
    dialogActions.className = 'hist-dialog__actions';
    const cancel = c.button('Cancel', () => undefined, { variant: 'quiet' });
    cancel.setAttribute('data-dialog-close', '');
    const confirmClear = c.button('Clear everything', () => {
        if (entries !== null)
            entries = []; // session-only model — see header
        renderList();
        closeDialog(); // idempotent with the delegated data-dialog-close path
    }, { variant: 'primary', className: 'btn--danger' }); // destructive styling
    confirmClear.setAttribute('data-dialog-close', '');
    dialogActions.append(cancel, confirmClear);
    panel.append(title, bodyCopy, dialogActions);
    dialogHost.append(scrim, panel);
    const clearBtn = c.button('Clear history', () => {
        openDialog(dialogHost);
    }, { variant: 'quiet', icon: 'trash' });
    const actions = document.createElement('div');
    actions.className = 'hist-toolbar__actions';
    if (store.hostKind === 'mock') {
        // read-only demo host: edits are session-only — say so, never fake it
        actions.append(c.statusBadge('idle', 'Demo data \u2014 edits live for this session'));
    }
    actions.append(clearBtn);
    const toolbar = document.createElement('div');
    toolbar.className = 'hist-toolbar';
    toolbar.append(search, count, actions);
    // Connect FIRST (skeletonHandoff measures geometry; initAll reads computed
    // styles), then load: first visit goes through the skeleton handoff, later
    // visits render the session copy synchronously.
    sec.append(toolbar, list, dialogHost);
    root.append(sec);
    if (entries === null) {
        list.setAttribute('data-skeleton-template', 'table');
        skeletonHandoff(list, () => store.host.getHistory(50).then((loaded) => {
            entries = loaded;
            buildList(); // append-only: leaves the overlay to the handoff
        }));
    }
    else {
        renderList();
    }
}
export function register() {
    registerPage({ id: 'history', title: 'History', nav: true, render });
}
