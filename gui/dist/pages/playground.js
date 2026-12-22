/** Playground — the nine micro-interactions, each in its own hairline
 *  section with a one-line note and a working demo. Owner: pages agent
 *  (Wave B). Demo styles live in styles/pages/playground.css — nothing is
 *  inline.
 *
 *  Router note: the router re-runs initAll(root) after render, so every
 *  data-attribute below attaches automatically. The tab-pill demo shows
 *  the pill gliding on plain .is-active toggling — no route change. */
import { registerPage } from '../router.js';
import { c, iconEl } from '../components/index.js';
import { skeletonHandoff, setIconState, openDialog } from '../interactions/index.js';
/** One-shot demo timers from a previous render (the skeleton demo's
 *  artificial wait). Cleared at the top of every render so an old timer can
 *  never touch the fresh DOM; a timer that fires after a route change only
 *  appends rows into a detached node — self-resolving, exactly like the
 *  skeleton module's own post-detach fade. */
let demoTimers = [];
/** One demo section: h3 + one-line muted note (a grid row) + the stage. */
function demo(title, note) {
    const sec = document.createElement('section');
    sec.className = 'pg-demo';
    sec.setAttribute('data-reveal', '');
    const h = document.createElement('h3');
    h.className = 'pg-demo__title';
    h.textContent = title;
    const n = document.createElement('p');
    n.className = 'pg-demo__note';
    n.textContent = note;
    const stage = document.createElement('div');
    stage.className = 'pg-demo__stage';
    sec.append(h, n, stage);
    return { sec, stage };
}
/** The staged-focus demo host (a [data-dialog] is hidden until opened). */
function stagedDialog() {
    const host = document.createElement('div');
    host.setAttribute('data-dialog', '');
    const scrim = document.createElement('div');
    scrim.className = 'dialog__scrim';
    const panel = document.createElement('div');
    panel.className = 'dialog__panel';
    panel.setAttribute('role', 'dialog');
    panel.setAttribute('aria-modal', 'true');
    panel.setAttribute('aria-label', 'Staged focus');
    const title = document.createElement('h3');
    title.textContent = 'Staged focus';
    const body = document.createElement('p');
    body.textContent =
        'Background dims and blurs; the dialog keeps full contrast. Focus is trapped until dismissed.';
    const note = document.createElement('p');
    note.className = 'pg-dialog__note';
    note.textContent = 'Escape, scrim click, or the button closes.';
    const gotIt = c.button('Got it', () => undefined, { variant: 'primary' });
    gotIt.setAttribute('data-dialog-close', '');
    panel.append(title, body, note, gotIt);
    host.append(scrim, panel);
    return host;
}
function render(root) {
    // previous render's demo timers must not touch the fresh DOM
    for (const t of demoTimers)
        window.clearTimeout(t);
    demoTimers = [];
    const sec = c.section('Interaction playground', 'The nine micro-interactions, live.');
    const list = document.createElement('div');
    list.className = 'pg-list';
    // 1 — magnetic: ghost + quiet lean toward the cursor; primary stays put
    const d1 = demo('Magnetic buttons', 'Ghost and quiet controls lean toward the cursor \u2014 primary buttons stay put.');
    d1.stage.append(c.button('Ghost', () => undefined, { variant: 'ghost' }), c.button('Quiet', () => undefined, { variant: 'quiet' }));
    // 2 — tab pill glide (no router involved — see the click handler note)
    const d2 = demo('Tab pill glide', 'One indicator glides between tabs; the tabs never move.');
    const mini = document.createElement('nav');
    mini.className = 'tabnav tabnav--demo';
    mini.setAttribute('role', 'tablist');
    mini.setAttribute('aria-label', 'Playground demo tabs');
    const pill = document.createElement('span');
    pill.className = 'tab-pill';
    pill.setAttribute('aria-hidden', 'true');
    mini.append(pill);
    ['demo-1', 'demo-2', 'demo-3'].forEach((id, i) => {
        const tab = document.createElement('button');
        tab.setAttribute('role', 'tab');
        tab.setAttribute('data-tab', id);
        tab.setAttribute('aria-selected', i === 0 ? 'true' : 'false');
        if (i === 0)
            tab.classList.add('is-active');
        tab.textContent = `Tab ${i + 1}`;
        mini.append(tab);
    });
    // initTabPills (via initAll) wires its own delegated strip listener, which
    // re-measures one task after ANY [data-tab] click — so plain .is-active
    // toggling here is all it takes; the router is never involved.
    mini.addEventListener('click', (ev) => {
        const hit = ev.target instanceof Element ? ev.target.closest('[data-tab]') : null;
        if (!hit)
            return;
        mini.querySelectorAll('[data-tab]').forEach((tab) => {
            const on = tab === hit;
            tab.classList.toggle('is-active', on);
            tab.setAttribute('aria-selected', on ? 'true' : 'false');
        });
    });
    d2.stage.append(mini);
    // 3 — skeleton handoff, re-runnable from the button
    const d3 = demo('Skeleton handoff', 'The loading state is shaped like the final content; the swap happens at identical geometry.');
    d3.stage.classList.add('pg-demo__stage--col');
    const loadList = document.createElement('div');
    loadList.className = 'pg-load';
    loadList.setAttribute('data-skeleton', '');
    loadList.setAttribute('data-skeleton-template', 'rows');
    const loadRows = () => {
        // fresh rows every run — the handoff overlay hides the old ones meanwhile
        loadList.querySelectorAll('.pg-load__row').forEach((row) => row.remove());
        for (let i = 1; i <= 4; i++) {
            const row = document.createElement('div');
            row.className = 'pg-load__row';
            const label = document.createElement('span');
            label.textContent = `Row ${i}`;
            const value = document.createElement('span');
            value.className = 'pg-load__value';
            value.textContent = 'loaded';
            row.append(label, value);
            loadList.append(row);
        }
    };
    const load = () => new Promise((resolve) => {
        // artificial 900ms wait so the shimmer is actually visible
        demoTimers.push(window.setTimeout(() => {
            loadRows();
            resolve();
        }, 900));
    });
    skeletonHandoff(loadList, load);
    d3.stage.append(c.button('Reload data', () => {
        skeletonHandoff(loadList, load);
    }, { variant: 'ghost' }), loadList);
    // 4 — origin-aware menu
    const d4 = demo('Origin-aware menu', 'The menu opens from wherever you clicked \u2014 scale and fade start at the pointer.');
    d4.stage.append(c.select('one', [
        { value: 'one', label: 'Item one' },
        { value: 'two', label: 'Item two' },
        { value: 'three', label: 'Item three' },
    ], () => undefined, { id: 'pg-origin-menu' }));
    // 5 — expand the same element: two rows, one group
    const d5 = demo('Expand the same element', 'The row itself grows to show its detail \u2014 one per group stays open.');
    d5.stage.classList.add('pg-demo__stage--col');
    const group = document.createElement('div');
    group.className = 'pg-rows';
    const expandRow = (label, detail) => {
        const hint = document.createElement('span');
        hint.className = 'pg-expand__hint';
        hint.textContent = 'Detail';
        const row = c.row(label, hint, undefined, {
            expandable: {
                renderDetail: () => {
                    const p = document.createElement('p');
                    p.className = 'pg-expand__detail';
                    p.textContent = detail;
                    return p;
                },
            },
        });
        // Shared group → accordion (expand.ts collapses the sibling). c.row's
        // options.id would mint identical DOM ids on both rows, so the group
        // is set directly instead.
        row.setAttribute('data-expand-group', 'pg-expand');
        group.append(row);
    };
    expandRow('Row one', 'The same element grows in place \u2014 height animates, neighbors shift, nothing navigates.');
    expandRow('Row two', 'Opening this row folds the other one \u2014 only one detail per group stays open.');
    d5.stage.append(group);
    // 6 — crossfade icon with blur: idle → listening → done
    const d6 = demo('Crossfade icon with blur', 'State changes crossfade both layers through a 2px blur pulse.');
    const iconHost = document.createElement('span');
    iconHost.className = 'pg-icon';
    iconHost.setAttribute('data-icon-swap', '');
    iconHost.setAttribute('data-icon-state', 'idle');
    iconHost.setAttribute('data-icon-size', '24');
    const states = [
        { state: 'idle', icon: 'mic' },
        { state: 'listening', icon: 'volume' },
        { state: 'done', icon: 'check' },
    ];
    for (const s of states) {
        const svg = iconEl(s.icon);
        svg.setAttribute('data-icon-state', s.state);
        iconHost.append(svg);
    }
    d6.stage.append(iconHost);
    for (const s of states) {
        d6.stage.append(c.button(s.state.charAt(0).toUpperCase() + s.state.slice(1), () => {
            setIconState(iconHost, s.state);
        }, { variant: 'ghost' }));
    }
    // 7 — rubber band past the edge
    const d7 = demo('Rubber band past the edge', 'Scroll or drag past the top edge \u2014 the box stretches, then snaps back.');
    const box = document.createElement('div');
    box.className = 'pg-rubber';
    box.setAttribute('data-rubber', '');
    const items = document.createElement('ul');
    for (let i = 1; i <= 18; i++) {
        const li = document.createElement('li');
        li.textContent = `Item ${i}`;
        items.append(li);
    }
    box.append(items);
    d7.stage.append(box);
    // 8 — reveal with mask, re-runnable from the button
    const d8 = demo('Reveal with mask', 'Content sweeps in through a gradient mask \u2014 never an opacity pop.');
    const block = document.createElement('div');
    block.className = 'pg-reveal';
    block.setAttribute('data-reveal', '');
    const main = document.createElement('span');
    main.textContent = 'This block sweeps in through a mask.';
    const sub = document.createElement('span');
    sub.className = 'pg-reveal__sub';
    sub.textContent = 'No opacity pop, no layout shift \u2014 only the mask moves.';
    block.append(main, sub);
    d8.stage.append(block, c.button('Re-reveal', () => {
        // Documented re-run: the module's IntersectionObserver is one-shot per
        // element (a WeakSet guard), so the page replays the sweep by hand —
        // snap to the closed mask with transitions suppressed, then re-add
        // .is-revealed two frames later so the 400ms sweep replays. Under
        // reduced motion the reveal-hidden mask CSS does not exist and this
        // is a visual no-op (the content simply stays visible).
        block.classList.remove('is-revealed');
        block.classList.add('reveal-hidden'); // kept from init; idempotent
        block.style.transition = 'none';
        void block.offsetWidth; // commit the closed mask, no close sweep
        block.style.transition = '';
        requestAnimationFrame(() => {
            requestAnimationFrame(() => block.classList.add('is-revealed'));
        });
    }, { variant: 'ghost' }));
    // 9 — stage the focus: the dialog owns the stage
    const d9 = demo('Focus staging (dialog demo)', 'The background dims and blurs; the dialog keeps full contrast.');
    const dialogHost = stagedDialog();
    d9.stage.append(c.button('Open dialog', () => {
        openDialog(dialogHost);
    }, { variant: 'ghost' }));
    list.append(d1.sec, d2.sec, d3.sec, d4.sec, d5.sec, d6.sec, d7.sec, d8.sec, d9.sec);
    sec.append(list);
    root.append(sec);
    // The demo dialog host lives in the PAGE ROOT: a route change replaces
    // #page-root and with it this hidden host — no ghost overlays across
    // pages. openDialog() lifts it to <body> while open and restores it on
    // close (stage-focus.ts owns that dance).
    root.append(dialogHost);
}
export function register() {
    // hash-only by design (#/playground): the playground is a dev surface, not
    // a destination — it stays out of the top strip. Reachable from About.
    registerPage({ id: 'playground', title: 'Playground', nav: false, render });
}
