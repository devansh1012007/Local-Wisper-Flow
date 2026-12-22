/** Dictionary — spoken → written pairs (working skeleton; Wave B wires the
 *  add/edit dialog and owns this file afterwards). */

import { registerPage } from '../router.js';
import { c } from '../components/index.js';
import { store } from '../settings/store.js';
import { skeletonHandoff } from '../interactions/index.js';

function render(root: HTMLElement): void {
  const sec = c.section('Dictionary', 'Say it one way, write it another.');
  const wrap = document.createElement('div');
  skeletonHandoff(wrap, (): Promise<void> =>
    store.host.getDictionary().then((entries) => {
      if (entries.length === 0) {
        const p = document.createElement('p');
        p.className = 'muted';
        p.textContent = 'Nothing here yet.';
        wrap.append(p);
        return;
      }
      wrap.append(c.table(
        [{ key: 'spoken', label: 'Spoken' }, { key: 'written', label: 'Written' }],
        entries.map((e) => ({
          id: e.id,
          cells: { spoken: e.spoken, written: e.written },
        })),
      ));
    }));
  const add = c.button('Add', () => undefined, { variant: 'primary' }); // Wave B wires the dialog
  sec.append(add, wrap);
  root.append(sec);
}

export function register(): void {
  registerPage({ id: 'dictionary', title: 'Dictionary', nav: true, render });
}
