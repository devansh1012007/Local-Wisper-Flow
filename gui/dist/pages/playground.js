/** Playground — the nine micro-interactions, demoable in place. The tabnav
 *  twin reuses the shell's .tabnav styles (home.css) so the pill glides the
 *  same way it does in the topbar. Wave B deepens this file. */
import { registerPage } from '../router.js';
import { c } from '../components/index.js';
import { openDialog } from '../interactions/index.js';
/** Demo blocks are styled inline: pages/playground.css is Wave-B owned. */
function demoBlock(caption) {
    const block = document.createElement('div');
    const cap = document.createElement('div');
    cap.className = 'muted';
    cap.style.fontSize = 'var(--text-sm)';
    cap.style.marginBottom = 'var(--space-2)';
    cap.textContent = caption;
    block.append(cap);
    return block;
}
function render(root) {
    const sec = c.section('Interaction playground', 'The nine micro-interactions, live.');
    const list = document.createElement('div');
    list.style.display = 'grid';
    list.style.gap = 'var(--space-5)';
    // 1 — magnetic
    const b1 = demoBlock('1 · Magnetic — the control leans toward the cursor');
    b1.append(c.button('Magnetic', () => undefined, { variant: 'ghost' }));
    // 2 — tab pill (mini tabnav twin; clicking moves .is-active)
    const b2 = demoBlock('2 · Tab pill — one indicator glides between tabs');
    const mini = document.createElement('nav');
    mini.className = 'tabnav tabnav--demo';
    mini.setAttribute('role', 'tablist');
    mini.setAttribute('aria-label', 'Playground demo');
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
    const pillNote = document.createElement('div');
    pillNote.className = 'muted';
    pillNote.style.marginTop = 'var(--space-2)';
    pillNote.textContent = 'The pill is one element; the tabs never move.';
    b2.append(mini, pillNote);
    // 3 — expand in place (the same element grows)
    const b3 = demoBlock('3 · Expand — the row grows in place');
    const chevron = document.createElement('span');
    chevron.className = 'muted';
    chevron.textContent = '▸';
    b3.append(c.row('Click to expand', chevron, undefined, {
        expandable: {
            renderDetail: () => {
                const d = document.createElement('div');
                d.textContent = 'Expanded in place — same element, no navigation.';
                return d;
            },
        },
    }));
    // 4 — rubber band (scroll past the edge)
    const b4 = demoBlock('4 · Rubber band — past the edge it stretches, then snaps back');
    const box = document.createElement('div');
    box.setAttribute('data-rubber', '');
    box.style.height = '120px';
    box.style.overflowY = 'auto';
    box.style.border = '1px solid var(--c-hairline)';
    box.style.borderRadius = 'var(--radius-sm)';
    box.style.padding = 'var(--space-2) var(--space-3)';
    const items = document.createElement('ul');
    for (let i = 1; i <= 20; i++) {
        const li = document.createElement('li');
        li.textContent = `Item ${i}`;
        li.style.padding = '2px 0';
        items.append(li);
    }
    box.append(items);
    b4.append(box);
    // 5 — reveal mask
    const b5 = demoBlock('5 · Reveal mask — content sweeps in through a gradient');
    const rv = document.createElement('div');
    rv.setAttribute('data-reveal', '');
    rv.textContent = 'Mask sweep, not an opacity pop.';
    rv.style.border = '1px solid var(--c-hairline)';
    rv.style.borderRadius = 'var(--radius-sm)';
    rv.style.padding = 'var(--space-3)';
    b5.append(rv);
    // 6 — stage focus (dialog); stage-focus handles Escape + scrim
    const b6 = demoBlock('6 · Stage focus — the dialog owns the stage');
    b6.append(c.button('Open dialog', () => {
        const dlg = document.createElement('div');
        dlg.setAttribute('data-dialog', '');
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
        body.textContent = 'Background layers dim and blur while focus stays trapped here.';
        const gotIt = c.button('Got it', () => undefined, { variant: 'primary' });
        gotIt.setAttribute('data-dialog-close', '');
        panel.append(title, body, gotIt);
        dlg.append(scrim, panel);
        document.body.append(dlg);
        openDialog(dlg);
    }, { variant: 'ghost' }));
    list.append(b1, b2, b3, b4, b5, b6);
    const more = document.createElement('p');
    more.className = 'muted';
    more.textContent =
        'Skeleton, origin-menu and crossfade-icon show up across the app — wherever data loads, menus open and the status icon changes.';
    sec.append(list, more);
    root.append(sec);
}
export function register() {
    registerPage({ id: 'playground', title: 'Playground', nav: true, render });
}
