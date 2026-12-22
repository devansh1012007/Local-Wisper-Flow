/** Snippets — triggers that expand while dictating (working skeleton; Wave B
 *  wires the add/edit dialog and owns this file afterwards). */

import { registerPage } from '../router.js';
import { c } from '../components/index.js';
import { store } from '../settings/store.js';
import { skeletonHandoff } from '../interactions/index.js';

function render(root: HTMLElement): void {
  const sec = c.section('Snippets', 'Short triggers, long expansions.');
  const wrap = document.createElement('div');
  skeletonHandoff(wrap, (): Promise<void> =>
    store.host.getSnippets().then((entries) => {
      if (entries.length === 0) {
        const p = document.createElement('p');
        p.className = 'muted';
        p.textContent = 'Nothing here yet.';
        wrap.append(p);
        return;
      }
      wrap.append(c.table(
        [{ key: 'trigger', label: 'Trigger', mono: true }, { key: 'expands', label: 'Expands' }],
        entries.map((e) => ({
          id: e.id,
          cells: { trigger: e.trigger, expands: e.expands },
        })),
      ));
    }));
  const add = c.button('Add', () => undefined, { variant: 'primary' }); // Wave B wires the dialog
  sec.append(add, wrap);
  root.append(sec);
}

export function register(): void {
  registerPage({ id: 'snippets', title: 'Snippets', nav: true, render });
}
