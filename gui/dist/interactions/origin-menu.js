/** origin-menu — menus scale in from the exact pointer origin (micro-interaction 4).
 *
 * MARKUP CONTRACT (select component, theme switcher, shell "More" menu):
 *   <button data-menu aria-expanded="false" aria-controls="panel-id">Trigger</button>
 *   <div class="menu" id="panel-id">
 *     <button class="menu__item" role="menuitem">Option</button> …
 *   </div>
 *   - panel: the element referenced by aria-controls, else the next element
 *     sibling carrying class .menu.
 *   - items: elements with class .menu__item (buttons preferred so Enter and
 *     Space activate natively); role="menuitem" and tabindex are added here if
 *     missing, so authors may omit them.
 *   - components.css owns the visual chrome of .menu (surface, border, item
 *     padding) and MUST NOT set `display`, `position` or animations on .menu —
 *     this module owns show/hide, fixed positioning and the origin animation.
 *   - while any menu is open, body gets .menu-open (the magnetic module
 *     suppresses attraction; stage-focus may dim the background).
 */
import { clamp, motionOkay } from './motion.js';
/** Triggers already wired (re-init safe). */
const armed = new WeakSet();
/** Pending fade-out timer per panel, cancelled if the panel re-opens. */
const closeTimers = new WeakMap();
/** At most one menu is open at a time. */
let open = null;
let typeBuffer = '';
let typeAt = 0;
const TYPEAHEAD_MS = 300;
const CLOSE_MS = 140;
const OPEN_GAP = 4;
const VIEWPORT_MARGIN = 8;
function findPanel(trigger) {
    const id = trigger.getAttribute('aria-controls');
    if (id) {
        const byId = document.getElementById(id);
        if (byId)
            return byId;
    }
    // fallback: the next sibling that carries .menu
    let sib = trigger.nextElementSibling;
    while (sib) {
        if (sib instanceof HTMLElement && sib.classList.contains('menu'))
            return sib;
        sib = sib.nextElementSibling;
    }
    return null;
}
function focusItem(items, index) {
    const it = items[index];
    if (!it)
        return;
    // INVARIANT: roving focus — exactly the current item is tabbable.
    for (const other of items)
        other.tabIndex = -1;
    it.tabIndex = 0;
    it.focus();
}
function ownsFocus(m) {
    const a = document.activeElement;
    return a === m.trigger || (a instanceof Node && m.panel.contains(a));
}
function openMenu(trigger, px, py, focusLast) {
    if (open && open.trigger === trigger)
        return;
    closeMenu(false); // one menu at a time
    const panel = findPanel(trigger);
    if (!panel)
        return; // incomplete markup — nothing to open
    // Re-open during fade-out: cancel the pending hide of this panel.
    const pending = closeTimers.get(panel);
    if (pending !== undefined) {
        window.clearTimeout(pending);
        closeTimers.delete(panel);
        panel.classList.remove('is-closing');
    }
    const items = Array.from(panel.querySelectorAll('.menu__item')).filter((i) => i instanceof HTMLElement);
    // ARIA fixups — the class-based contract means authors may omit the roles.
    if (panel.getAttribute('role') !== 'menu')
        panel.setAttribute('role', 'menu');
    if (!trigger.hasAttribute('aria-haspopup'))
        trigger.setAttribute('aria-haspopup', 'menu');
    for (const it of items) {
        if (it.getAttribute('role') !== 'menuitem')
            it.setAttribute('role', 'menuitem');
        it.tabIndex = -1;
    }
    // --- fixed positioning: flip above on bottom overflow, shift left on right
    //     overflow, clamp height so long menus scroll inside ---
    panel.style.visibility = 'hidden'; // measure with no flash
    panel.classList.add('is-open');
    const pw = panel.offsetWidth;
    const ph = panel.offsetHeight;
    const tr = trigger.getBoundingClientRect();
    const below = window.innerHeight - tr.bottom - OPEN_GAP - VIEWPORT_MARGIN;
    const above = tr.top - OPEN_GAP - VIEWPORT_MARGIN;
    const putBelow = ph <= below || below >= above;
    const maxH = Math.max(putBelow ? below : above, 48);
    const top = putBelow ? tr.bottom + OPEN_GAP : tr.top - OPEN_GAP - Math.min(ph, maxH);
    let left = tr.left;
    const maxLeft = window.innerWidth - VIEWPORT_MARGIN - pw;
    if (left > maxLeft)
        left = Math.max(VIEWPORT_MARGIN, maxLeft);
    panel.style.top = `${Math.round(top)}px`;
    panel.style.left = `${Math.round(left)}px`;
    panel.style.maxHeight = `${Math.round(maxH)}px`;
    // --- origin: the exact pointer, or the trigger center for keyboard opens ---
    const ox = px === null ? tr.left + tr.width / 2 - left : px - left;
    const oy = py === null ? tr.top + tr.height / 2 - top : py - top;
    panel.style.setProperty('--origin-x', `${Math.round(clamp(ox, 0, pw))}px`);
    panel.style.setProperty('--origin-y', `${Math.round(clamp(oy, 0, ph))}px`);
    panel.style.visibility = '';
    open = { trigger, panel, items };
    trigger.setAttribute('aria-expanded', 'true');
    document.body.classList.add('menu-open');
    installDocListeners();
    if (px === null && items.length > 0) {
        focusItem(items, focusLast ? items.length - 1 : 0);
    }
}
function closeMenu(returnFocus) {
    const m = open;
    if (!m)
        return;
    open = null;
    uninstallDocListeners();
    document.body.classList.remove('menu-open');
    typeBuffer = '';
    m.trigger.setAttribute('aria-expanded', 'false');
    for (const it of m.items)
        it.tabIndex = -1;
    if (returnFocus)
        m.trigger.focus();
    const panel = m.panel;
    const finish = () => {
        closeTimers.delete(panel);
        panel.classList.remove('is-open', 'is-closing');
        panel.style.top = '';
        panel.style.left = '';
        panel.style.maxHeight = '';
        panel.style.visibility = '';
        panel.style.removeProperty('--origin-x');
        panel.style.removeProperty('--origin-y');
    };
    if (motionOkay()) {
        // scale back toward the SAME origin, then drop .is-open (140ms)
        panel.classList.add('is-closing');
        closeTimers.set(panel, window.setTimeout(finish, CLOSE_MS));
    }
    else {
        finish(); // reduced motion: straight to the hidden state
    }
}
function onDocKeydown(e) {
    const m = open;
    if (!m)
        return;
    if (e.key === 'Escape') {
        e.preventDefault();
        closeMenu(true);
        return;
    }
    if (e.key === 'Tab') {
        // let Tab continue naturally from the trigger (or wherever focus was)
        closeMenu(ownsFocus(m));
        return;
    }
    if (!ownsFocus(m))
        return; // another control owns the keystroke
    if (e.key === 'ArrowDown' || e.key === 'ArrowUp' || e.key === 'Home' || e.key === 'End') {
        e.preventDefault();
        if (m.items.length === 0)
            return;
        const active = document.activeElement;
        const cur = active instanceof HTMLElement ? m.items.indexOf(active) : -1;
        let next;
        if (e.key === 'Home')
            next = 0;
        else if (e.key === 'End')
            next = m.items.length - 1;
        else if (e.key === 'ArrowDown')
            next = cur < 0 ? 0 : (cur + 1) % m.items.length;
        else
            next = cur < 0 ? m.items.length - 1 : (cur - 1 + m.items.length) % m.items.length;
        focusItem(m.items, next);
        return;
    }
    if (e.key === 'Enter' || e.key === ' ') {
        // Non-activatable menuitems need a synthetic select; real buttons and
        // links fire their own click.
        const el = document.activeElement;
        if (el instanceof HTMLElement &&
            el.classList.contains('menu__item') &&
            !(el instanceof HTMLButtonElement) &&
            !(el instanceof HTMLAnchorElement)) {
            e.preventDefault();
            el.click();
        }
        return;
    }
    if (e.key.length === 1 && !e.ctrlKey && !e.metaKey && !e.altKey) {
        // typeahead: letters within 300ms jump to the first matching item
        const now = Date.now();
        typeBuffer =
            now - typeAt > TYPEAHEAD_MS ? e.key.toLowerCase() : typeBuffer + e.key.toLowerCase();
        typeAt = now;
        const hit = m.items.find((it) => (it.textContent ?? '').trim().toLowerCase().startsWith(typeBuffer));
        if (hit) {
            e.preventDefault();
            focusItem(m.items, m.items.indexOf(hit));
        }
    }
}
function onDocPointerdown(e) {
    const m = open;
    if (!m)
        return;
    const t = e.target;
    if (!(t instanceof Node))
        return;
    if (m.panel.contains(t) || m.trigger.contains(t))
        return; // trigger toggles itself
    closeMenu(false);
}
function onDocClick(e) {
    const m = open;
    if (!m)
        return;
    const t = e.target;
    if (!(t instanceof Element))
        return;
    if (m.trigger.contains(t))
        return; // the trigger's own click handler toggles
    if (m.panel.contains(t) && t.closest('.menu__item')) {
        closeMenu(true); // selection closes, focus returns to the trigger
    }
}
function onResize() {
    closeMenu(false);
}
function onScroll(e) {
    const m = open;
    if (!m)
        return;
    // the panel's own inner scroll must not close it
    if (e.target instanceof Node && m.panel.contains(e.target))
        return;
    closeMenu(false);
}
/** Single delegated listener set, installed only while a menu is open. */
function installDocListeners() {
    document.addEventListener('keydown', onDocKeydown, true);
    document.addEventListener('pointerdown', onDocPointerdown, true);
    document.addEventListener('click', onDocClick, true);
    window.addEventListener('resize', onResize, { passive: true });
    // capture: scroll does not bubble — this catches inner scrollers too
    window.addEventListener('scroll', onScroll, { passive: true, capture: true });
}
function uninstallDocListeners() {
    document.removeEventListener('keydown', onDocKeydown, true);
    document.removeEventListener('pointerdown', onDocPointerdown, true);
    document.removeEventListener('click', onDocClick, true);
    window.removeEventListener('resize', onResize);
    // capture must match the install; `passive` is irrelevant for removal
    window.removeEventListener('scroll', onScroll, { capture: true });
}
function wireTrigger(trigger) {
    trigger.addEventListener('click', (e) => {
        if (open && open.trigger === trigger) {
            closeMenu(true);
            return;
        }
        openMenu(trigger, e.clientX, e.clientY, false);
    });
    trigger.addEventListener('keydown', (e) => {
        const isOpen = open !== null && open.trigger === trigger;
        switch (e.key) {
            case 'Enter':
            case ' ':
                e.preventDefault(); // suppress the native click so we open exactly once
                if (isOpen)
                    closeMenu(true);
                else
                    openMenu(trigger, null, null, false);
                return;
            case 'ArrowDown':
            case 'ArrowUp':
                e.preventDefault();
                if (!isOpen)
                    openMenu(trigger, null, null, e.key === 'ArrowUp');
                return; // already open: the document-level handler moves focus
            case 'Escape':
                if (isOpen) {
                    e.preventDefault();
                    closeMenu(true);
                }
                return;
            default:
                return;
        }
    });
}
export function initOriginMenus(root) {
    for (const el of root.querySelectorAll('[data-menu]')) {
        if (!(el instanceof HTMLElement) || armed.has(el))
            continue;
        armed.add(el);
        if (el.getAttribute('aria-expanded') !== 'true') {
            el.setAttribute('aria-expanded', 'false');
        }
        wireTrigger(el);
    }
}
