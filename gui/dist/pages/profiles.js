/** Profiles — per-app paste behavior (chord + tone). Owner: W2-B6.
 *
 *  DATA HONESTY: the HostBridge is read-only this wave — there is no
 *  saveProfiles — so Add/Delete mutate an in-memory module-level copy that
 *  lives for the session (the toolbar badge says so when the host is the
 *  mock). The frozen host model (AppProfile) carries only match/chord/tone;
 *  the "App name" from the add dialog has no field to live in, so it is
 *  kept beside the copy here — session-only, exactly like the edits.
 *
 *  TABLE EXPAND GAP: same as snippets.ts — expand.ts binds only direct-child
 *  details (ledger rows), so this page ships the aria-expanded fallback
 *  toggle for table rows; see the full note in snippets.ts. */
import { registerPage } from '../router.js';
import { c } from '../components/index.js';
import { store } from '../settings/store.js';
import { skeletonHandoff, openDialog, closeDialog, initAll } from '../interactions/index.js';
/** Working copy; adopted from the host on first load, then page-owned. */
let profiles = null;
/** Id sequence for session-added entries (host ids are p1..pN — no clash). */
let idSeq = 0;
/** Hidden dialog host from the last open — removed when a new one opens. */
let dialogHost = null;
const PASTE_CHORDS = ['Ctrl+V', 'Ctrl+Shift+V', 'Shift+Insert'];
const TONES = ['default', 'soft', 'none'];
const TONE_LABELS = {
    default: 'Default',
    soft: 'Soft',
    none: 'None',
};
/** Narrow a select's string value back to the tone union — no casts. */
function asTone(v) {
    switch (v) {
        case 'soft':
        case 'none':
            return v;
        default:
            return 'default';
    }
}
function nextId() {
    idSeq += 1;
    return `prof-${idSeq}`;
}
/* ---- render ------------------------------------------------------------- */
function render(root) {
    const sec = c.section('App profiles', 'Per-app paste behavior — some apps need a different paste chord or tone.');
    /* ---- toolbar: count · add -------------------------------------------- */
    const toolbar = document.createElement('div');
    toolbar.className = 'profiles-toolbar';
    const countEl = document.createElement('span');
    countEl.className = 'profiles-toolbar__count muted';
    countEl.textContent = '…';
    toolbar.append(countEl);
    if (store.hostKind === 'mock') {
        toolbar.append(c.statusBadge('idle', 'Demo data — edits live for this session'));
    }
    toolbar.append(c.button('Add profile', () => {
        openAddDialog();
    }, { variant: 'primary', icon: 'plus' }));
    /* ---- list behind a skeleton handoff ---------------------------------- */
    const listHost = document.createElement('div');
    listHost.setAttribute('data-skeleton-template', 'table');
    // Stable content box INSIDE the handoff container (see snippets.ts).
    const listBox = document.createElement('div');
    listBox.className = 'profiles-list';
    listHost.append(listBox);
    skeletonHandoff(listHost, async () => {
        if (profiles === null) {
            const entries = await store.host.getProfiles();
            profiles = entries.map((p) => ({ profile: { ...p }, name: '' }));
        }
        paint();
    });
    sec.append(toolbar, listHost);
    root.append(sec);
    /* ---- painting ---------------------------------------------------------- */
    function paint() {
        const list = profiles ?? [];
        countEl.textContent = `${list.length} profile${list.length === 1 ? '' : 's'}`;
        listBox.replaceChildren(list.length === 0
            ? c.emptyState('users', 'No profiles yet', 'Without a profile, apps use the default paste chord.')
            : buildTable(list));
        initAll(sec); // late content: magnets + row toggles re-attach
    }
    function buildTable(rows) {
        const tbl = c.table([
            { key: 'app', label: 'App' },
            { key: 'chord', label: 'Paste chord', mono: true, width: '150px' },
            { key: 'tone', label: 'Tone', width: '90px' },
            { key: 'chev', label: '', width: '56px' }, // chevron column
        ], rows.map((entry) => ({
            id: entry.profile.id,
            cells: {
                app: entry.name !== '' ? entry.name : entry.profile.match,
                chord: entry.profile.pasteChord,
                tone: TONE_LABELS[entry.profile.toneProfile],
                chev: '',
            },
            expandDetail: () => detailFor(entry),
        })));
        bindRowToggles(tbl);
        return tbl;
    }
    function detailFor(entry) {
        const box = document.createElement('div');
        box.className = 'profiles-detail';
        const match = document.createElement('code');
        match.className = 'profiles-detail__match';
        match.textContent = entry.profile.match; // the full match string
        const helper = document.createElement('p');
        helper.className = 'profiles-detail__helper';
        helper.textContent = 'Matched against the focused window title/class';
        const del = c.button('Delete profile', () => {
            if (profiles === null)
                return;
            profiles = profiles.filter((p) => p.profile.id !== entry.profile.id);
            paint();
        }, { variant: 'quiet', icon: 'trash' });
        box.append(match, helper, del);
        return box;
    }
    /* ---- the add dialog (stage-focus contract) ----------------------------- */
    function openAddDialog() {
        if (dialogHost !== null)
            dialogHost.remove(); // hidden leftover, if any
        const dlg = document.createElement('div');
        dlg.setAttribute('data-dialog', '');
        dlg.className = 'profiles-dialog';
        const scrim = document.createElement('div');
        scrim.className = 'dialog__scrim';
        const panel = document.createElement('div');
        panel.className = 'dialog__panel';
        panel.setAttribute('role', 'dialog');
        panel.setAttribute('aria-modal', 'true');
        panel.setAttribute('aria-label', 'Add app profile');
        const title = document.createElement('h3');
        title.className = 'profiles-dialog__title';
        title.textContent = 'Add app profile';
        const form = document.createElement('form');
        form.className = 'profiles-dialog__form';
        form.noValidate = true; // page-owned messages, not browser bubbles
        const nameInput = c.input('', () => undefined, {
            id: 'profiles-add-name',
            placeholder: 'Slack',
            width: '100%',
        });
        const matchInput = c.input('', () => undefined, {
            id: 'profiles-add-match',
            mono: true,
            placeholder: 'Slack',
            width: '100%',
        });
        let chord = 'Ctrl+V';
        const chordSel = c.select(chord, PASTE_CHORDS.map((v) => ({ value: v, label: v })), (v) => { chord = v; });
        chordSel.classList.add('profiles-dialog__chord'); // mono label (css)
        let tone = 'default';
        const toneSel = c.select(tone, TONES.map((v) => ({ value: v, label: TONE_LABELS[v] })), (v) => { tone = v; });
        const errHost = document.createElement('div');
        errHost.className = 'profiles-dialog__err';
        errHost.setAttribute('aria-live', 'polite');
        const cancel = c.button('Cancel', () => undefined, { variant: 'quiet' });
        cancel.setAttribute('data-dialog-close', ''); // always safe to dismiss
        const add = c.button('Add', () => undefined, { variant: 'primary' });
        add.type = 'submit';
        const actions = document.createElement('div');
        actions.className = 'profiles-dialog__actions';
        actions.append(cancel, add);
        form.append(field('App name', nameInput, 'profiles-add-name'), field('Match string', matchInput, 'profiles-add-match'), field('Paste chord', chordSel), field('Tone', toneSel), errHost, actions);
        form.addEventListener('submit', (e) => {
            e.preventDefault();
            const name = nameInput.value.trim();
            const match = matchInput.value.trim();
            const list = profiles ?? [];
            let errWord = '';
            let focusTarget = null;
            if (name === '') {
                errWord = 'Enter an app name';
                focusTarget = nameInput;
            }
            else if (match === '') {
                errWord = 'Enter a match string';
                focusTarget = matchInput;
            }
            else if (list.some((p) => p.profile.match.toLowerCase() === match.toLowerCase())) {
                errWord = 'Match string already exists';
                focusTarget = matchInput;
            }
            if (errWord !== '') {
                errHost.replaceChildren(c.statusBadge('err', errWord));
                if (focusTarget !== null)
                    focusTarget.focus();
                return; // invalid: the dialog stays staged open
            }
            const next = profiles ?? [];
            next.push({ profile: { id: nextId(), match, pasteChord: chord, toneProfile: asTone(tone) }, name });
            profiles = next; // in-memory add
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
        wrap.className = 'profiles-field';
        const label = document.createElement('label');
        label.className = 'profiles-field__label';
        label.textContent = labelText;
        if (forId !== undefined)
            label.htmlFor = forId;
        wrap.append(label, control);
        return wrap;
    }
    /* ---- table-row expand fallback (header note) --------------------------- */
    function bindRowToggles(tbl) {
        tbl.querySelectorAll('tr[data-expand]').forEach((node) => {
            if (node instanceof HTMLTableRowElement)
                bindRowToggle(node);
        });
    }
}
/** Shared fallback toggle — identical to the one in snippets.ts (both notes
 *  explain why it exists and when it can go). */
function bindRowToggle(tr) {
    const flip = () => {
        tr.setAttribute('aria-expanded', tr.getAttribute('aria-expanded') === 'true' ? 'false' : 'true');
    };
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
    registerPage({ id: 'profiles', title: 'Profiles', nav: true, render });
}
