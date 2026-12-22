/** Privacy — history and transcript logging (working skeleton; Wave B
 *  deepens this file). */

import { registerPage } from '../router.js';
import { c } from '../components/index.js';
import { store } from '../settings/store.js';

/** Flex cluster for a control + its status badge inside one row. */
function cluster(...els: HTMLElement[]): HTMLElement {
  const d = document.createElement('div');
  d.style.display = 'flex';
  d.style.alignItems = 'center';
  d.style.gap = 'var(--space-3)';
  d.append(...els);
  return d;
}

function render(root: HTMLElement): void {
  const s = store.get();
  const sec = c.section('Privacy', 'Local-first: audio and text stay on this machine.');

  const logBadge = c.statusBadge('err', 'Transcripts logged');
  if (!s.debug_log_transcripts) logBadge.classList.add('visually-hidden');
  const logToggle = c.toggle(s.debug_log_transcripts, (v) => {
    void store.save({ debug_log_transcripts: v })
      .then((merged) => {
        logBadge.classList.toggle('visually-hidden', !merged.debug_log_transcripts);
      })
      .catch(() => undefined);
  });

  sec.append(
    c.row('Keep local history',
      c.toggle(s.history_enabled, (v) => {
        void store.save({ history_enabled: v });
      }),
      'Store recent transcripts on this device'),
    c.row('Log transcripts', cluster(logToggle, logBadge),
      'WARNING: dictated text is written to the local log'),
  );
  root.append(sec);
}

export function register(): void {
  registerPage({ id: 'privacy', title: 'Privacy', nav: true, render });
}
