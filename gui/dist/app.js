/** App entry — bootstrap: host store → theme → shell → pages → router.
 *  Owner: shell agent (W1-A7, W4-D6). Dictation events → the topbar status
 *  word are wired inside renderShell() (single subscription); the Home and
 *  Insights pages own their own stats subscriptions. */
import { store } from './settings/store.js';
import { restoreTheme } from './themes/registry.js';
import { renderShell, toast } from './shell.js';
import { bindNav, startRouter } from './router.js';
import { registerAllPages } from './pages/index.js';
void (async () => {
    // A11y chrome first (C2-A9 / C2-A11): the skip link must be the first
    // focusable element in the body, and the save-failure announcer must be
    // in place before any page can fire a store.save at the host.
    installSkipLink();
    installSaveFailureToast();
    try {
        await store.init(); // settings + host bridge ready (applies gui_theme)
        restoreTheme(); // idempotent: body[data-theme] from the persisted choice
        renderShell(); // topbar: brand, tabs + pill, status word, theme menu
        const tabnav = document.querySelector('.tabnav');
        if (tabnav instanceof HTMLElement)
            bindNav(tabnav); // .is-active sync target
        registerAllPages(); // every page registered before the first route
        startRouter(); // hash routing + first render (initAll runs per render)
    }
    catch (err) {
        showBootError(err); // never a blank screen
    }
})();
/** C2-A9: "Skip to content" — the first focusable element in the body. A
 *  plain #page-root href jump scrolls but does NOT move focus, so the click
 *  handler focuses the (tabindex="-1") page root instead; preventDefault
 *  keeps the hash untouched — the router must never route "#page-root". */
function installSkipLink() {
    const root = document.querySelector('#page-root');
    if (!root)
        return;
    root.tabIndex = -1;
    const skip = document.createElement('a');
    skip.className = 'skip-link';
    skip.href = '#page-root';
    skip.textContent = 'Skip to content';
    skip.addEventListener('click', (ev) => {
        ev.preventDefault();
        root.focus();
    });
    document.body.prepend(skip);
}
/** C2-A11: the honest minimal save-failure announcer. store.save() rolls
 *  back and RETHROWS on host rejection, and every WebView2 bridge failure
 *  is an Error whose message starts with "host timeout:" or "host error:"
 *  (host-webview.ts) — nothing else is intercepted, other rejections keep
 *  their default treatment, and the mock host never rejects saves. */
function installSaveFailureToast() {
    window.addEventListener('unhandledrejection', (ev) => {
        const reason = ev.reason;
        const message = reason instanceof Error ? reason.message : '';
        if (!message.startsWith('host timeout:') && !message.startsWith('host error:')) {
            return;
        }
        toast('Save failed \u2014 change was rolled back');
    });
}
function showBootError(err) {
    const message = err instanceof Error
        ? `${err.name}: ${err.message}\n\n${err.stack ?? ''}`
        : String(err);
    const root = document.querySelector('#page-root');
    if (!root) {
        document.body.textContent = message;
        return;
    }
    root.replaceChildren();
    const title = document.createElement('h2');
    title.textContent = 'The interface failed to start';
    const lead = document.createElement('p');
    lead.className = 'muted';
    lead.textContent =
        'Bootstrap stopped early. Details below; the developer console may have more.';
    const pre = document.createElement('pre');
    pre.className = 'boot-error';
    pre.textContent = message;
    root.append(title, lead, pre);
}
