/** App entry — bootstrap: host store → theme → shell → pages → router.
 *  Owner: shell agent (W1-A7, W4-D6). Dictation events → the topbar status
 *  word are wired inside renderShell() (single subscription); the Home and
 *  Insights pages own their own stats subscriptions. */
import { store } from './settings/store.js';
import { restoreTheme } from './themes/registry.js';
import { renderShell, toast } from './shell.js';
import { bindNav, onRouteChange, startRouter } from './router.js';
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
        // W5-R2-F1: every route's page title becomes the document's single h1
        // (see promotePageHeading); registered before the first route fires.
        onRouteChange(promotePageHeading);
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
    const title = document.createElement('h1');
    // base.css pins .boot-title to the h2 size — the tag changes for the
    // document outline (W5-R2-F1), the typography must not.
    title.className = 'boot-title';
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
/** W5-R2-F1: one <h1> per page. Pages build their leading title as an
 *  <h2 class="section__title"> (c.section in components/badge.ts — the
 *  library's tag choice is not this file's to change), so the shell
 *  promotes it here after every route render: the page's first section
 *  title (the first element matching the review's "page title" probe on
 *  all 12 routes) is swapped for an <h1> carrying the SAME class and text,
 *  so typography is unchanged — components.css pins h1.section__title to
 *  the h2 size. Idempotent: a promoted page re-runs this as a no-op. */
function promotePageHeading() {
    const root = document.querySelector('#page-root');
    if (root === null)
        return;
    const h2 = root.querySelector('h2.section__title');
    if (!(h2 instanceof HTMLElement))
        return; // promoted already / no title
    const h1 = document.createElement('h1');
    h1.className = h2.className;
    h1.textContent = h2.textContent;
    h2.replaceWith(h1);
}
