/** App entry. WAVE-A PLACEHOLDER — the shell agent replaces this with the
 *  real bootstrap (shell render, page registration, host bridge init,
 *  theme restore, router start). Kept compiling so the skeleton builds. */
import { registerPage, startRouter } from './router.js';
registerPage({
    id: 'home',
    title: 'Home',
    render(root) {
        const h = document.createElement('h1');
        h.textContent = 'Local WisperFlow';
        const p = document.createElement('p');
        p.className = 'muted';
        p.textContent = 'GUI skeleton — Wave A will replace this page.';
        root.append(h, p);
    },
});
startRouter();
