/** Speech — capture controls (working skeleton; Wave B deepens this file). */

import { registerPage } from '../router.js';
import { c } from '../components/index.js';
import { store } from '../settings/store.js';

function render(root: HTMLElement): void {
  const s = store.get();
  const sec = c.section('Speech', 'How dictation starts and stops.');
  sec.append(
    c.row('Press-to-talk key',
      c.input(s.hotkey_ptt, (v) => {
        void store.save({ hotkey_ptt: v });
      }, { mono: true, placeholder: 'Right Alt' })),
    c.row('Double-tap window',
      c.slider(s.double_tap_window_ms, 100, 1000, 50, (v) => {
        void store.save({ double_tap_window_ms: v });
      }, { unit: 'ms' })),
    c.row('Minimum hold',
      c.slider(s.min_hold_ms, 100, 800, 50, (v) => {
        void store.save({ min_hold_ms: v });
      }, { unit: 'ms' })),
    c.row('Avoid AltGr conflicts',
      c.toggle(s.avoid_altgr_conflict, (v) => {
        void store.save({ avoid_altgr_conflict: v });
      }),
      'Keep the dictation key off AltGr chords'),
  );
  root.append(sec);
}

export function register(): void {
  registerPage({ id: 'speech', title: 'Speech', nav: true, render });
}
