/** WebView2 host bridge — speaks the JSON protocol documented at the bottom
 *  of types.ts over window.chrome.webview. This is the bridge used inside
 *  the Windows app; in a plain browser the factory throws (resolveHost()
 *  in store.ts is what decides which bridge to build).
 */
import { coerceSettings, validEntries } from './defaults.js';
/** Hosts get 10 s to answer; after that the request rejects with
 *  "host timeout: <cmd>" so the UI can surface a hung host instead of
 *  spinning forever. */
const HOST_TIMEOUT_MS = 10000;
/** window.chrome is not in lib.dom, so read it through this optional local
 *  view instead of augmenting Window globally (and never through `any`). */
function webview() {
    const w = window;
    return w.chrome?.webview;
}
/** Factory-guarded accessor: returns the bridge with a definite type so
 *  hoisted closures (request et al.) never see the optional. */
function requireWebview() {
    const b = webview();
    if (b === undefined) {
        throw new Error('WebView2 host unavailable: window.chrome.webview is missing (plain browser — use resolveHost/createMockHost)');
    }
    return b;
}
/** True inside the Windows app. chrome.webview is injected before any page
 *  script runs, so a synchronous probe is reliable and stable for the
 *  whole page lifetime. */
export function hasWebView2() {
    return webview() !== undefined;
}
// ---------------------------------------------------------------------------
// Payload validation: host messages arrive as unknown JSON. Everything is
// checked through type guards before entering the typed world — no `as`
// casts on data.
// ---------------------------------------------------------------------------
function isRecord(value) {
    return typeof value === 'object' && value !== null;
}
function isDayStats(value) {
    return (isRecord(value) &&
        typeof value['dictations'] === 'number' &&
        typeof value['words'] === 'number' &&
        typeof value['corrections'] === 'number');
}
function isHistoryEntry(value) {
    return (isRecord(value) &&
        typeof value['id'] === 'string' &&
        typeof value['at'] === 'string' &&
        typeof value['app'] === 'string' &&
        typeof value['text'] === 'string' &&
        typeof value['words'] === 'number' &&
        typeof value['cleanup'] === 'boolean');
}
function isDictionaryEntry(value) {
    return (isRecord(value) &&
        typeof value['id'] === 'string' &&
        typeof value['spoken'] === 'string' &&
        typeof value['written'] === 'string');
}
function isSnippetEntry(value) {
    return (isRecord(value) &&
        typeof value['id'] === 'string' &&
        typeof value['trigger'] === 'string' &&
        typeof value['expands'] === 'string');
}
function isAppProfile(value) {
    return (isRecord(value) &&
        typeof value['id'] === 'string' &&
        typeof value['match'] === 'string' &&
        typeof value['pasteChord'] === 'string' &&
        (value['toneProfile'] === 'default' ||
            value['toneProfile'] === 'soft' ||
            value['toneProfile'] === 'none'));
}
function isList(value, guard) {
    return Array.isArray(value) && value.every((item) => guard(item));
}
function isSttTestOutcome(value) {
    return (isRecord(value) &&
        typeof value['attempted'] === 'boolean' &&
        typeof value['ok'] === 'boolean' &&
        typeof value['provider'] === 'string' &&
        typeof value['category'] === 'string' &&
        typeof value['latencyMs'] === 'number' &&
        typeof value['detail'] === 'string');
}
function isHostEvent(value) {
    if (!isRecord(value))
        return false;
    switch (value['type']) {
        case 'dictation':
            return ((value['state'] === 'idle' ||
                value['state'] === 'listening' ||
                value['state'] === 'thinking' ||
                value['state'] === 'done') &&
                (value['text'] === undefined || typeof value['text'] === 'string'));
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
export function createWebView2Host() {
    // requireWebview (not the raw accessor) so hoisted closures like request()
    // see a definite type — TS does not carry narrowing into hoisted functions.
    const bridge = requireWebview();
    const listeners = new Set();
    const pending = new Map();
    let nextId = 0;
    function onMessage(event) {
        let data = event.data;
        if (typeof data === 'string') {
            // Hosts may post with PostWebMessageAsString: raw JSON text.
            try {
                data = JSON.parse(data);
            }
            catch {
                return; // not a message for us — never kill the pipe
            }
        }
        if (!isRecord(data))
            return;
        // Push events: { event: HostEvent }
        if (data['event'] !== undefined) {
            const pushed = data['event'];
            if (isHostEvent(pushed)) {
                for (const listener of listeners) {
                    try {
                        listener(pushed);
                    }
                    catch (err) {
                        console.error('lwf: host event listener threw', err);
                    }
                }
            }
            return;
        }
        // Responses: { id, ok, result | error }
        const id = data['id'];
        if (typeof id !== 'number')
            return;
        const entry = pending.get(id);
        if (entry === undefined)
            return; // unknown or already settled
        pending.delete(id);
        if (data['ok'] === true) {
            entry.settle(true, data['result']);
        }
        else {
            entry.settle(false, data['error']);
        }
    }
    bridge.addEventListener('message', onMessage);
    function request(cmd, accept, extra) {
        return new Promise((resolve, reject) => {
            const id = ++nextId;
            const timer = setTimeout(() => {
                pending.delete(id);
                reject(new Error(`host timeout: ${cmd}`));
            }, HOST_TIMEOUT_MS);
            pending.set(id, {
                settle: (ok, value) => {
                    clearTimeout(timer);
                    if (!ok) {
                        reject(new Error(typeof value === 'string' && value.length > 0 ? value : `host error: ${cmd}`));
                        return;
                    }
                    try {
                        resolve(accept(value));
                    }
                    catch (err) {
                        // Malformed results surface as ordinary rejections.
                        reject(err instanceof Error ? err : new Error(`host: malformed ${cmd} result`));
                    }
                },
            });
            const message = { id, cmd };
            if (extra !== undefined) {
                if (extra.patch !== undefined)
                    message['patch'] = extra.patch;
                if (extra.limit !== undefined)
                    message['limit'] = extra.limit;
            }
            bridge.postMessage(message);
        });
    }
    /** An accept() that validates a list of guarded entries. */
    function list(guard) {
        return (result) => {
            if (!isList(result, guard))
                throw new Error('host: malformed list result');
            return result;
        };
    }
    return {
        getSettings: () => request('getSettings', coerceSettings),
        saveSettings: (patch) => {
            // Same drop-foreign-keys rule as the mock (defaults.ts), so a stray
            // key can never make the real host reject a save.
            return request('saveSettings', coerceSettings, { patch: validEntries(patch) });
        },
        onEvent(cb) {
            listeners.add(cb);
        },
        offEvent(cb) {
            listeners.delete(cb); // real unsubscribe: the closure is dropped
        },
        getHistory: (limit) => request('getHistory', list(isHistoryEntry), { limit }),
        getDictionary: () => request('getDictionary', list(isDictionaryEntry)),
        getSnippets: () => request('getSnippets', list(isSnippetEntry)),
        getProfiles: () => request('getProfiles', list(isAppProfile)),
        completeOnboarding: () => request('completeOnboarding', () => undefined),
        // Issue #54: the provider test command. The host answers with the
        // guarded SttTestOutcome; a host that never implements the command
        // rejects (the request timeout), which the page surfaces as an honest
        // failure instead of a fabricated pass.
        // A type guard is not assignable to request's accept (a plain-returning
        // transform), so narrow-and-return in one wrapper - the list() pattern.
        sttTest: () => request('sttTest', (result) => {
            if (!isSttTestOutcome(result))
                throw new Error('host: malformed sttTest result');
            return result;
        }),
    };
}
