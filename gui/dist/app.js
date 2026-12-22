/** App entry — bootstrap: host store → theme → shell → pages → router.
 *  Owner: shell agent (W1-A7). Dictation events → the topbar status word
 *  are wired inside renderShell() (single subscription); the Home and
 *  Insights pages own their own stats subscriptions. */
import { store } from './settings/store.js';
import { restoreTheme } from './themes/registry.js';
import { renderShell } from './shell.js';
import { bindNav, startRouter } from './router.js';
import { registerAllPages } from './pages/index.js';
void (async () => {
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
