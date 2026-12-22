/** Snippets — short spoken triggers that expand to longer text while
 *  dictating. Owner: W2-B6.
 *
 *  DATA HONESTY: the HostBridge is read-only this wave — there is no
 *  saveSnippets — so Add/Delete mutate an in-memory module-level copy that
 *  lives for the session (the toolbar badge says so when the host is the
 *  mock). The table always renders exactly the host list plus this session's
 *  edits; nothing is invented. */
import { registerPage } from '../router.js';
import { c, iconEl } from '../components/index.js';
import { store } from '../settings/store.js';
import { skeletonHandoff, openDialog, closeDialog, initAll } from '../interactions/index.js';
/** The engine's two REAL snippet modes (W5-R4-F1). SnippetStore.cpp:211:
 *  mode "contains" replaces every whole-word occurrence inline; EVERY
 *  other value — including 'prefix', which an older GUI build offered but
 *  the engine has never implemented — expands whole-phrase only (the full
 *  spoken phrase must be the trigger). The select offers exactly these
 *  two; 'prefix' is not a valid engine value and is migrated below. */
/* Labels stay SHORT: the select's min-content width (longest option,
   unbreakable inside the trigger) sizes the row's auto grid track — long
   labels blew the 360px layout (W6 integration). The helper under the row
   carries the full explanation. */
const MODE_OPTIONS = [
    { value: 'whole', label: 'Whole words' },
    { value: 'contains', label: 'Contains' },
];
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
    /* ---- expansion mode — the engine's two real modes (W5-R4-F1) ------
     *
     *  The value is read as a plain STRING on purpose: the store's literal
     *  union may not list 'contains' until the schema enum fix lands, and
     *  an unknown persisted value (a legacy 'prefix' from an older GUI
     *  build) must reach this page to be migrated, not crash it. The engine
     *  already treats every unknown mode as whole-phrase expansion, so an
     *  unknown value displays as Whole words — the honest effective
     *  behavior — plus the one-time migration note, and the default is
     *  written back so the stored lie is replaced. */
    const persistedMode = store.get().snippet_mode;
    const modeKnown = persistedMode === 'whole' || persistedMode === 'contains';
    const shownMode = modeKnown ? persistedMode : 'whole';
    const commitMode = (v) => {
        if (v !== 'whole' && v !== 'contains')
            return; // engine-valid values only
        // The guard above checked membership against the engine's two modes;
        // the downcast bridges the page-level string to the store's (narrower)
        // literal union, which may or may not list 'contains' yet.
        void store.save({ snippet_mode: v })
            .then(() => syncModeSelect(store.get().snippet_mode))
            .catch(() => syncModeSelect(store.get().snippet_mode));
    };
    let modeSelectEl = c.select(shownMode, MODE_OPTIONS, commitMode);
    /** Re-point the mode select at what actually persisted after a save
     *  settles: if the host dropped the picked value (the schema enum does
     *  not list it yet) or rolled the save back, the control must not keep
     *  showing an unpersisted mode. */
    function syncModeSelect(persisted) {
        const shown = persisted === 'whole' || persisted === 'contains' ? persisted : 'whole';
        if (modeSelectEl.dataset.value === shown)
            return;
        const next = c.select(shown, MODE_OPTIONS, commitMode);
        modeSelectEl.replaceWith(next);
        modeSelectEl = next;
        initAll(sec); // fresh trigger: re-attach origin-menu + magnets
    }
    sec.append(c.row('Expansion mode', modeSelectEl, 'Whole words — only the full spoken phrase expands; Contains — the trigger is replaced wherever it is spoken'));
    if (!modeKnown) {
        // One-time inline migration note, near the control: the engine has
        // been treating the unsupported value as whole-phrase expansion all
        // along; say so and persist the honest default.
        const migrateNote = document.createElement('p');
        migrateNote.className = 'snippets-mode muted';
        migrateNote.textContent = 'An older build saved an unsupported value; reset to Whole words.';
        sec.append(migrateNote);
        // 'whole' is a member of every version of the union — no cast needed.
        void store.save({ snippet_mode: 'whole' })
            .catch((err) => {
            console.error('lwf: snippet_mode migration failed', err);
            // nothing to undo: the next render re-detects the unknown value
            // and shows the note again until the migration settles
        });
    }
    /* ---- toolbar: search · count · add ---------------------------------- */
    const toolbar = document.createElement('div');
    toolbar.className = 'snippets-toolbar';
    const searchBox = document.createElement('div');
    searchBox.className = 'snippets-search';
    const searchInput = c.input('', () => undefined, {
        placeholder: 'Search trigger or expansion',
        width: '100%',
    });
    searchInput.setAttribute('aria-label', 'Search snippets');
    searchBox.append(iconEl('search'), searchInput);
    searchInput.addEventListener('input', () => {
        if (searchTimer !== 0)
            window.clearTimeout(searchTimer);
        searchTimer = window.setTimeout(() => {
            searchTimer = 0;
            if (!listBox.isConnected)
                return; // page torn down mid-debounce
            paint();
        }, 150); // debounce: search matches trigger OR expansion text
    });
    const countEl = document.createElement('span');
    countEl.className = 'snippets-toolbar__count muted';
    countEl.textContent = '\u2014'; // until the first load settles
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
        countEl.textContent = `${shown.length} of ${list.length}`;
        if (shown.length === 0) {
            listBox.replaceChildren(list.length === 0
                ? c.emptyState('scissors', 'No snippets yet', 'Speak the trigger and the expansion is typed instead.')
                : noMatchLine(rawQuery));
        }
        else {
            listBox.replaceChildren(buildTable(shown));
        }
        initAll(sec); // late content: magnets + expand rows re-attach (expand.ts
        // binds the table rows — findDetail covers the sibling tr.row-detail
        // shape; no page-level fallback anymore)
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
        return tbl;
    }
    function detailFor(entry) {
        const box = document.createElement('div');
        box.className = 'snippets-detail';
        const text = document.createElement('p');
        text.className = 'snippets-detail__text';
        text.textContent = entry.expands; // full text, wrapping, mono (css)
        const del = c.button('Delete snippet', () => {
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
        // W5-R5-F4a: the library textarea (not a bare island) — components.css
        // .textarea carries the border token (--c-border, the ≥3:1 control
        // boundary), radius, focus ring, 96px floor and vertical resize;
        // c.textarea wires the id/label + change-commit contract.
        const expandsArea = c.textarea('', () => undefined, {
            id: 'snippets-add-expands',
            placeholder: '42 Sample Street, Demo City',
            width: '100%',
        });
        const errHost = document.createElement('div');
        errHost.className = 'snippets-dialog__err';
        errHost.setAttribute('aria-live', 'polite');
        const cancel = c.button('Cancel', () => undefined, { variant: 'quiet' });
        cancel.setAttribute('data-dialog-close', ''); // always safe to dismiss
        const add = c.button('Add snippet', () => undefined, { variant: 'primary' });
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
}
export function register() {
    registerPage({ id: 'snippets', title: 'Snippets', nav: true, render });
}
