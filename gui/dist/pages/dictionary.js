/** Dictionary — spoken → written pairs: live search, an add-entry dialog with
 *  live validation, per-row delete. Owner: W2-B5 (Wave B).
 *
 *  DATA HONESTY: the HostBridge is read-only for lists (getDictionary only;
 *  no saveDictionary exists — persistence ships with the WebView2 host), so
 *  add/delete operate on a module-level IN-MEMORY copy of the host data: it
 *  survives page navigation within the session and resets on reload. On the
 *  mock host the toolbar badges this explicitly. Never fake persistence. */
import { registerPage } from '../router.js';
import { c } from '../components/index.js';
import { store } from '../settings/store.js';
import { initAll, openDialog, closeDialog, skeletonHandoff } from '../interactions/index.js';
import { clipTextCell } from './shared.js';
/* ============================ session state ============================ */
/** In-memory copy of the host dictionary; null until the first load. */
let entries = null;
/** Current search query, raw as typed. */
let query = '';
/** Pending search debounce; always cleared at the top of render(). */
let debounceTimer = null;
/** Id source for entries added this session. */
let addedSeq = 0;
/* ================================ helpers ============================== */
/** Cell-facing rendering of a written value: an exact "\n" would look like
 *  an empty cell, so it gets a readable stand-in; everything else renders
 *  literally. */
function shown(written) {
    return written === '\n' ? '(newline)' : written;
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
    const sec = c.section('Dictionary', 'Spoken phrases rewritten verbatim before paste.');
    const list = document.createElement('div');
    list.className = 'dict-list';
    const count = document.createElement('span');
    count.className = 'dict-count';
    count.textContent = '\u2014'; // until the first load settles
    /** Expanded detail for one pair: the full pair plus the delete action. */
    const pairField = (labelText, value) => {
        const field = document.createElement('div');
        field.className = 'dict-detail__field';
        const label = document.createElement('span');
        label.className = 'dict-detail__label';
        label.textContent = labelText;
        const val = document.createElement('span');
        val.className = 'dict-detail__value';
        val.textContent = value;
        field.append(label, val);
        return field;
    };
    const detailFor = (e) => {
        const box = document.createElement('div');
        box.className = 'dict-detail';
        const pair = document.createElement('div');
        pair.className = 'dict-detail__pair';
        pair.append(pairField('Spoken', e.spoken), pairField('Written', shown(e.written)));
        box.append(pair);
        const actions = document.createElement('div');
        actions.className = 'dict-detail__actions';
        actions.append(c.button('Delete entry', () => {
            if (entries === null)
                return;
            entries = entries.filter((x) => x.id !== e.id);
            renderList(); // in place; the expanded row disappears with its entry
        }, { variant: 'quiet', icon: 'trash' }));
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
        const rows = q === ''
            ? all
            : all.filter((e) => e.spoken.toLowerCase().includes(q) ||
                e.written.toLowerCase().includes(q) ||
                shown(e.written).toLowerCase().includes(q));
        count.textContent = `${rows.length} of ${all.length}`;
        if (all.length === 0) {
            list.append(c.emptyState('book', 'No entries yet', 'Spoken phrases you add here are rewritten before the text is pasted.'));
            initAll(sec);
            return;
        }
        if (rows.length === 0) {
            const line = document.createElement('p');
            line.className = 'dict-no-match';
            line.textContent = `No matches for \u201C${query}\u201D.`;
            list.append(line);
            initAll(sec);
            return;
        }
        const tbl = c.table([
            { key: 'spoken', label: 'Spoken', mono: true },
            { key: 'written', label: 'Written', mono: true },
        ], rows.map((e) => ({
            id: e.id,
            cells: { spoken: e.spoken, written: shown(e.written) },
            expandDetail: () => detailFor(e),
        })));
        // Fixed layout + clipped cells — the History overflow treatment (see
        // history.ts buildList). An unbreakable 300-char string must never blow
        // the table past its container: with table-layout fixed the two columns
        // split the width 50/50 and both text cells clip to one line. The
        // Written cell also carries the row chevron, which .cell-clip's width
        // reservation protects (dictionary.css relaxes it for the chevronless
        // Spoken cell); the full pair always lives in the expand detail.
        tbl.classList.add('tbl--ellip');
        const body = tbl.tBodies.item(0);
        if (body !== null) {
            for (const tr of Array.from(body.rows)) {
                if (tr.classList.contains('row-detail'))
                    continue;
                const spoken = tr.cells.item(0); // Spoken
                const written = tr.cells.item(1); // Written (last — holds the chevron)
                if (spoken !== null)
                    clipTextCell(spoken);
                if (written !== null)
                    clipTextCell(written);
            }
        }
        list.append(tbl);
        // In-place re-renders (search / add / delete) create fresh [data-expand]
        // and [data-magnetic] DOM. The router only runs initAll after FULL page
        // renders, so re-attach here; initAll is idempotent (WeakSet guards), so
        // re-running it over the section is safe. expand.ts binds the table rows
        // in the same pass — findDetail covers the sibling tr.row-detail shape.
        initAll(sec);
    };
    /** Rebuild the list area in place (search / add / delete mutations). */
    const renderList = () => {
        if (entries === null)
            return; // debounce can fire before the first load
        list.replaceChildren();
        buildList();
    };
    // Search: c.input commits on change; live filtering needs the input event,
    // debounced 150ms so the table is not rebuilt on every keystroke.
    const search = c.input(query, () => scheduleFilter(), {
        placeholder: 'Search spoken or written',
        width: '260px',
    });
    search.setAttribute('aria-label', 'Search dictionary');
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
    /* ---- add-entry dialog (stage-focus contract: [data-dialog] host with
     * .dialog__scrim + .dialog__panel; closers carry data-dialog-close). The
     * dialog STAYS OPEN on invalid submit — see the stopPropagation guard. */
    const dialogHost = document.createElement('div');
    dialogHost.setAttribute('data-dialog', '');
    const scrim = document.createElement('div');
    scrim.className = 'dialog__scrim';
    const panel = document.createElement('div');
    panel.className = 'dialog__panel';
    panel.setAttribute('role', 'dialog');
    panel.setAttribute('aria-modal', 'true');
    panel.setAttribute('aria-label', 'Add dictionary entry');
    const title = document.createElement('h3');
    title.textContent = 'Add dictionary entry';
    const field = (labelText, input) => {
        const fieldBox = document.createElement('div');
        fieldBox.className = 'dict-dialog__field';
        const label = document.createElement('label');
        label.className = 'dict-dialog__label';
        label.htmlFor = input.id;
        label.textContent = labelText;
        fieldBox.append(label, input);
        return fieldBox;
    };
    // live validation area (announced; reserved height so it does not jump)
    const errorBox = document.createElement('div');
    errorBox.className = 'dict-dialog__error';
    errorBox.setAttribute('aria-live', 'polite');
    /** Live validation kicks in only after the first edit or submit attempt. */
    let touched = false;
    const spokenIn = c.input('', () => {
        touched = true;
        updateError();
    }, { placeholder: 'new paragraph', width: '100%', id: 'dict-add-spoken' });
    spokenIn.addEventListener('input', () => {
        touched = true;
        updateError();
    });
    const writtenIn = c.input('', () => {
        touched = true;
        updateError();
    }, { placeholder: 'what gets typed', mono: true, width: '100%', id: 'dict-add-written' });
    writtenIn.addEventListener('input', () => {
        touched = true;
        updateError();
    });
    /** Both fields are required (trimmed). An exact "\n" written value is a
     *  REAL entry (the demo data ships one), so it counts as non-empty — a
     *  bare trim check would make the flagship example un-addable. Spoken
     *  must be new, compared case-insensitively. */
    const check = () => {
        const spoken = spokenIn.value.trim();
        const rawWritten = writtenIn.value;
        const written = rawWritten === '\n' ? rawWritten : rawWritten.trim();
        if (spoken.length === 0 || written.length === 0) {
            return { ok: false, msg: 'Both fields are required', spoken, written };
        }
        const dup = entries !== null &&
            entries.some((e) => e.spoken.toLowerCase() === spoken.toLowerCase());
        return dup
            ? { ok: false, msg: 'Spoken phrase already exists', spoken, written }
            : { ok: true, msg: '', spoken, written };
    };
    const updateError = () => {
        if (!touched) {
            errorBox.replaceChildren();
            return;
        }
        const r = check();
        if (r.ok)
            errorBox.replaceChildren();
        else
            errorBox.replaceChildren(c.statusBadge('err', r.msg));
    };
    const dialogActions = document.createElement('div');
    dialogActions.className = 'dict-dialog__actions';
    const cancel = c.button('Cancel', () => undefined, { variant: 'quiet' });
    cancel.setAttribute('data-dialog-close', '');
    const addBtn = c.button('Add entry', () => {
        touched = true;
        const r = check();
        updateError();
        if (!r.ok)
            return; // stays open — see the stopPropagation guard below
        if (entries === null)
            entries = []; // the dialog can open during the load
        entries.push({ id: `add-${(addedSeq += 1)}`, spoken: r.spoken, written: r.written });
        renderList();
        closeDialog(); // idempotent with the delegated data-dialog-close path
    }, { variant: 'primary' });
    addBtn.setAttribute('data-dialog-close', '');
    // stage-focus closes on any [data-dialog-close] via a document-level
    // delegated click that ignores preventDefault; the ONLY way an invalid
    // submit keeps the dialog open is stopping the bubble before document.
    addBtn.addEventListener('click', (e) => {
        touched = true;
        if (!check().ok)
            e.stopPropagation();
    });
    dialogActions.append(cancel, addBtn);
    panel.append(title, field('Spoken', spokenIn), field('Written', writtenIn), errorBox, dialogActions);
    dialogHost.append(scrim, panel);
    const openAdd = c.button('Add entry', () => {
        spokenIn.value = ''; // fresh form on every open
        writtenIn.value = '';
        touched = false;
        updateError();
        openDialog(dialogHost);
    }, { variant: 'primary', icon: 'plus' });
    const actions = document.createElement('div');
    actions.className = 'dict-toolbar__actions';
    if (store.hostKind === 'mock') {
        // read-only demo host: edits are session-only — say so, never fake it
        actions.append(c.statusBadge('idle', 'Demo data \u2014 edits live for this session'));
    }
    actions.append(openAdd);
    const toolbar = document.createElement('div');
    toolbar.className = 'dict-toolbar';
    toolbar.append(search, count, actions);
    // Connect FIRST (skeletonHandoff measures geometry; initAll reads computed
    // styles), then load: first visit goes through the skeleton handoff, later
    // visits render the session copy synchronously.
    sec.append(toolbar, list, dialogHost);
    root.append(sec);
    /* ---- Matching (W5-R4-F8b): dictionary_fuzzy, wired like every other
     *  control. Engine truth (PersonalDictionary::Enforce): spoken→written
     *  pairs always match exactly (whole-word, case-insensitive); fuzzy adds
     *  near-matches for bare dictionary words — a single typo in a word of
     *  six or more letters still rewrites to the dictionary spelling. */
    const matching = c.section('Matching', 'How strictly spoken phrases must match a dictionary entry.');
    matching.append(c.row('Fuzzy matching', c.toggle(store.get().dictionary_fuzzy, (v) => {
        return store.save({ dictionary_fuzzy: v });
    }), 'Allow near-matches when recognizing dictionary words \u2014 one typo in a word of six or more letters still rewrites to the dictionary spelling'));
    root.append(matching);
    if (entries === null) {
        list.setAttribute('data-skeleton-template', 'table');
        skeletonHandoff(list, () => store.host.getDictionary().then((loaded) => {
            entries = loaded;
            buildList(); // append-only: leaves the overlay to the handoff
        }));
    }
    else {
        renderList();
    }
}
export function register() {
    registerPage({ id: 'dictionary', title: 'Dictionary', nav: true, render });
}
