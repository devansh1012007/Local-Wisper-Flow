/** Cleanup — local LLM post-processing (working skeleton; Wave B deepens). */

import { registerPage } from '../router.js';
import { c } from '../components/index.js';
import { store } from '../settings/store.js';

function render(root: HTMLElement): void {
  const s = store.get();
  const sec = c.section('Cleanup', 'The local model tidies raw dictation before it lands.');
  sec.append(
    c.row('Enable cleanup',
      c.toggle(s.cleanup_enabled, (v) => {
        void store.save({ cleanup_enabled: v });
      }),
      'Rewrite rambling speech into clean text'),
    c.row('Minimum words',
      c.slider(s.cleanup_min_words, 1, 20, 1, (v) => {
        void store.save({ cleanup_min_words: v });
      }, { unit: 'words' })),
    c.row('Timeout',
      c.slider(s.cleanup_timeout_ms, 500, 10000, 250, (v) => {
        void store.save({ cleanup_timeout_ms: v });
      }, { unit: 'ms' })),
  );
  root.append(sec);
}

export function register(): void {
  registerPage({ id: 'cleanup', title: 'Cleanup', nav: true, render });
}
