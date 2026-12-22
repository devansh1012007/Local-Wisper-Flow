/** Insights — usage patterns (working skeleton; Wave B deepens this file). */
import { registerPage } from '../router.js';
import { c } from '../components/index.js';
import { store, hostEvents } from '../settings/store.js';
/** Subscription from the previous render (cleaned at the top of render). */
let unsubStats = null;
function render(root) {
    if (unsubStats) {
        unsubStats();
        unsubStats = null;
    }
    const sec = c.section('Insights', 'Usage patterns land here in Wave B.');
    const value = document.createElement('span');
    value.className = 'muted';
    value.textContent = '—';
    unsubStats = hostEvents(store.host, (e) => {
        if (e.type !== 'stats')
            return;
        value.classList.remove('muted');
        value.textContent = String(e.today.words);
    });
    sec.append(c.row('Words today', value));
    root.append(sec);
}
export function register() {
    registerPage({ id: 'insights', title: 'Insights', nav: true, render });
}
