/** The app-facing settings store. FROZEN SHAPE — the shell and every page
 *  depend on this exactly:
 *
 *    store.init()     resolve the host, load settings, apply the theme
 *    store.get()      settings snapshot (throws before init())
 *    store.save(p)    optimistic merge + host save, rollback on rejection
 *    store.hostKind   'webview' inside the Windows app, 'mock' in a browser
 *    store.host        the HostBridge pages subscribe to (hostEvents)
 *    store.onChange   notified after every settled save (success or rollback)
 *
 *  Pages import hostEvents from here too (implementation in events.ts).
 */

import type { HostBridge, SettingsState } from './types.js';
import { DEFAULT_SETTINGS, validEntries } from './defaults.js';
import { applyTheme } from '../themes/registry.js';
import { createMockHost } from './host-mock.js';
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

/** Optimistic save: merge locally first, then let the host confirm. On
 *  rejection the pre-save snapshot is restored ONLY if the store still
 *  holds this save's optimistic state — a save that settled in between
 *  (newer) wins — then listeners are notified and the error is rethrown.
 *
 *  Note: a settled save does NOT re-apply the theme — the theme page
 *  applies its change live; init() is the only boot-time apply.
 *
 *  Concurrency: each save captures its own pre-state and its own optimistic
 *  post-state. A rejection never clobbers a NEWER settled state, so with
 *  overlapping saves the last settlement wins, which converges to the
 *  host's merged state (pages save one control at a time in practice). */
async function save(patch: Partial<SettingsState>): Promise<SettingsState> {
  const before = requireState();
  // validEntries drops foreign/wrong-typed keys up front, so the optimistic
  // preview matches what both hosts will actually persist.
  current = Object.assign({}, before, validEntries(patch));
  const optimistic = current;
  try {
    const merged = await bridge.saveSettings(patch);
    current = merged; // both hosts resolve with a fresh, validated object
    notify(current);
    return snapshot(current);
  } catch (err) {
    // Roll back to the pre-save snapshot, but never over a newer settlement:
    // if `current` moved on (a later save settled while this one was in
    // flight), that newer state is the honest one and stays.
    if (current === optimistic) {
      current = before;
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

export const store: Store = {
  init,
  get,
  save,
  hostKind: kind,
  host: bridge,
  onChange,
};
