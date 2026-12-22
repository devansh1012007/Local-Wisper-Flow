/** The app-facing settings store. FROZEN SHAPE — the shell and every page
 *  depend on this exactly:
 *
 *    store.init()     resolve the host, load settings, apply the theme
 *    store.get()      settings snapshot (throws before init())
 *    store.save(p)    optimistic merge + host save, rollback on rejection
 *    store.hostKind   'webview' inside the Windows app, 'mock' in a browser
 *    store.host        the HostBridge pages subscribe to (hostEvents)
 *    store.onChange   notified after every settled save (success or
 *                    rollback) and after a cross-tab settings change
 *
 *  Pages import hostEvents from here too (implementation in events.ts).
 *
 *  Cross-tab sync (W5-R7-F5, mock host only): the MockHost persists
 *  settings in localStorage under SETTINGS_KEY, and a `storage` event
 *  fires in every OTHER same-origin tab when one tab writes. This store
 *  listens (browser demo only — the WebView2 host owns persistence and
 *  has no tabs), parses the incoming payload through the SAME
 *  coercion/validation rules as load (coerceSettings, shared with the
 *  mock's readSettings), swaps it into the in-memory store as the new
 *  known-good state and notifies onChange subscribers — a second tab
 *  mirrors settings changes without a reload. The writing tab never
 *  receives its own event (the `storage` event spec guarantee), so no
 *  echo guard is needed; malformed payloads are ignored defensively. */

import type { HostBridge, SettingsState } from './types.js';
import { DEFAULT_SETTINGS, coerceSettings, validEntries } from './defaults.js';
import { applyTheme } from '../themes/registry.js';
import { createMockHost, SETTINGS_KEY } from './host-mock.js';
import { createWebView2Host, hasWebView2 } from './host-webview.js';

export { hostEvents } from './events.js';

/** 'mock' in a plain browser, 'webview' inside the Windows app. */
export type HostKind = 'mock' | 'webview';

export interface Store {
  init(): Promise<void>;
  get(): SettingsState;
  save(patch: Partial<SettingsState>): Promise<SettingsState>;
  hostKind: HostKind;
  host: HostBridge;
  onChange(cb: (s: SettingsState) => void): void;
}

/** WebView2 host when chrome.webview exists, else the localStorage mock. */
export function resolveHost(): HostBridge {
  return hasWebView2() ? createWebView2Host() : createMockHost();
}

/** The bridge is resolved ONCE, at module load: chrome.webview is injected
 *  before any page script runs, so the probe never changes later, and the
 *  shell can read store.hostKind (for the "Browser demo" badge) even while
 *  init() is still in flight. init() reuses this bridge. */
const kind: HostKind = hasWebView2() ? 'webview' : 'mock';
const bridge: HostBridge = resolveHost();

let current: SettingsState | null = null; // null until init() resolves
/** The last state the HOST confirmed: the boot snapshot (getSettings) or
 *  the merged snapshot of the most recent save that settled successfully
 *  (plus cross-tab writes seen through the `storage` listener below). A
 *  FAILED save never registers anything here — its pre-state must not
 *  become a later save's rollback target (the phantom pre-state,
 *  W5-R7-F3). */
let confirmed: SettingsState | null = null;
let initRun: Promise<void> | null = null;
const changeListeners = new Set<(s: SettingsState) => void>();

/** Outward states are fresh shallow copies — every settings value is a
 *  primitive, so a page cannot corrupt the store by mutating a snapshot. */
function snapshot(s: SettingsState): SettingsState {
  return { ...s };
}

function requireState(): SettingsState {
  if (current === null) throw new Error('store.init() first');
  return current;
}

/** Same throw-first contract as requireState, for the known-good snapshot.
 *  In practice `confirmed` is set exactly when `current` is (init sets
 *  both; every path that assigns one assigns the other), so a save that
 *  passed requireState() can always read it. */
function requireConfirmed(): SettingsState {
  if (confirmed === null) throw new Error('store.init() first');
  return confirmed;
}

function notify(s: SettingsState): void {
  for (const cb of changeListeners) {
    try {
      cb(snapshot(s));
    } catch (err) {
      // One bad subscriber must not stop the others.
      console.error('lwf: store onChange listener threw', err);
    }
  }
}

/** A stale theme id (renamed or removed theme) must never kill boot: fall
 *  back to the default theme, and if even that fails keep the :default
 *  theme colors from tokens.css. */
function applyThemeSafely(id: string): void {
  try {
    applyTheme(id);
  } catch {
    try {
      applyTheme(DEFAULT_SETTINGS.gui_theme);
    } catch {
      // keep the :default theme in tokens.css
    }
  }
}

async function doInit(): Promise<void> {
  const settings = await bridge.getSettings();
  current = settings;
  confirmed = settings; // the boot snapshot is host-confirmed
  applyThemeSafely(settings.gui_theme);
}

/** Load the settings snapshot and apply the persisted theme (the host was
 *  resolved once at module load — see resolveHost above). Idempotent on
 *  success; a failed boot clears the latch so the shell can retry. */
function init(): Promise<void> {
  if (initRun === null) {
    const attempt = doInit();
    // The .catch only resets the latch (and logs); the rejection itself
    // travels to whoever awaits init().
    attempt.catch((err: unknown): void => {
      console.error('lwf: store.init() failed', err);
      initRun = null;
    });
    initRun = attempt;
  }
  return initRun;
}

/** W5-R6-F2: a successful save is no longer silent. The announcement rides
 *  the SAME mechanism the save-FAILURE toast uses (shell.ts toast(): a
 *  persistent div.toast[role=status][aria-live=polite] whose .is-open
 *  class toggles for 2.5s; the chrome lives in home.css) — no new UI
 *  element is introduced: the shell's element is reused when it exists,
 *  an identical one is created lazily otherwise. Debounced: consecutive
 *  rapid saves coalesce into ONE "Saved", announced 600ms after the last
 *  of them; a save whose patch changed nothing does not announce at all.
 *  Text-only live region — nothing animates, so the reduced-motion policy
 *  is not a concern here. */
const SAVED_ANNOUNCE_DELAY_MS = 600;
const TOAST_SHOW_MS = 2500;
let savedAnnounceTimer = 0;
let toastHideTimer = 0;
let savedToastEl: HTMLElement | null = null;

function showSavedToast(): void {
  // Reuse the shell's toast element when it exists (one announcement
  // surface, same chrome); otherwise create the identical element.
  let el = savedToastEl ?? document.querySelector<HTMLElement>('.toast');
  if (el === null || !el.isConnected) {
    el = document.createElement('div');
    el.className = 'toast';
    el.setAttribute('role', 'status');
    el.setAttribute('aria-live', 'polite');
    document.body.append(el);
  }
  savedToastEl = el;
  el.textContent = 'Saved';
  el.classList.add('is-open');
  window.clearTimeout(toastHideTimer);
  const showing = el;
  toastHideTimer = window.setTimeout(() => {
    showing.classList.remove('is-open');
  }, TOAST_SHOW_MS);
}

/** Schedule the debounced "Saved" announcement for a save that just
 *  settled — unless the save changed nothing (every accepted patch key
 *  already held the same value). */
function announceSaved(applied: Record<string, unknown>, before: SettingsState): void {
  const changed = Object.keys(applied).some(
    (key) => applied[key] !== before[key as keyof SettingsState], // schema key: honest cast
  );
  if (!changed) return;
  window.clearTimeout(savedAnnounceTimer);
  savedAnnounceTimer = window.setTimeout(showSavedToast, SAVED_ANNOUNCE_DELAY_MS);
}

/** Optimistic save: merge locally first, then let the host confirm. On
 *  rejection the store rolls back to the LAST HOST-CONFIRMED state — but
 *  ONLY if the store still holds this save's optimistic state; a save that
 *  settled in between (newer) wins — then listeners are notified and the
 *  error is rethrown.
 *
 *  Note: a settled save does NOT re-apply the theme — the theme page
 *  applies its change live; init() is the only boot-time apply. (A
 *  cross-tab storage sync below swaps `current` the same way, also
 *  without re-applying.)
 *
 *  Concurrency: each save captures its own optimistic post-state. A
 *  rejection never clobbers a NEWER settled state, so with overlapping
 *  saves the last settlement wins, which converges to the host's merged
 *  state (pages save one control at a time in practice). The rollback
 *  target is `confirmed`, NOT this save's pre-state snapshot: when saves
 *  overlap, the pre-state can embed an earlier save's optimistic patch —
 *  if that earlier save failed too, restoring the pre-state would
 *  resurrect its never-persisted change (the phantom pre-state,
 *  W5-R7-F3). `confirmed` only advances on host confirmations, so a
 *  rollback always lands on the last known-good state. */
async function save(patch: Partial<SettingsState>): Promise<SettingsState> {
  const before = requireState();
  // validEntries drops foreign/wrong-typed keys up front, so the optimistic
  // preview matches what both hosts will actually persist.
  const applied = validEntries(patch);
  current = Object.assign({}, before, applied);
  const optimistic = current;
  try {
    const merged = await bridge.saveSettings(patch);
    current = merged; // both hosts resolve with a fresh, validated object
    confirmed = merged; // host-confirmed: the new known-good state
    notify(current);
    announceSaved(applied, before); // W5-R6-F2: a successful save announces
    return snapshot(current);
  } catch (err) {
    // Roll back, but never over a newer settlement: if `current` moved on
    // (a later save settled while this one was in flight), that newer
    // state is the honest one and stays.
    if (current === optimistic) {
      current = requireConfirmed(); // last host-confirmed state, not `before`
      notify(current);
    }
    throw err;
  }
}

function get(): SettingsState {
  return snapshot(requireState());
}

function onChange(cb: (s: SettingsState) => void): void {
  changeListeners.add(cb);
}

/** Cross-tab settings sync (W5-R7-F5) — see the header comment for the
 *  behavior contract. The listener is attached once at module load and
 *  stays inert until init() settles: `current` is null before that, and
 *  init()'s getSettings reads the same localStorage, so anything written
 *  by another tab in the meantime is picked up by init itself. */
function installStorageSync(): void {
  if (kind !== 'mock') return; // only the mock persists through localStorage
  window.addEventListener('storage', (ev) => {
    // Only the settings key; a deletion (newValue null) and a pre-init
    // event leave the in-memory store alone.
    if (ev.key !== SETTINGS_KEY || ev.newValue === null || current === null) return;
    try {
      const parsed: unknown = JSON.parse(ev.newValue);
      // The SAME coercion/validation rules as load (this is the exact
      // helper the mock's readSettings runs): unknown keys dropped, missing
      // keys defaulted, wrong types / out-of-scheme values substituted.
      const incoming = coerceSettings(parsed);
      current = incoming;
      confirmed = incoming; // the other tab's write is disk truth: known-good
      notify(current);
    } catch {
      // Malformed payload (hand-edited localStorage): keep the in-memory
      // state — the writing tab's readSettings guards the same way.
    }
  });
}

export const store: Store = {
  init,
  get,
  save,
  hostKind: kind,
  host: bridge,
  onChange,
};

// Attach the cross-tab listener once, at module load (see the header
// comment): the handler is a no-op until init() settles the first state.
installStorageSync();
