/** Home — greeting + hotkey, today's numbers (skeleton handoff), live
 *  dictation state, quick links. Owner: shell agent (W1-A7); Wave B
 *  deepens it. All sections carry data-reveal (mask sweep on entry). */

import { registerPage } from '../router.js';
import { c } from '../components/index.js';
import { store, hostEvents } from '../settings/store.js';
import { skeletonHandoff } from '../interactions/index.js';
import type { DayStats } from '../settings/types.js';

const ZERO_STATS: DayStats = { dictations: 0, words: 0, corrections: 0 };

/** Subscriptions from the previous render (cleaned at the top of render). */
let cancelStatsWait: (() => void) | null = null;
let unsubDictation: (() => void) | null = null;

function reveal(el: HTMLElement): HTMLElement {
  el.setAttribute('data-reveal', '');
  return el;
}

function statValue(n: number): HTMLSpanElement {
  const s = document.createElement('span');
  s.className = 'home-stat-value';
  s.textContent = String(n);
  return s;
}

function dictationBadge(state: 'idle' | 'listening' | 'thinking' | 'done'): HTMLSpanElement {
  switch (state) {
    case 'listening':
      return c.statusBadge('accent', 'Listening');
    case 'thinking':
      return c.statusBadge('warn', 'Thinking');
    case 'done':
      return c.statusBadge('ok', 'Done');
    default:
      return c.statusBadge('idle', 'Idle');
  }
}

/** Resolve with the first 'stats' host event, or zeros after 600ms. */
function waitForStats(onDone: (s: DayStats) => void): void {
  let settled = false;
  let unsub: (() => void) | null = null;
  let timer = 0;
  const finish = (st: DayStats): void => {
    if (settled) return;
    settled = true;
    if (timer !== 0) window.clearTimeout(timer);
    if (unsub) {
      unsub();
      unsub = null;
    }
    if (cancelStatsWait === cancel) cancelStatsWait = null;
    onDone(st);
  };
  const cancel = (): void => finish(ZERO_STATS);
  cancelStatsWait = cancel;
  unsub = hostEvents(store.host, (e) => {
    if (e.type === 'stats') finish(e.today);
  });
  // the host may push synchronously on subscribe — then finish already ran
  if (settled && unsub) {
    unsub();
    unsub = null;
  }
  timer = window.setTimeout(() => {
    finish(ZERO_STATS);
  }, 600);
}

function render(root: HTMLElement): void {
  // clean up the previous render's subscriptions before wiring new ones
  if (cancelStatsWait) {
    cancelStatsWait();
    cancelStatsWait = null;
  }
  if (unsubDictation) {
    unsubDictation();
    unsubDictation = null;
  }

  // Ready when you are — hotkey chip inline in the lead sentence
  const hero = c.section('Ready when you are');
  const lead = document.createElement('p');
  lead.className = 'home-lead';
  lead.append(
    'Hold ',
    c.hotkeyChip(store.get().hotkey_ptt || 'Right Alt'),
    ' and speak — the text lands in the app you\u2019re typing in.',
  );
  const changeKey = c.button('Change key', () => {
    location.hash = '#/speech';
  }, { variant: 'ghost', icon: 'keyboard' });
  hero.append(lead, changeKey);
  root.append(reveal(hero));

  // Today — three hairline rows behind a skeleton handoff
  const today = c.section('Today', 'Your dictation day at a glance.');
  const stats = document.createElement('div');
  stats.className = 'home-stats';
  skeletonHandoff(stats, (): Promise<void> => new Promise((resolve) => {
    waitForStats((st) => {
      stats.append(
        c.row('Dictations', statValue(st.dictations)),
        c.row('Words', statValue(st.words)),
        c.row('Corrections', statValue(st.corrections)),
      );
      resolve();
    });
  }));
  today.append(stats);
  root.append(reveal(today));

  // Dictation state — a second status word mirroring the last event
  const stateSec = c.section('Dictation state');
  let badge = dictationBadge('idle');
  unsubDictation = hostEvents(store.host, (e) => {
    if (e.type !== 'dictation') return;
    const next = dictationBadge(e.state);
    badge.replaceWith(next);
    badge = next;
  });
  stateSec.append(c.row('State', badge));
  root.append(reveal(stateSec));

  // Quick links
  const quick = c.section('Quick links');
  const links = document.createElement('div');
  links.className = 'home-quick';
  links.append(
    c.button('Speech settings', () => {
      location.hash = '#/speech';
    }, { variant: 'ghost', icon: 'settings' }),
    c.button('Cleanup rules', () => {
      location.hash = '#/cleanup';
    }, { variant: 'ghost', icon: 'broom' }),
    c.button('History', () => {
      location.hash = '#/history';
    }, { variant: 'ghost', icon: 'history' }),
  );
  quick.append(links);
  root.append(reveal(quick));
}

export function register(): void {
  registerPage({ id: 'home', title: 'Home', nav: true, render });
}
