/** WebView2 host bridge — speaks the JSON protocol documented at the bottom
 *  of types.ts over window.chrome.webview. This is the bridge used inside
 *  the Windows app; in a plain browser the factory throws (resolveHost()
 *  in store.ts is what decides which bridge to build).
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
import { coerceSettings, validEntries } from './defaults.js';

/** Narrow shape of the script object WebView2 injects into every page — the
 *  only part of window.chrome the GUI may ever touch. Deliberately NOT
 *  exported: pages must go through a HostBridge (CONVENTIONS.md rule 6). */
interface WebView2 {
  postMessage(message: unknown): void;
  addEventListener(type: 'message', listener: (event: { data: unknown }) => void): void;
  removeEventListener(type: 'message', listener: (event: { data: unknown }) => void): void;
}

/** Hosts get 10 s to answer; after that the request rejects with
 *  "host timeout: <cmd>" so the UI can surface a hung host instead of
 *  spinning forever. */
const HOST_TIMEOUT_MS = 10000;

/** window.chrome is not in lib.dom, so read it through this optional local
 *  view instead of augmenting Window globally (and never through `any`). */
function webview(): WebView2 | undefined {
  const w = window as Window & { readonly chrome?: { readonly webview?: WebView2 } };
  return w.chrome?.webview;
}

/** Factory-guarded accessor: returns the bridge with a definite type so
 *  hoisted closures (request et al.) never see the optional. */
function requireWebview(): WebView2 {
  const b = webview();
  if (b === undefined) {
    throw new Error(
      'WebView2 host unavailable: window.chrome.webview is missing (plain browser — use resolveHost/createMockHost)',
    );
  }
  return b;
}

/** True inside the Windows app. chrome.webview is injected before any page
 *  script runs, so a synchronous probe is reliable and stable for the
 *  whole page lifetime. */
export function hasWebView2(): boolean {
  return webview() !== undefined;
}

// ---------------------------------------------------------------------------
// Payload validation: host messages arrive as unknown JSON. Everything is
// checked through type guards before entering the typed world — no `as`
// casts on data.
// ---------------------------------------------------------------------------

function isRecord(value: unknown): value is Record<string, unknown> {
  return typeof value === 'object' && value !== null;
}

function isDayStats(value: unknown): value is DayStats {
  return (
    isRecord(value) &&
    typeof value['dictations'] === 'number' &&
    typeof value['words'] === 'number' &&
    typeof value['corrections'] === 'number'
  );
}

function isHistoryEntry(value: unknown): value is HistoryEntry {
  return (
    isRecord(value) &&
    typeof value['id'] === 'string' &&
    typeof value['at'] === 'string' &&
    typeof value['app'] === 'string' &&
    typeof value['text'] === 'string' &&
    typeof value['words'] === 'number' &&
    typeof value['cleanup'] === 'boolean'
  );
}

function isDictionaryEntry(value: unknown): value is DictionaryEntry {
  return (
    isRecord(value) &&
    typeof value['id'] === 'string' &&
    typeof value['spoken'] === 'string' &&
    typeof value['written'] === 'string'
  );
}

function isSnippetEntry(value: unknown): value is SnippetEntry {
  return (
    isRecord(value) &&
    typeof value['id'] === 'string' &&
    typeof value['trigger'] === 'string' &&
    typeof value['expands'] === 'string'
  );
}

function isAppProfile(value: unknown): value is AppProfile {
  return (
    isRecord(value) &&
    typeof value['id'] === 'string' &&
    typeof value['match'] === 'string' &&
    typeof value['pasteChord'] === 'string' &&
    (value['toneProfile'] === 'default' ||
      value['toneProfile'] === 'soft' ||
      value['toneProfile'] === 'none')
  );
}

function isList<T>(value: unknown, guard: (item: unknown) => item is T): value is T[] {
  return Array.isArray(value) && value.every((item) => guard(item));
}

function isSttTestOutcome(value: unknown): value is SttTestOutcome {
  return (
    isRecord(value) &&
    typeof value['attempted'] === 'boolean' &&
    typeof value['ok'] === 'boolean' &&
    typeof value['provider'] === 'string' &&
    typeof value['category'] === 'string' &&
    typeof value['latencyMs'] === 'number' &&
    typeof value['detail'] === 'string'
  );
}

function isHostEvent(value: unknown): value is HostEvent {
  if (!isRecord(value)) return false;
  switch (value['type']) {
    case 'dictation':
      return (
        (value['state'] === 'idle' ||
          value['state'] === 'listening' ||
          value['state'] === 'thinking' ||
          value['state'] === 'done') &&
        (value['text'] === undefined || typeof value['text'] === 'string')
      );
    case 'level':
      return typeof value['level'] === 'number';
    case 'stats':
      return isDayStats(value['today']);
    case 'history-appended':
      return isHistoryEntry(value['entry']);
    default:
      return false;
  }
}

/** One in-flight request. settle(false, errorText) rejects; settle(true,
 *  result) passes the payload through the call's `accept` validator. */
interface Pending {
  settle: (ok: boolean, value: unknown) => void;
}

export function createWebView2Host(): HostBridge {
  // requireWebview (not the raw accessor) so hoisted closures like request()
  // see a definite type — TS does not carry narrowing into hoisted functions.
  const bridge = requireWebview();

  const listeners = new Set<(e: HostEvent) => void>();
  const pending = new Map<number, Pending>();
  let nextId = 0;

  function onMessage(event: { data: unknown }): void {
    let data: unknown = event.data;
    if (typeof data === 'string') {
      // Hosts may post with PostWebMessageAsString: raw JSON text.
      try {
        data = JSON.parse(data);
      } catch {
        return; // not a message for us — never kill the pipe
      }
    }
    if (!isRecord(data)) return;

    // Push events: { event: HostEvent }
    if (data['event'] !== undefined) {
      const pushed = data['event'];
      if (isHostEvent(pushed)) {
        for (const listener of listeners) {
          try {
            listener(pushed);
          } catch (err) {
            console.error('lwf: host event listener threw', err);
          }
        }
      }
      return;
    }

    // Responses: { id, ok, result | error }
    const id = data['id'];
    if (typeof id !== 'number') return;
    const entry = pending.get(id);
    if (entry === undefined) return; // unknown or already settled
    pending.delete(id);
    if (data['ok'] === true) {
      entry.settle(true, data['result']);
    } else {
      entry.settle(false, data['error']);
    }
  }

  bridge.addEventListener('message', onMessage);

  function request<T>(
    cmd: string,
    accept: (result: unknown) => T,
    extra?: { patch?: Record<string, unknown>; limit?: number },
  ): Promise<T> {
    return new Promise<T>((resolve, reject) => {
      const id = ++nextId;
      const timer = setTimeout(() => {
        pending.delete(id);
        reject(new Error(`host timeout: ${cmd}`));
      }, HOST_TIMEOUT_MS);
      pending.set(id, {
        settle: (ok: boolean, value: unknown): void => {
          clearTimeout(timer);
          if (!ok) {
            reject(
              new Error(
                typeof value === 'string' && value.length > 0 ? value : `host error: ${cmd}`,
              ),
            );
            return;
          }
          try {
            resolve(accept(value));
          } catch (err) {
            // Malformed results surface as ordinary rejections.
            reject(err instanceof Error ? err : new Error(`host: malformed ${cmd} result`));
          }
        },
      });
      const message: Record<string, unknown> = { id, cmd };
      if (extra !== undefined) {
        if (extra.patch !== undefined) message['patch'] = extra.patch;
        if (extra.limit !== undefined) message['limit'] = extra.limit;
      }
      bridge.postMessage(message);
    });
  }

  /** An accept() that validates a list of guarded entries. */
  function list<T>(guard: (item: unknown) => item is T): (result: unknown) => T[] {
    return (result: unknown): T[] => {
      if (!isList(result, guard)) throw new Error('host: malformed list result');
      return result;
    };
  }

  return {
    getSettings: (): Promise<SettingsState> => request('getSettings', coerceSettings),

    saveSettings: (patch: Partial<SettingsState>): Promise<SettingsState> => {
      // Same drop-foreign-keys rule as the mock (defaults.ts), so a stray
      // key can never make the real host reject a save.
      return request('saveSettings', coerceSettings, { patch: validEntries(patch) });
    },

    onEvent(cb: (e: HostEvent) => void): void {
      listeners.add(cb);
    },

    offEvent(cb: (e: HostEvent) => void): void {
      listeners.delete(cb); // real unsubscribe: the closure is dropped
    },

    getHistory: (limit: number): Promise<HistoryEntry[]> =>
      request('getHistory', list(isHistoryEntry), { limit }),

    getDictionary: (): Promise<DictionaryEntry[]> =>
      request('getDictionary', list(isDictionaryEntry)),

    getSnippets: (): Promise<SnippetEntry[]> => request('getSnippets', list(isSnippetEntry)),

    getProfiles: (): Promise<AppProfile[]> => request('getProfiles', list(isAppProfile)),

    completeOnboarding: (): Promise<void> =>
      request('completeOnboarding', (): undefined => undefined),

    // Issue #54: the provider test command. The host answers with the
    // guarded SttTestOutcome; a host that never implements the command
    // rejects (the request timeout), which the page surfaces as an honest
    // failure instead of a fabricated pass.
    // A type guard is not assignable to request's accept (a plain-returning
    // transform), so narrow-and-return in one wrapper - the list() pattern.
    sttTest: (): Promise<SttTestOutcome> =>
      request('sttTest', (result: unknown): SttTestOutcome => {
        if (!isSttTestOutcome(result)) throw new Error('host: malformed sttTest result');
        return result;
      }),
  };
}
