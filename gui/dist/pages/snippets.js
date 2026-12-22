/** Snippets — short spoken triggers that expand to longer text while
 *  dictating. Owner: W2-B6.
 *
 *  DATA HONESTY: the HostBridge is read-only this wave — there is no
 *  saveSnippets — so Add/Delete mutate an in-memory module-level copy that
 *  lives for the session (the toolbar badge says so when the host is the
 *  mock). The table always renders exactly the host list plus this session's
 *  edits; nothing is invented.
 *
 *  TABLE EXPAND GAP: table.ts documents that an expandable table row keeps
 *  its detail in a FOLLOWING sibling row and that expand.ts binds it.
 *  expand.ts currently binds only DIRECT-child details (ledger rows), so
 *  table rows would be inert chrome. This page ships a minimal fallback
 *  toggle (bindRowToggle) that flips aria-expanded — the resting states in
 *  components.css plus watchExpandState's inert flip do the rest. A
 *  microtask guard makes the fallback stand down if an expand-module
 *  listener handled the same event, so it is forward-safe; remove it when
 *  expand.ts covers the sibling-row half of the table contract. */
import { registerPage } from '../router.js';
import { c, iconEl } from '../components/index.js';
import { store } from '../settings/store.js';
import { skeletonHandoff, openDialog, closeDialog, initAll } from '../interactions/index.js';
/* ---- module state (session-scoped, see header) ------------------------- */
/** Working copy of the snippet list: adopted from the host on first load,
 *  then owned by this page until the session ends. */
let snippets = null;
/** Id sequence for session-added entries (host ids are s1..sN — no clash). */
let idSeq = 0;
/** Pending search debounce from a previous render (cleared at render top). */
let searchTimer = 0;
/** Hidden dialog host from the last open — removed when a new one opens. */
let dialogHost = null;
function nextId() {
    idSeq += 1;
    return `snip-${idSeq}`;
}
/* ---- render ------------------------------------------------------------- */
function render(root) {
    // drop a pending search repaint from a previous render of this page
    if (searchTimer !== 0) {
        window.clearTimeout(searchTimer);
        searchTimer = 0;
    }
    const sec = c.section('Snippets', 'Short spoken triggers that expand to longer text.');
    // snippet_mode note — the actual current word, changed on the Cleanup page
    const modeWord = store.get().snippet_mode === 'prefix' ? 'first word' : 'whole phrase';
    const modeNote = document.createElement('p');
    modeNote.className = 'snippets-mode muted';
    modeNote.textContent = `Expansion mode: ${modeWord} — set in Cleanup.`;
    sec.append(modeNote);
    /* ---- toolbar: search · count · add ---------------------------------- */
    const toolbar = document.createElement('div');
    toolbar.className = 'snippets-toolbar';
    const searchBox = document.createElement('div');
    searchBox.className = 'snippets-search';
    const searchInput = c.input('', () => undefined, {
        placeholder: 'Search trigger or expansion',
        width: '100%',
    });
    searchBox.append(iconEl('search'), searchInput);
    searchInput.addEventListener('input', () => {
        if (searchTimer !== 0)
            window.clearTimeout(searchTimer);
        searchTimer = window.setTimeout(() => {
            searchTimer = 0;
            paint();
        }, 150); // debounce: search matches trigger OR expansion text
    });
    const countEl = document.createElement('span');
    countEl.className = 'snippets-toolbar__count muted';
    countEl.textContent = '…';
    toolbar.append(searchBox, countEl);
    if (store.hostKind === 'mock') {
        toolbar.append(c.statusBadge('idle', 'Demo data — edits live for this session'));
    }
    toolbar.append(c.button('Add snippet', () => {
        openAddDialog();
    }, { variant: 'primary', icon: 'plus' }));
    /* ---- list behind a skeleton handoff --------------------------------- */
    const listHost = document.createElement('div');
    listHost.setAttribute('data-skeleton-template', 'table');
    // Stable content box INSIDE the handoff container: repaints never touch
    // the skeleton layer skeleton.ts owns.
    const listBox = document.createElement('div');
    listBox.className = 'snippets-list';
    listHost.append(listBox);
    skeletonHandoff(listHost, async () => {
        if (snippets === null) {
            const entries = await store.host.getSnippets();
            snippets = entries.map((e) => ({ ...e })); // defensive copies
        }
        paint();
    });
    sec.append(toolbar, listHost);
    root.append(sec);
    /* ---- painting -------------------------------------------------------- */
    function paint() {
        const list = snippets ?? [];
        const rawQuery = searchInput.value.trim();
        const needle = rawQuery.toLowerCase();
        const shown = needle === ''
            ? list
            : list.filter((s) => s.trigger.toLowerCase().includes(needle) ||
                s.expands.toLowerCase().includes(needle));
        countEl.textContent =
            needle === ''
                ? `${list.length} snippet${list.length === 1 ? '' : 's'}`
                : `${shown.length} of ${list.length}`;
        if (shown.length === 0) {
            listBox.replaceChildren(list.length === 0
                ? c.emptyState('scissors', 'No snippets yet', 'Speak the trigger and the expansion is typed instead.')
                : noMatchLine(rawQuery));
        }
        else {
            listBox.replaceChildren(buildTable(shown));
        }
        initAll(sec); // late content: magnets + the row toggles re-attach
    }
    function noMatchLine(query) {
        const p = document.createElement('p');
        p.className = 'snippets-nomatch muted';
        p.textContent = `No snippets match “${query}”.`;
        return p;
    }
    function buildTable(rows) {
        const tbl = c.table([
            { key: 'trigger', label: 'Trigger', mono: true, width: '140px' },
            { key: 'expands', label: 'Expands' },
            { key: 'chev', label: '', width: '56px' }, // chevron column
        ], rows.map((entry) => ({
            id: entry.id,
            cells: { trigger: entry.trigger, expands: entry.expands, chev: '' },
            expandDetail: () => detailFor(entry),
        })));
        bindRowToggles(tbl);
        return tbl;
    }
    function detailFor(entry) {
        const box = document.createElement('div');
        box.className = 'snippets-detail';
        const text = document.createElement('p');
        text.className = 'snippets-detail__text';
        text.textContent = entry.expands; // full text, wrapping, mono (css)
        const del = c.button('Delete', () => {
            if (snippets === null)
                return;
            snippets = snippets.filter((s) => s.id !== entry.id); // in-memory remove
            paint();
        }, { variant: 'quiet', icon: 'trash' });
        box.append(text, del);
        return box;
    }
    /* ---- the add dialog (stage-focus contract) ---------------------------- */
    function openAddDialog() {
        if (dialogHost !== null)
            dialogHost.remove(); // hidden leftover, if any
        const dlg = document.createElement('div');
        dlg.setAttribute('data-dialog', '');
        dlg.className = 'snippets-dialog';
        const scrim = document.createElement('div');
        scrim.className = 'dialog__scrim';
        const panel = document.createElement('div');
        panel.className = 'dialog__panel';
        panel.setAttribute('role', 'dialog');
        panel.setAttribute('aria-modal', 'true');
        panel.setAttribute('aria-label', 'Add snippet');
        const title = document.createElement('h3');
        title.className = 'snippets-dialog__title';
        title.textContent = 'Add snippet';
        const form = document.createElement('form');
        form.className = 'snippets-dialog__form';
        form.noValidate = true; // page-owned messages, not browser bubbles
        const triggerInput = c.input('', () => undefined, {
            id: 'snippets-add-trigger',
            mono: true,
            placeholder: 'addr',
            width: '100%',
        });
        const expandsArea = document.createElement('textarea');
        expandsArea.className = 'snippets-area';
        expandsArea.id = 'snippets-add-expands';
        expandsArea.placeholder = '42 Sample Street, Demo City';
        const errHost = document.createElement('div');
        errHost.className = 'snippets-dialog__err';
        errHost.setAttribute('aria-live', 'polite');
        const cancel = c.button('Cancel', () => undefined, { variant: 'quiet' });
        cancel.setAttribute('data-dialog-close', ''); // always safe to dismiss
        const add = c.button('Add', () => undefined, { variant: 'primary' });
        add.type = 'submit'; // Enter in the trigger field submits too
        const actions = document.createElement('div');
        actions.className = 'snippets-dialog__actions';
        actions.append(cancel, add);
        form.append(field('Trigger', triggerInput, 'snippets-add-trigger'), field('Expands', expandsArea, 'snippets-add-expands'), errHost, actions);
        form.addEventListener('submit', (e) => {
            e.preventDefault();
            const trigger = triggerInput.value.trim();
            const expands = expandsArea.value; // NOT trimmed — trailing spaces are
            // meaningful in expansions (e.g. "[ ] ")
            const list = snippets ?? [];
            let errWord = '';
            let focusTarget = null;
            if (trigger === '') {
                errWord = 'Enter a trigger';
                focusTarget = triggerInput;
            }
            else if (expands.trim() === '') {
                errWord = 'Enter the expansion text';
                focusTarget = expandsArea;
            }
            else if (/\s/.test(trigger)) {
                // triggers are single words
                errWord = 'Trigger must be one word';
                focusTarget = triggerInput;
            }
            else if (list.some((s) => s.trigger.toLowerCase() === trigger.toLowerCase())) {
                errWord = 'Trigger already exists';
                focusTarget = triggerInput;
            }
            if (errWord !== '') {
                errHost.replaceChildren(c.statusBadge('err', errWord));
                if (focusTarget !== null)
                    focusTarget.focus();
                return; // invalid: the dialog stays staged open
            }
            const next = snippets ?? [];
            next.push({ id: nextId(), trigger, expands });
            snippets = next; // in-memory add
            closeDialog(); // valid: dismiss first, then re-render the list
            paint();
        });
        panel.append(title, form);
        dlg.append(scrim, panel);
        sec.append(dlg); // host lives inside #page-root (dialog contract)
        dialogHost = dlg;
        initAll(dlg); // menus/magnets inside the fresh host
        openDialog(dlg);
    }
    function field(labelText, control, forId) {
        const wrap = document.createElement('div');
        wrap.className = 'snippets-field';
        const label = document.createElement('label');
        label.className = 'snippets-field__label';
        label.textContent = labelText;
        if (forId !== undefined)
            label.htmlFor = forId;
        wrap.append(label, control);
        return wrap;
    }
    /* ---- table-row expand fallback (see header note) ---------------------- */
    function bindRowToggles(tbl) {
        tbl.querySelectorAll('tr[data-expand]').forEach((node) => {
            if (node instanceof HTMLTableRowElement)
                bindRowToggle(node);
        });
    }
}
/** Page-owned table-row toggle — see the header note. Mirrors expand.ts's
 *  semantics: flip aria-expanded, let the CSS resting states and the inert
 *  flip do the rest. Interactive descendants own their clicks. */
function bindRowToggle(tr) {
    const flip = () => {
        tr.setAttribute('aria-expanded', tr.getAttribute('aria-expanded') === 'true' ? 'false' : 'true');
    };
    // After this event's whole dispatch: if an expand-module listener already
    // toggled the row, the attribute changed and this fallback stays quiet.
    const toggleUnlessHandled = () => {
        const before = tr.getAttribute('aria-expanded');
        queueMicrotask(() => {
            if (tr.getAttribute('aria-expanded') === before)
                flip();
        });
    };
    tr.addEventListener('click', (e) => {
        const target = e.target;
        if (!(target instanceof Element))
            return;
        if (target.closest('button, a, input, select, textarea, label, [contenteditable]') !== null) {
            return; // interactive descendants own their clicks
        }
        toggleUnlessHandled();
    });
    tr.addEventListener('keydown', (e) => {
        if (e.key !== 'Enter' && e.key !== ' ')
            return;
        if (e.defaultPrevented)
            return; // the expand module handled it
        e.preventDefault(); // Space must not scroll
        toggleUnlessHandled();
    });
}
export function register() {
    registerPage({ id: 'snippets', title: 'Snippets', nav: true, render });
}
