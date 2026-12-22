"use strict";
/** Theme gallery entry. WAVE-B PLACEHOLDER — the gallery agent replaces
 *  this with the full 20-theme draft showcase. */
const root = document.querySelector('#gallery-root');
if (root) {
    const h = document.createElement('h1');
    h.textContent = 'Theme gallery';
    const p = document.createElement('p');
    p.className = 'muted';
    p.textContent = 'Skeleton — the gallery lands with Wave B.';
    root.append(h, p);
}
