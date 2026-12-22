/** History — recent dictations table (working skeleton; Wave B deepens). */

import { registerPage } from '../router.js';
import { c } from '../components/index.js';
import { store } from '../settings/store.js';
import { skeletonHandoff } from '../interactions/index.js';

function fmtTime(iso: string): string {
  const d = new Date(iso);
  if (Number.isNaN(d.getTime())) return iso;
  return d.toLocaleTimeString([], { hour: '2-digit', minute: '2-digit' });
}

function render(root: HTMLElement): void {
  const sec = c.section('History', 'Your latest dictations, most recent first.');
  const wrap = document.createElement('div');
  wrap.setAttribute('data-rubber', '');
  skeletonHandoff(wrap, (): Promise<void> =>
    store.host.getHistory(8).then((entries) => {
      if (entries.length === 0) {
        wrap.append(c.emptyState('history', 'No history yet',
          'Dictations appear here when history is enabled.'));
        return;
      }
      wrap.append(c.table(
        [
          { key: 'time', label: 'Time', mono: true, width: '80px' },
          { key: 'app', label: 'App', width: '120px' },
          { key: 'words', label: 'Words', align: 'right', width: '64px' },
          { key: 'text', label: 'Text' },
        ],
        entries.map((e) => ({
          id: e.id,
          cells: {
            time: fmtTime(e.at),
            app: e.app,
            words: String(e.words),
            text: e.text,
          },
        })),
      ));
    }));
  sec.append(wrap);
  root.append(sec);
}

export function register(): void {
  registerPage({ id: 'history', title: 'History', nav: true, render });
}
