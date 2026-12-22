/** Profiles — per-app paste chords and tone (working skeleton; Wave B wires
 *  the add/edit dialog and owns this file afterwards). */

import { registerPage } from '../router.js';
import { c } from '../components/index.js';
import { store } from '../settings/store.js';
import { skeletonHandoff } from '../interactions/index.js';

function render(root: HTMLElement): void {
  const sec = c.section('App profiles', 'Per-app paste chords and tone.');
  const wrap = document.createElement('div');
  skeletonHandoff(wrap, (): Promise<void> =>
    store.host.getProfiles().then((entries) => {
      if (entries.length === 0) {
        const p = document.createElement('p');
        p.className = 'muted';
        p.textContent = 'Nothing here yet.';
        wrap.append(p);
        return;
      }
      wrap.append(c.table(
        [
          { key: 'app', label: 'App' },
          { key: 'chord', label: 'Paste chord', mono: true },
          { key: 'tone', label: 'Tone' },
        ],
        entries.map((e) => ({
          id: e.id,
          cells: { app: e.match, chord: e.pasteChord, tone: e.toneProfile },
        })),
      ));
    }));
  const add = c.button('Add', () => undefined, { variant: 'primary' }); // Wave B wires the dialog
  sec.append(add, wrap);
  root.append(sec);
}

export function register(): void {
  registerPage({ id: 'profiles', title: 'Profiles', nav: true, render });
}
