/** Mock host bridge — the plain-browser side of CONVENTIONS.md rule 6 (no
 *  network, no telemetry: all data flows through a HostBridge). Settings
 *  persist in localStorage; every other collection serves clearly-labeled
 *  demo data with no real personal data in it. The shell badges this host
 *  as a browser demo.
 */

import type {
  AppProfile,
  DayStats,
  DictionaryEntry,
  HistoryEntry,
  HostBridge,
  HostEvent,
  SettingsState,
  SnippetEntry,
  SttTestOutcome,
} from './types.js';
import { DEFAULT_SETTINGS, coerceSettings, validEntries } from './defaults.js';

/** The localStorage key the mock persists settings under. Exported for
 *  store.ts's cross-tab `storage` listener (W5-R7-F5), which must filter on
 *  exactly this key — the single definition keeps the two from drifting. */
export const SETTINGS_KEY = 'lwf-gui-settings';
const ONBOARDED_KEY = 'lwf-gui-onboarded';

interface KV {
  get(key: string): string | null;
  set(key: string, value: string): void;
}

/** localStorage behind try/catch with an in-memory twin. Browsers throw
 *  SecurityError on some origins (file://, blocked cookies, sandboxed
 *  iframes) — sometimes on the bare `localStorage` access — and
 *  QuotaExceededError mid-session. Everything written is mirrored into a
 *  Map, and after the first storage failure the disk copy is abandoned for
 *  the rest of the session, so the session stays consistent either way. */
function createKV(): KV {
  const mem = new Map<string, string>();
  let storage: Storage | null = null;
  try {
    storage = window.localStorage; // the bare access can throw too
  } catch {
    storage = null;
  }
  let dead = false; // set on the first storage failure

  return {
    get(key: string): string | null {
      if (!dead && storage !== null) {
        try {
          const stored = storage.getItem(key);
          if (stored !== null) {
            mem.set(key, stored); // keep the twin warm for later failures
            return stored;
          }
          return null; // storage stays authoritative while it works
        } catch {
          dead = true;
        }
      }
      const cached = mem.get(key);
      return cached === undefined ? null : cached;
    },
    set(key: string, value: string): void {
      mem.set(key, value);
      if (!dead && storage !== null) {
        try {
          storage.setItem(key, value);
        } catch {
          dead = true; // quota/lockdown: memory-only from here on
        }
      }
    },
  };
}

/** Demo "today" counters — round demo numbers, not fabricated precision. */
const DEMO_TODAY: DayStats = { dictations: 24, words: 1273, corrections: 11 };

/** ISO timestamp `hours` before now. */
function ago(hours: number): string {
  return new Date(Date.now() - Math.round(hours * 3600000)).toISOString();
}

/** Eight dictation-style entries over the last three days, most recent
 *  first. `words` is the actual word count of `text`; the cleanup=true
 *  entries read LLM-tidied (punctuation, casing), the raw ones do not. */
const DEMO_HISTORY: readonly HistoryEntry[] = [
  { id: 'h1', at: ago(0.4), app: 'Slack', text: 'Send the updated plan to the team before Friday', words: 9, cleanup: true },
  { id: 'h2', at: ago(1.5), app: 'Notepad', text: 'note to self check the CI logs for the flaky test', words: 11, cleanup: false },
  { id: 'h3', at: ago(6), app: 'Chrome', text: 'the quick brown fox jumps over the lazy dog', words: 9, cleanup: false },
  { id: 'h4', at: ago(26), app: 'Slack', text: "let's circle back on the pricing question next week", words: 9, cleanup: true },
  { id: 'h5', at: ago(30), app: 'Word', text: 'export the report as PDF and email it to Dana', words: 10, cleanup: true },
  { id: 'h6', at: ago(49), app: 'Terminal', text: 'kill the node process listening on port three zero', words: 9, cleanup: false },
  { id: 'h7', at: ago(54), app: 'Terminal', text: 'add a checkpoint after the merge step so we can resume', words: 11, cleanup: true },
  { id: 'h8', at: ago(71), app: 'Notepad', text: 'remind me to water the plants tomorrow morning', words: 8, cleanup: false },
];

const DEMO_DICTIONARY: readonly DictionaryEntry[] = [
  { id: 'd1', spoken: 'new line', written: '\n' },
  { id: 'd2', spoken: 'em dash', written: '—' },
  { id: 'd3', spoken: 'wisper flow', written: 'WisperFlow' },
  { id: 'd4', spoken: 'open bracket', written: '[' },
  { id: 'd5', spoken: 'close bracket', written: ']' },
  { id: 'd6', spoken: 'smiley', written: ':)' },
];

const DEMO_SNIPPETS: readonly SnippetEntry[] = [
  { id: 's1', trigger: 'addr', expands: '42 Sample Street, Demo City' },
  { id: 's2', trigger: 'sig', expands: '— sent from Local WisperFlow' },
  { id: 's3', trigger: 'todo', expands: '[ ] ' },
  { id: 's4', trigger: 'mtg', expands: 'meeting' },
  { id: 's5', trigger: 'q1', expands: 'Q1 planning' },
];

const DEMO_PROFILES: readonly AppProfile[] = [
  { id: 'p1', match: 'Slack', pasteChord: 'Ctrl+V', toneProfile: 'default' },
  { id: 'p2', match: 'WindowsTerminal', pasteChord: 'Ctrl+Shift+V', toneProfile: 'soft' },
  { id: 'p3', match: 'WINWORD', pasteChord: 'Ctrl+V', toneProfile: 'default' },
  { id: 'p4', match: 'chrome', pasteChord: 'Ctrl+V', toneProfile: 'none' },
];

/** The browser demo host. */
export function createMockHost(): HostBridge {
  const kv = createKV();

  /** Every call pays the same 40-80 ms round-trip: the mock must feel like
   *  a host process, and skeleton loading states (interactions/skeleton)
   *  need a real gap to be demoable at all. */
  const delay = (): Promise<void> =>
    new Promise<void>((resolve) => {
      setTimeout(resolve, 40 + Math.random() * 40);
    });

  function readSettings(): SettingsState {
    const raw = kv.get(SETTINGS_KEY);
    if (raw === null) return { ...DEFAULT_SETTINGS };
    try {
      const parsed: unknown = JSON.parse(raw);
      return coerceSettings(parsed); // merge over defaults, drop unknowns
    } catch {
      return { ...DEFAULT_SETTINGS }; // corrupt JSON: start from defaults
    }
  }

  return {
    async getSettings(): Promise<SettingsState> {
      await delay();
      return readSettings();
    },

    async saveSettings(patch: Partial<SettingsState>): Promise<SettingsState> {
      await delay();
      // validEntries drops foreign keys before the merge, so the stored JSON
      // stays exactly the schema (defaults.ts explains why that is safe).
      const next: SettingsState = Object.assign({}, readSettings(), validEntries(patch));
      kv.set(SETTINGS_KEY, JSON.stringify(next));
      return { ...next }; // fresh object: callers may not mutate our state
    },

    onEvent(cb: (e: HostEvent) => void): void {
      // Exactly one stats push to the newly attached listener, so the Home
      // page can populate its counters. No artificial dictation/level
      // events — a browser demo must not pretend a microphone exists — so
      // there is no listener list to dispatch to either.
      try {
        cb({ type: 'stats', today: { ...DEMO_TODAY } });
      } catch (err) {
        console.error('lwf: mock host listener threw', err);
      }
    },

    offEvent(cb: (e: HostEvent) => void): void {
      // The mock keeps NO listener collection (onEvent is a one-shot stats
      // push, see above), so there is nothing to delete: the callback is
      // never retained past that single synchronous call. Present anyway so
      // events.ts drops its tombstone for this host too.
      void cb;
    },

    async getHistory(limit: number): Promise<HistoryEntry[]> {
      await delay();
      const count = Math.max(0, Math.min(limit, DEMO_HISTORY.length));
      // Copies out: pages may not mutate the demo data in place.
      return DEMO_HISTORY.slice(0, count).map((entry) => ({ ...entry }));
    },

    async getDictionary(): Promise<DictionaryEntry[]> {
      await delay();
      return DEMO_DICTIONARY.map((entry) => ({ ...entry }));
    },

    async getSnippets(): Promise<SnippetEntry[]> {
      await delay();
      return DEMO_SNIPPETS.map((entry) => ({ ...entry }));
    },

    async getProfiles(): Promise<AppProfile[]> {
      await delay();
      return DEMO_PROFILES.map((entry) => ({ ...entry }));
    },

    async completeOnboarding(): Promise<void> {
      await delay();
      kv.set(ONBOARDED_KEY, '1'); // "not now" — dismissed onboarding
    },

    // Issue #54: the browser demo's honest refusal. A plain-browser host has
    // no provider stack, no environment key and no network access — the
    // provider test can only run inside the real host on the machine with
    // the key (the CLI: `local-wisper-flow stt test`). Never a fabricated
    // result, never a real request (CONVENTIONS.md rule 6).
    async sttTest(): Promise<SttTestOutcome> {
      await delay();
      return {
        attempted: false,
        ok: false,
        provider: '',
        category: '',
        latencyMs: 0,
        detail:
          'browser demo: no host process here — run "local-wisper-flow stt test" on the machine with your key',
      };
    },
  };
}
