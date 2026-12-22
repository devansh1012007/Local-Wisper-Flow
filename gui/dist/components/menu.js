/** Dynamic menus — `openMenuAt(trigger, items, onSelect)`.
 *
 *  Builds a `.menu` panel, wires `trigger[data-menu]`, inserts the panel
 *  right after the trigger, then dispatches a synthetic click on the trigger
 *  (pointer at the trigger's centre) so the origin-menu module opens it with
 *  the correct `--origin-x/--origin-y`. If origin-menu is not attached to
 *  this dynamic pair, a direct-open fallback positions the panel below the
 *  trigger and adds `.is-open`, with minimal keyboard support (Escape,
 *  arrows). Selection is always delegated here — origin-menu never knows
 *  about `onSelect`. */
import { iconEl } from './icons.js';
let menuSeq = 0;
export function openMenuAt(trigger, items, onSelect) {
    // Replace a previous dynamic panel for this trigger, if any.
    const prev = trigger.nextElementSibling;
    if (prev instanceof HTMLElement && prev.hasAttribute('data-menu-dynamic')) {
        prev.remove();
    }
    trigger.setAttribute('data-menu', '');
    trigger.setAttribute('aria-haspopup', 'menu');
    trigger.setAttribute('aria-expanded', 'false');
    const panel = document.createElement('div');
    panel.className = 'menu';
    panel.id = `menu-${(menuSeq += 1)}`;
    panel.setAttribute('role', 'menu');
    panel.setAttribute('data-menu-dynamic', '');
    trigger.setAttribute('aria-controls', panel.id);
    for (const spec of items) {
        const item = document.createElement('button');
        item.type = 'button';
        item.className = 'menu__item' + (spec.danger === true ? ' menu__item--danger' : '');
        item.setAttribute('role', 'menuitem');
        item.dataset.value = spec.value;
        if (spec.icon !== undefined) {
            const iconHost = document.createElement('span');
            iconHost.className = 'menu__icon';
            iconHost.setAttribute('aria-hidden', 'true');
            iconHost.appendChild(iconEl(spec.icon));
            item.appendChild(iconHost);
        }
        const label = document.createElement('span');
        label.className = 'menu__label';
        label.textContent = spec.label;
        item.appendChild(label);
        panel.appendChild(item);
    }
    let fallbackActive = false;
    const closeFallback = () => {
        panel.classList.remove('is-open');
        trigger.setAttribute('aria-expanded', 'false');
        panel.remove(); // this panel only ever existed for this dynamic open
    };
    // Delegated selection — fires whether or not origin-menu is attached.
    panel.addEventListener('click', (e) => {
        const target = e.target;
        if (!(target instanceof Element))
            return;
        const item = target.closest('.menu__item');
        if (!(item instanceof HTMLElement))
            return; // dataset lives on HTMLElement
        const value = item.dataset.value;
        if (value === undefined)
            return;
        onSelect(value);
        if (fallbackActive)
            closeFallback();
    });
    const onPanelKeydown = (e) => {
        if (e.key === 'Escape') {
            e.preventDefault();
            closeFallback();
            trigger.focus();
            return;
        }
        if (e.key !== 'ArrowDown' && e.key !== 'ArrowUp')
            return;
        e.preventDefault();
        const list = Array.from(panel.querySelectorAll('.menu__item:not([aria-disabled="true"])'));
        if (list.length === 0)
            return;
        const active = document.activeElement;
        const idx = active instanceof HTMLElement ? list.indexOf(active) : -1;
        const delta = e.key === 'ArrowDown' ? 1 : -1;
        const next = list[(idx + delta + list.length) % list.length];
        if (next !== undefined)
            next.focus();
    };
    const openFallback = () => {
        const rect = trigger.getBoundingClientRect();
        panel.style.position = 'fixed';
        panel.style.left = `${rect.left}px`;
        panel.style.top = `${rect.bottom + 6}px`;
        panel.classList.add('is-open');
        trigger.setAttribute('aria-expanded', 'true');
        // keep the panel inside the viewport
        const over = rect.left + panel.offsetWidth - (window.innerWidth - 8);
        if (over > 0)
            panel.style.left = `${Math.max(8, rect.left - over)}px`;
        const firstItem = panel.querySelector('.menu__item:not([aria-disabled="true"])');
        if (firstItem !== null)
            firstItem.focus();
        panel.addEventListener('keydown', onPanelKeydown);
    };
    trigger.after(panel);
    // Ask origin-menu to open from the trigger's centre — it records pointer
    // origin from the click coordinates. A module listening via delegation
    // reacts synchronously, so by the time dispatchEvent returns an attached
    // module has already added .is-open.
    const r = trigger.getBoundingClientRect();
    trigger.dispatchEvent(new MouseEvent('click', {
        bubbles: true,
        cancelable: true,
        detail: 1,
        button: 0,
        clientX: r.left + r.width / 2,
        clientY: r.top + r.height / 2,
    }));
    if (!panel.classList.contains('is-open')) {
        fallbackActive = true; // origin-menu not attached to this pair
        openFallback();
    }
}
