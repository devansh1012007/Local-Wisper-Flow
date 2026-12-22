/** App shell — everything inside #topbar: brand, tab navigation (with the
 *  gliding tab pill and, at compact widths, the "More" overflow menu), the
 *  dictation status word (a polite live region), theme switcher mount, the
 *  browser-demo badge and the save-failure toast. Owner: shell agent
 *  (W1-A7, W4-D6). The router owns pages.
 *
 *  Boot-order note (app.ts): renderShell() runs BEFORE pages register, so
 *  tab labels are a static map, not a pages-registry lookup. All navigation
 *  — brand, tabs and the More menu — goes through navigate() (router.ts),
 *  the one hash path in the app.
 *
 *  Responsive (C5-2): below 900px the five trailing tabs (dictionary,
 *  snippets, insights, privacy, about) fold into a "More" menu. matchMedia
 *  flips .is-compact on the topbar and rebuilds the tabnav controls (the
 *  .tab-pill element persists as the strip's first child; initAll(topbar)
 *  afterwards re-attaches the micro-interactions and re-places the pill).
 *  Below 620px .is-tiny re-flows the same DOM via CSS only: the tabnav gets
 *  its own full-width row and the demo badge wraps inside the right
 *  cluster, so a 360px viewport never grows a horizontal scrollbar. */
import { c, iconEl } from './components/index.js';
import { store, hostEvents } from './settings/store.js';
import { mountThemeSwitcher } from './themes/switcher.js';
import { onRouteChange, navigate, currentPageId, syncNav } from './router.js';
import { initAll, setIconState } from './interactions/index.js';
/** Tab order is the information architecture. Playground stays hash-only. */
const TAB_IDS = [
    'home', 'speech', 'cloud', 'cleanup', 'history', 'dictionary',
    'snippets', 'profiles', 'insights', 'privacy', 'about',
];
/** Pages folded into the "More" menu at compact widths (C5-2): the working
 *  surfaces (home, speech, cloud, cleanup, history, profiles) stay visible. */
const MORE_TAB_IDS = ['dictionary', 'snippets', 'insights', 'privacy', 'about'];
/** Widened view of MORE_TAB_IDS so .includes() accepts any TAB_IDS member. */
const MORE_IDS = MORE_TAB_IDS;
const TAB_LABELS = {
    home: 'Home',
    speech: 'Speech',
    cloud: 'Cloud',
    cleanup: 'Cleanup',
    history: 'History',
    dictionary: 'Dictionary',
    snippets: 'Snippets',
    profiles: 'Profiles',
    insights: 'Insights',
    privacy: 'Privacy',
    about: 'About',
};
/** Breakpoints — the .is-compact / .is-tiny classes they flip are styled in
 *  home.css. Compact re-renders the tabnav (folds tabs into "More"); tiny
 *  only re-flows via CSS (topbar wraps, badge wraps, tabs get their row). */
const COMPACT_QUERY = '(max-width: 900px)';
const TINY_QUERY = '(max-width: 620px)';
const BADGE_KIND = {
    idle: 'idle',
    listening: 'accent',
    thinking: 'warn',
    done: 'ok',
    error: 'err',
};
const STATUS_WORD = {
    idle: 'Idle',
    listening: 'Listening',
    thinking: 'Thinking',
    done: 'Done',
    error: 'Error',
};
let statusIconHost = null;
let statusBadgeEl = null;
let hostUnsub = null;
let shellBuilt = false;
let topbarEl = null;
let tabnavEl = null;
/** Render the top strip once. Idempotent: a second call is a no-op (the
 *  host-event subscription below is guarded for the same reason). */
export function renderShell() {
    if (shellBuilt)
        return;
    const topbar = document.querySelector('#topbar');
    if (!topbar)
        return;
    shellBuilt = true;
    topbarEl = topbar;
    topbar.replaceChildren();
    // — brand: "Local" muted, "WisperFlow" in text color; clicks go home —
    // No whitespace text node between the two spans: .brand is inline-flex
    // with a gap, so compact mode can hide .brand__local — gap included —
    // with a single display:none rule.
    const brand = document.createElement('span');
    brand.className = 'brand';
    brand.setAttribute('role', 'button');
    brand.setAttribute('tabindex', '0');
    brand.setAttribute('aria-label', 'Local WisperFlow — go to Home');
    const brandLocal = document.createElement('span');
    brandLocal.className = 'brand__local';
    brandLocal.textContent = 'Local';
    const brandName = document.createElement('span');
    brandName.textContent = 'WisperFlow';
    brand.append(brandLocal, brandName);
    const goHome = () => {
        navigate('home');
    };
    brand.addEventListener('click', goHome);
    brand.addEventListener('keydown', (ev) => {
        if (ev.key === 'Enter' || ev.key === ' ' || ev.key === 'Spacebar') {
            ev.preventDefault();
            goHome();
        }
    });
    // — tab navigation: pill first (it stays the strip's first child across
    // every responsive rebuild), then one tab per visible page —
    const nav = document.createElement('nav');
    nav.className = 'tabnav';
    nav.setAttribute('role', 'tablist');
    nav.setAttribute('aria-label', 'App');
    const pill = document.createElement('span');
    pill.className = 'tab-pill';
    pill.setAttribute('aria-hidden', 'true');
    nav.append(pill);
    tabnavEl = nav;
    // APG tabs (C2-A10): arrows/Home/End move focus AND activate. Attached to
    // the strip once — the handler survives every responsive re-render.
    nav.addEventListener('keydown', onTablistKeydown);
    // C1-F10: the right-edge fade while the strip can still scroll right.
    nav.addEventListener('scroll', updateScrollFade, { passive: true });
    window.addEventListener('resize', updateScrollFade, { passive: true });
    // — right cluster: status word, theme menu, demo badge —
    const right = document.createElement('div');
    right.className = 'topbar-right';
    // status: crossfade icon host + the status word (8px square + word).
    // role=status (C2-A6): the word swap inside is announced politely — the
    // icon layers are aria-hidden, so only the badge word is spoken.
    const statusArea = document.createElement('span');
    statusArea.className = 'status-area';
    statusArea.setAttribute('role', 'status');
    const iconHost = document.createElement('span');
    iconHost.className = 'status-icon';
    iconHost.setAttribute('data-icon-swap', '');
    iconHost.setAttribute('data-icon-state', 'idle');
    const iconIdle = iconEl('mic');
    iconIdle.setAttribute('data-icon-state', 'idle');
    const iconListening = iconEl('volume');
    iconListening.setAttribute('data-icon-state', 'listening');
    const iconDone = iconEl('check');
    iconDone.setAttribute('data-icon-state', 'done');
    iconHost.append(iconIdle, iconListening, iconDone);
    statusIconHost = iconHost;
    const badge = c.statusBadge('idle', 'Idle');
    statusBadgeEl = badge;
    statusArea.append(iconHost, badge);
    // theme switcher mounts into this span
    const themeMount = document.createElement('span');
    themeMount.id = 'theme-switcher-mount';
    // "Browser demo" — only when running against the mock host
    const demoBadge = document.createElement('span');
    demoBadge.className = 'demo-badge';
    demoBadge.textContent = 'Browser demo';
    if (store.hostKind !== 'mock')
        demoBadge.classList.add('visually-hidden');
    right.append(statusArea, themeMount, demoBadge);
    topbar.append(brand, nav, right);
    mountThemeSwitcher(themeMount);
    // — responsive: matchMedia owns the compact/tiny classes (C5-2). The
    // compact listener is the ONE that re-renders the tabnav cluster; tiny
    // flips a class and lets home.css re-flow the same DOM.
    const compactMq = window.matchMedia(COMPACT_QUERY);
    const applyCompact = () => {
        topbar.classList.toggle('is-compact', compactMq.matches);
        renderTabs(compactMq.matches);
    };
    compactMq.addEventListener('change', applyCompact);
    applyCompact();
    const tinyMq = window.matchMedia(TINY_QUERY);
    const applyTiny = () => {
        topbar.classList.toggle('is-tiny', tinyMq.matches);
    };
    tinyMq.addEventListener('change', applyTiny);
    applyTiny();
    // the router toggles .is-active on [data-tab]; this listener mirrors the
    // state onto aria-selected, the roving tabindex and the More proxy
    onRouteChange(syncTabState);
    // interactions attach once for the strip (the router only re-inits
    // #page-root after each page render — CONVENTIONS.md initAll rule).
    // renderTabs already ran initAll for the rebuilt tabnav; this pass also
    // arms the theme switcher trigger and the status icon host.
    initAll(topbar);
    // one host-event subscription for the topbar status word, ever
    if (!hostUnsub) {
        hostUnsub = hostEvents(store.host, (e) => {
            if (e.type !== 'dictation')
                return;
            if (e.state === 'listening')
                setStatus('listening');
            else if (e.state === 'thinking')
                setStatus('thinking');
            else if (e.state === 'done')
                setStatus('done');
            else
                setStatus('idle');
        });
    }
}
// ---------------------------------------------------------------------------
// Tabnav: tab factory, "More" overflow cluster, responsive re-render
// ---------------------------------------------------------------------------
function buildTabButton(id) {
    const tab = document.createElement('button');
    tab.setAttribute('role', 'tab');
    tab.setAttribute('aria-selected', 'false');
    tab.setAttribute('data-magnetic', '');
    tab.dataset.tab = id;
    tab.textContent = TAB_LABELS[id] ?? id;
    tab.addEventListener('click', () => {
        navigate(id);
    });
    return tab;
}
/** The compact "More" cluster: a quiet chevron trigger (data-menu —
 *  origin-menu owns open/close, arrows, typeahead) + a .menu panel of the
 *  folded pages. The trigger sits in the strip; the PANEL is appended to the
 *  TOPBAR, not the strip — .tabnav can carry a scroll fade mask (C1-F10) and
 *  a mask on an ancestor clips fixed-position descendants, so the panel must
 *  live above it. The trigger carries data-tab="more" so the pill glides
 *  under it while a folded page is active (the router's own sync never
 *  matches "more", so .is-active on the trigger is owned by syncTabState). */
function buildMoreCluster(nav, topbar) {
    const trigger = document.createElement('button');
    trigger.type = 'button';
    trigger.className = 'btn btn--quiet tabnav__more';
    trigger.setAttribute('data-menu', '');
    trigger.setAttribute('data-magnetic', '');
    trigger.setAttribute('data-tab', 'more');
    trigger.setAttribute('aria-label', 'More pages');
    trigger.setAttribute('aria-haspopup', 'menu');
    const iconHost = document.createElement('span');
    iconHost.className = 'btn__icon';
    iconHost.setAttribute('aria-hidden', 'true');
    iconHost.appendChild(iconEl('chevron-down'));
    trigger.append(iconHost);
    const panel = document.createElement('div');
    panel.className = 'menu tabnav__more-menu';
    panel.id = 'tabnav-more-menu';
    panel.setAttribute('aria-label', 'More pages');
    trigger.setAttribute('aria-controls', panel.id);
    for (const id of MORE_TAB_IDS) {
        const item = document.createElement('button');
        item.type = 'button';
        item.className = 'menu__item';
        item.setAttribute('data-magnetic', '');
        item.setAttribute('data-page', id);
        // leading check slot — .menu__item.is-active reveals it (components.css)
        const check = document.createElement('span');
        check.className = 'menu__check';
        check.setAttribute('aria-hidden', 'true');
        check.appendChild(iconEl('check'));
        const label = document.createElement('span');
        label.className = 'menu__label';
        label.textContent = TAB_LABELS[id] ?? id;
        item.append(check, label);
        item.addEventListener('click', () => {
            navigate(id);
        });
        panel.append(item);
    }
    nav.append(trigger);
    topbar.append(panel);
}
/** Rebuild the tabnav controls for the current mode. The .tab-pill element
 *  PERSISTS as the strip's first child (tab-pill.ts caches the strip's base
 *  transform once — keeping the element keeps that cache valid); every other
 *  child is discarded and rebuilt. initAll(topbar) afterwards re-arms the
 *  new buttons and re-places the pill (initTabPills is idempotent per strip). */
function renderTabs(compact) {
    const nav = tabnavEl;
    const topbar = topbarEl;
    if (!nav || !topbar)
        return;
    for (const child of Array.from(nav.children)) {
        if (child.classList.contains('tab-pill'))
            continue;
        child.remove();
    }
    for (const panel of Array.from(topbar.querySelectorAll('.tabnav__more-menu'))) {
        panel.remove();
    }
    for (const id of TAB_IDS) {
        if (compact && MORE_IDS.includes(id))
            continue;
        nav.append(buildTabButton(id));
    }
    if (compact)
        buildMoreCluster(nav, topbar);
    syncNav(); // a rebuilt tab must re-wear .is-active (no route fires on resize)
    syncTabState();
    updateScrollFade();
    initAll(topbar);
}
/** Mirror the router state onto the tabnav after every route and every
 *  responsive rebuild: aria-selected on the real tabs, the APG roving
 *  tabindex, and the "More" proxy (accent state + pill target + the active
 *  page's check inside the panel) while the active page is folded. */
function syncTabState() {
    const nav = tabnavEl;
    if (!nav)
        return;
    const activeId = currentPageId();
    const folded = activeId !== null && MORE_IDS.includes(activeId);
    nav.querySelectorAll("[role='tab']").forEach((tab) => {
        tab.setAttribute('aria-selected', tab.classList.contains('is-active') ? 'true' : 'false');
    });
    const topbar = topbarEl;
    const more = nav.querySelector('.tabnav__more');
    if (more && topbar) {
        more.classList.toggle('is-active', folded);
        if (folded && activeId !== null) {
            const label = TAB_LABELS[activeId] ?? activeId;
            more.setAttribute('aria-label', `More pages (${label})`);
        }
        else {
            more.setAttribute('aria-label', 'More pages');
        }
        topbar.querySelectorAll('.tabnav__more-menu .menu__item').forEach((item) => {
            item.classList.toggle('is-active', item.getAttribute('data-page') === activeId);
        });
        if (folded) {
            // Navigating visible → folded leaves a window (the pill module's rAF
            // re-place) where NO [data-tab] carries .is-active, hiding the pill —
            // re-place it under the proxy now. initTabPills via initAll is
            // idempotent per strip, so this is safe on every folded landing.
            initAll(topbar);
        }
    }
    // Roving tabindex (APG tabs): exactly the ACTIVE tab is tabbable; when no
    // visible tab is active (the active page is folded into "More"), the first
    // tab holds the single tab stop.
    const tabs = Array.from(nav.querySelectorAll("[role='tab']"));
    let tabbable;
    for (const t of tabs) {
        if (t.classList.contains('is-active')) {
            tabbable = t;
            break;
        }
    }
    if (tabbable === undefined)
        tabbable = tabs[0];
    for (const t of tabs)
        t.tabIndex = t === tabbable ? 0 : -1;
}
/** APG tabs keyboard pattern (C2-A10), delegated on the strip: arrows move
 *  focus between the real tabs with wrap AND activate (selection follows
 *  focus — navigate() flips the hash, the router does the rest); Home/End go
 *  to the first/last tab. Keys pressed anywhere else in the strip (the More
 *  trigger, which is a menu button, not a tab) are left to their owners. */
function onTablistKeydown(ev) {
    const nav = tabnavEl;
    if (!nav)
        return;
    const target = ev.target;
    if (!(target instanceof Element))
        return;
    const tabEl = target.closest("[role='tab']");
    if (!(tabEl instanceof HTMLButtonElement) || !nav.contains(tabEl))
        return;
    const tabs = Array.from(nav.querySelectorAll("[role='tab']"));
    if (tabs.length === 0)
        return;
    const idx = tabs.indexOf(tabEl);
    if (idx < 0)
        return;
    let next;
    switch (ev.key) {
        case 'ArrowRight':
        case 'ArrowDown':
            next = (idx + 1) % tabs.length;
            break;
        case 'ArrowLeft':
        case 'ArrowUp':
            next = (idx - 1 + tabs.length) % tabs.length;
            break;
        case 'Home':
            next = 0;
            break;
        case 'End':
            next = tabs.length - 1;
            break;
        default:
            return;
    }
    ev.preventDefault();
    const dest = tabs[next];
    if (!dest)
        return;
    dest.focus();
    const id = dest.getAttribute('data-tab');
    if (id !== null)
        navigate(id);
}
/** C1-F10: toggle the right-edge fade while (and only while) more tabs are
 *  hidden rightward — at the far right the mask is dropped so the last tab
 *  (and the pill under it) renders at full contrast. */
function updateScrollFade() {
    const nav = tabnavEl;
    if (!nav)
        return;
    const hiddenRight = nav.scrollWidth - nav.clientWidth - nav.scrollLeft;
    nav.classList.toggle('is-scrollable', hiddenRight > 1);
}
// ---------------------------------------------------------------------------
// Status word + toast
// ---------------------------------------------------------------------------
/** Update the topbar status: crossfade icon host + status badge word.
 *  'thinking' and 'error' have no icon layer, so they map to 'idle'. */
export function setStatus(kind, word) {
    const iconState = kind === 'thinking' || kind === 'error' ? 'idle' : kind;
    if (statusIconHost)
        setIconState(statusIconHost, iconState);
    const current = statusBadgeEl;
    if (!current)
        return;
    // the component library has no in-place update; swap the element
    const next = c.statusBadge(BADGE_KIND[kind], word ?? STATUS_WORD[kind]);
    current.replaceWith(next);
    statusBadgeEl = next;
}
let toastEl = null;
let toastTimer = 0;
/** C2-A11: the shell's minimal toast — bottom center, hairline chrome,
 *  auto-hidden after 2.5s. role=status announces the text politely; the
 *  element persists across calls so live-region mutations are reliable. */
export function toast(message) {
    let el = toastEl;
    if (el === null || !el.isConnected) {
        el = document.createElement('div');
        el.className = 'toast';
        el.setAttribute('role', 'status');
        el.setAttribute('aria-live', 'polite');
        document.body.append(el);
        toastEl = el;
    }
    el.textContent = message;
    el.classList.add('is-open');
    window.clearTimeout(toastTimer);
    const showing = el;
    toastTimer = window.setTimeout(() => {
        showing.classList.remove('is-open');
    }, 2500);
}
