/** App shell — everything inside #topbar: brand, tab navigation (with the
 *  gliding tab pill), dictation status word, theme switcher mount and the
 *  browser-demo badge. Owner: shell agent (W1-A7). The router owns pages.
 *
 *  Boot-order note (app.ts): renderShell() runs BEFORE pages register, so
 *  tab labels are a static map, not a getPages() lookup. */
import { c, iconEl } from './components/index.js';
import { store, hostEvents } from './settings/store.js';
import { mountThemeSwitcher } from './themes/switcher.js';
import { onRouteChange } from './router.js';
import { initAll, setIconState } from './interactions/index.js';
/** Tab order is the information architecture. Playground stays hash-only. */
const TAB_IDS = [
    'home', 'speech', 'cloud', 'cleanup', 'history', 'dictionary',
    'snippets', 'profiles', 'insights', 'privacy', 'about',
];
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
/** Render the top strip once. Idempotent: a second call is a no-op (the
 *  host-event subscription below is guarded for the same reason). */
export function renderShell() {
    if (shellBuilt)
        return;
    const topbar = document.querySelector('#topbar');
    if (!topbar)
        return;
    shellBuilt = true;
    topbar.replaceChildren();
    // — brand: "Local" muted, "WisperFlow" in text color; clicks go home —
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
    brand.append(brandLocal, ' ', brandName);
    const goHome = () => {
        location.hash = '#/home';
    };
    brand.addEventListener('click', goHome);
    brand.addEventListener('keydown', (ev) => {
        if (ev.key === 'Enter' || ev.key === ' ' || ev.key === 'Spacebar') {
            ev.preventDefault();
            goHome();
        }
    });
    // — tab navigation: pill first, then one tab per page —
    const nav = document.createElement('nav');
    nav.className = 'tabnav';
    nav.setAttribute('role', 'tablist');
    nav.setAttribute('aria-label', 'App');
    const pill = document.createElement('span');
    pill.className = 'tab-pill';
    pill.setAttribute('aria-hidden', 'true');
    nav.append(pill);
    for (const id of TAB_IDS) {
        const tab = document.createElement('button');
        tab.setAttribute('role', 'tab');
        tab.setAttribute('aria-selected', 'false');
        tab.setAttribute('data-magnetic', '');
        tab.dataset.tab = id;
        tab.textContent = TAB_LABELS[id] ?? id;
        tab.addEventListener('click', () => {
            location.hash = `#/${id}`;
        });
        nav.append(tab);
    }
    // the router toggles .is-active; we mirror it onto aria-selected
    const syncAria = () => {
        nav.querySelectorAll('[data-tab]').forEach((tab) => {
            tab.setAttribute('aria-selected', tab.classList.contains('is-active') ? 'true' : 'false');
        });
    };
    onRouteChange(syncAria);
    // — right cluster: status word, theme menu, demo badge —
    const right = document.createElement('div');
    right.className = 'topbar-right';
    // status: crossfade icon host + the status word (8px square + word)
    const statusArea = document.createElement('span');
    statusArea.className = 'status-area';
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
    // interactions attach once for the strip (the router only re-inits
    // #page-root after each page render — CONVENTIONS.md initAll rule)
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
