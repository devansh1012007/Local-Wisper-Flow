/** Home — the dashboard. Greeting + hotkey hero (with a scripted demo
 *  dictation on the mock host) with the engine's master dictation switch
 *  (W6-D3), today's numbers behind a skeleton handoff, the live dictation
 *  state, recent dictations, getting-started steps and quick links.
 *  Owner: pages agent (Wave B), deepened from the Wave-A skeleton. All
 *  sections carry data-reveal (mask sweep on entry). */
import { registerPage, onRouteChange } from '../router.js';
import { c } from '../components/index.js';
import { store, hostEvents } from '../settings/store.js';
import { skeletonHandoff, motionOkay } from '../interactions/index.js';
import { setStatus } from '../shell.js';
import { fmtTime, engineSettings, saveEngineKeys } from './shared.js';
const ZERO_STATS = { dictations: 0, words: 0, corrections: 0 };
/** Onboarding-dismissal key — GUI-LOCAL state by design, NOT engine state
 *  (W5-R4-F10): the engine's natural key (first_run, the Windows wizard
 *  flag in the engine schema) is not part of the GUI settings surface and
 *  is unowned by it. Both hosts provide localStorage (the browser directly;
 *  WebView2 inside the Windows app), so this direct read — technically a
 *  bypass of the HostBridge, kept deliberately because the bridge contract
 *  has no read-back for onboarding — works in both. The MOCK host mirrors
 *  the key (host-mock.ts writes the same literal from its
 *  completeOnboarding implementation), so the dismissal sticks in the
 *  browser demo; keep the literal in sync with host-mock.ts. */
const ONBOARDED_KEY = 'lwf-gui-onboarded';
const DEMO_SENTENCE = 'The quick brown fox jumps over the lazy dog';
/** Idle bar heights (px) of the fake level meter — the static "waveform"
 *  glyph; live levels overwrite these from JS. */
const WAVE_REST = [3, 6, 4, 6, 3];
/** Subscriptions from the previous render (cleaned at the top of render). */
let cancelStatsWait = null;
let unsubDictation = null;
/** Demo dictation lifecycle (mock host only). All timers live at module
 *  level so BOTH a re-render of Home and a route change can tear them down:
 *  stopSimulation() runs at the top of render() and — via the listener
 *  registered once below — once after every route change. */
let simRunning = false;
let simInterval = 0; // the fake level meter's setInterval (0 = none)
let simTimers = []; // the scripted status timeouts
let simReset = null; // UI teardown of the running demo
function stopSimulation() {
    const wasRunning = simRunning;
    if (simInterval !== 0) {
        window.clearInterval(simInterval);
        simInterval = 0;
    }
    for (const t of simTimers)
        window.clearTimeout(t);
    simTimers = [];
    if (simReset) {
        simReset();
        simReset = null;
    }
    simRunning = false;
    // leaving mid-demo must not strand the topbar on "Listening"
    if (wasRunning)
        setStatus('idle', 'Idle');
}
// exactly one registration for the app's lifetime (bounded, never removed)
onRouteChange(stopSimulation);
function reveal(el) {
    el.setAttribute('data-reveal', '');
    return el;
}
function statValue(n) {
    const s = document.createElement('span');
    s.className = 'home-stat-value';
    s.textContent = String(n);
    return s;
}
/** "—" — the host contract has no streak data yet, so none is invented. */
function streakValue() {
    const s = document.createElement('span');
    s.className = 'home-stat-value muted';
    s.textContent = '\u2014';
    return s;
}
function dictationBadge(state) {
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
/** Hero hotkey chip with a display clamp: a long host-provided chord must
 *  not stretch the lead sentence across the page. Over 24 chars the visible
 *  text becomes the first 24 + an ellipsis; the full chord stays reachable
 *  via title (hover) — and via the chip's aria-label, which c.hotkeyChip
 *  already set to the full value before the clamp. */
function clampedHotkeyChip(keys) {
    const chip = c.hotkeyChip(keys);
    if (keys.length > 24) {
        chip.title = keys;
        chip.textContent = `${keys.slice(0, 24)}\u2026`;
    }
    return chip;
}
/** The push-to-talk key the ENGINE will actually listen on (W5-R4-F9),
 *  mirroring HotkeyBinding::LoadBindings' fallback chain
 *  (src/core/HotkeyBinding.cpp:198-212): the hotkey_ptt chord when set
 *  (raw-empty check, exactly like the engine — it never trims before the
 *  fallback); otherwise the legacy hotkey_code vkey (165 = RightAlt; any
 *  other non-zero code as 0x<hex>, the engine's own canonical spelling);
 *  hotkey_code 0 with no chord means nothing is configured and the
 *  engine's documented default Ctrl+Win stays live. The hero used to
 *  hardcode 'Right Alt' — a spelling the engine grammar cannot even parse. */
function pttLabel(s) {
    if (s.hotkey_ptt !== '')
        return s.hotkey_ptt;
    if (s.hotkey_code === 165)
        return 'RightAlt';
    if (s.hotkey_code !== 0)
        return `0x${s.hotkey_code.toString(16)}`;
    return 'Ctrl+Win';
}
/** Hero chip live-sync (W5-R4-F9): the chip must mirror the configured
 *  key even when another surface commits a change while Home is open (the
 *  Speech page's inputs, a second tab through the store's cross-tab
 *  sync). store.onChange has no unsubscribe, so — like the onRouteChange
 *  registration below — exactly ONE listener lives for the app's
 *  lifetime, holding the current chip through a module-level ref; it
 *  no-ops when the label did not move or the old render is gone. */
let heroChipEl = null;
let heroChipLabel = '';
store.onChange((s) => {
    if (heroChipEl === null || !heroChipEl.isConnected)
        return;
    const label = pttLabel(s);
    if (label === heroChipLabel)
        return;
    const next = clampedHotkeyChip(label);
    heroChipEl.replaceWith(next);
    heroChipEl = next;
    heroChipLabel = label;
});
/** One hairline row of the recent-dictations list: mono muted time, then
 *  app + one-line text (ellipsis). */
function recentRow(entry) {
    const row = document.createElement('div');
    row.className = 'home-recent__row';
    const time = document.createElement('time');
    time.className = 'home-recent__time';
    time.dateTime = entry.at; // machine-readable; the label is the shared
    // zero-padded HH:MM (24h, local) — same formatter as the History ledger
    time.textContent = fmtTime(entry.at);
    const body = document.createElement('div');
    body.className = 'home-recent__body';
    const app = document.createElement('span');
    app.className = 'home-recent__app';
    app.textContent = entry.app;
    const text = document.createElement('span');
    text.className = 'home-recent__text';
    text.textContent = entry.text;
    body.append(app, text);
    row.append(time, body);
    return row;
}
/** The demo's "Done" beat: the sentence lands at the top of the list. */
function prependDemo(list) {
    if (!list.isConnected)
        return; // defensive: mid-demo route change
    const empty = list.querySelector('.home-recent__empty');
    if (empty)
        empty.remove();
    list.prepend(recentRow({ at: new Date().toISOString(), app: 'Demo', text: DEMO_SENTENCE }));
    // keep the "3 most recent" promise
    const rows = list.querySelectorAll('.home-recent__row');
    if (rows.length > 3)
        rows.item(rows.length - 1)?.remove();
}
/** True when onboarding was dismissed ("not now"). A locked localStorage
 *  (sandboxed iframe etc.) reports onboarded so the block can never become
 *  an undismissable nag. */
function isOnboarded() {
    try {
        return window.localStorage.getItem(ONBOARDED_KEY) !== null;
    }
    catch {
        return true;
    }
}
/** Resolve with the first 'stats' host event, or zeros after 600ms. */
function waitForStats(onDone) {
    let settled = false;
    let unsub = null;
    let timer = 0;
    const finish = (st) => {
        if (settled)
            return;
        settled = true;
        if (timer !== 0)
            window.clearTimeout(timer);
        if (unsub) {
            unsub();
            unsub = null;
        }
        if (cancelStatsWait === cancel)
            cancelStatsWait = null;
        onDone(st);
    };
    const cancel = () => finish(ZERO_STATS);
    cancelStatsWait = cancel;
    unsub = hostEvents(store.host, (e) => {
        if (e.type === 'stats')
            finish(e.today);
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
function render(root) {
    // clean up the previous render's subscriptions before wiring new ones
    if (cancelStatsWait) {
        cancelStatsWait();
        cancelStatsWait = null;
    }
    if (unsubDictation) {
        unsubDictation();
        unsubDictation = null;
    }
    stopSimulation(); // and any demo dictation still in flight
    // ---- Ready when you are — hotkey chip inline in the lead sentence ----
    // engineSettings(): the snapshot widened with the engine keys this page
    // wires that the schema type does not carry yet (see shared.ts).
    const s = engineSettings();
    const hero = c.section('Ready when you are');
    // W5-R4-F9: the chip shows the key the ENGINE will actually listen on —
    // the configured chord, or the hotkey_code fallback chain, or the
    // engine's documented default Ctrl+Win — never a hardcoded guess. The
    // module refs feed the store.onChange live-sync above.
    const chipLabel = pttLabel(s);
    const heroChip = clampedHotkeyChip(chipLabel);
    heroChipEl = heroChip;
    heroChipLabel = chipLabel;
    const lead = document.createElement('p');
    lead.className = 'home-lead';
    lead.append('Hold ', heroChip, ' and speak \u2014 the text lands in the app you\u2019re typing in.');
    const actions = document.createElement('div');
    actions.className = 'home-actions';
    // Recent dictations — built here so the demo (below) can prepend into it
    const recent = c.section('Recent dictations', 'Your latest dictations, most recent first.');
    const recentList = document.createElement('div');
    recentList.className = 'home-recent';
    recentList.setAttribute('data-skeleton', '');
    recentList.setAttribute('data-skeleton-template', 'rows');
    // The scripted demo dictation — mock host only (a browser has no real
    // microphone to pretend with). Listening → thinking → done → idle, with
    // the topbar status word and a fake level meter driving it.
    if (store.hostKind === 'mock') {
        const wave = document.createElement('span');
        wave.className = 'home-wave';
        wave.setAttribute('aria-hidden', 'true');
        const bars = [];
        for (const h of WAVE_REST) {
            const bar = document.createElement('span');
            bar.className = 'home-wave__bar';
            bar.style.height = `${h}px`;
            bars.push(bar);
            wave.append(bar);
        }
        const rest = () => {
            bars.forEach((bar, i) => {
                bar.style.height = `${WAVE_REST[i] ?? 3}px`;
            });
        };
        const tryBtn = c.button('Try a dictation', () => {
            if (simRunning)
                return; // one demo at a time; the button is disabled
            simRunning = true;
            tryBtn.disabled = true;
            tryBtn.setAttribute('aria-disabled', 'true');
            if (label !== null)
                label.textContent = 'Listening\u2026';
            setStatus('listening', 'Listening');
            wave.classList.add('is-live');
            simReset = () => {
                wave.classList.remove('is-live');
                rest();
                tryBtn.disabled = false;
                tryBtn.removeAttribute('aria-disabled');
                if (label !== null)
                    label.textContent = 'Try a dictation';
            };
            if (motionOkay()) {
                // fake mic level: random bar heights every ~120ms. Reduced motion:
                // no interval — the bars stay at their static heights and only the
                // statuses switch.
                simInterval = window.setInterval(() => {
                    for (const bar of bars) {
                        bar.style.height = `${3 + Math.round(Math.random() * 13)}px`;
                    }
                }, 120);
            }
            const at = (ms, fn) => {
                simTimers.push(window.setTimeout(fn, ms));
            };
            at(2500, () => {
                setStatus('thinking', 'Thinking');
                if (simInterval !== 0) {
                    window.clearInterval(simInterval);
                    simInterval = 0;
                }
                rest(); // bars settle back down (the CSS height transition)
            });
            at(2500 + 1200, () => {
                setStatus('done', 'Done');
                prependDemo(recentList);
            });
            at(2500 + 1200 + 1500, () => {
                stopSimulation(); // UI reset + the topbar goes back to idle
            });
        }, { variant: 'primary', icon: 'mic' });
        const label = tryBtn.querySelector('.btn__label');
        actions.append(wave, tryBtn);
    }
    actions.append(c.button('Change key', () => {
        location.hash = '#/speech';
    }, { variant: 'ghost', icon: 'keyboard' }));
    /* ---- Master switch — the engine's dictation_enabled gate (W5-R4-F6).
     *  Flipping it off pauses dictation everywhere: the engine ignores
     *  hotkey and trigger events while the gate is closed. The settle-sync
     *  mirrors the store after the save so a dropped or rolled-back patch
     *  never leaves the toggle showing an unpersisted state. */
    const masterToggle = c.toggle(s.dictation_enabled ?? true, (v) => {
        void saveEngineKeys({ dictation_enabled: v })
            .then(() => syncMaster(store.get()))
            .catch(() => syncMaster(store.get()));
    });
    function syncMaster(state) {
        masterToggle.setAttribute('aria-checked', (state.dictation_enabled ?? true) ? 'true' : 'false');
    }
    hero.append(lead, actions, c.row('Dictation enabled', masterToggle, 'Master switch for the whole engine'));
    root.append(reveal(hero));
    // ---- Getting started — only until onboarding is dismissed ----
    if (!isOnboarded()) {
        const onboard = c.section('Getting started', 'Three steps to your first dictation.');
        const steps = document.createElement('ol');
        steps.className = 'home-onboard__steps';
        const defs = [
            { label: '1. Pick your dictation key', speech: true },
            { label: '2. Test the microphone', speech: true },
            { label: '3. Dictate anywhere' },
        ];
        for (const def of defs) {
            const li = document.createElement('li');
            li.className = 'home-onboard__step';
            const text = document.createElement('span');
            text.className = 'home-onboard__text';
            text.textContent = def.label;
            li.append(text);
            if (def.speech === true) {
                li.append(c.button('Open', () => {
                    location.hash = '#/speech';
                }, { variant: 'ghost', ariaLabel: `Speech settings \u2014 ${def.label}` }));
            }
            steps.append(li);
        }
        const dismiss = c.button('Dismiss', () => {
            // "not now" — the host persists the flag; the block hides in place
            void store.host.completeOnboarding();
            onboard.remove();
        }, { variant: 'quiet' });
        onboard.append(steps, dismiss);
        root.append(reveal(onboard));
    }
    // ---- Today — hairline rows behind a skeleton handoff ----
    const today = c.section('Today', 'Your dictation day at a glance.');
    const stats = document.createElement('div');
    stats.className = 'home-stats';
    skeletonHandoff(stats, () => new Promise((resolve) => {
        waitForStats((st) => {
            stats.append(c.row('Dictations', statValue(st.dictations)), c.row('Words', statValue(st.words)), c.row('Corrections', statValue(st.corrections)), c.row('Streak', streakValue()));
            resolve();
        });
    }));
    today.append(stats);
    root.append(reveal(today));
    // ---- Dictation state — a live status word mirroring the host ----
    const stateSec = c.section('Dictation state');
    let badge = dictationBadge('idle');
    unsubDictation = hostEvents(store.host, (e) => {
        if (e.type !== 'dictation')
            return;
        const next = dictationBadge(e.state);
        badge.replaceWith(next);
        badge = next;
    });
    stateSec.append(c.row('State', badge));
    root.append(reveal(stateSec));
    // ---- Recent dictations — the 3 latest, behind a skeleton handoff ----
    skeletonHandoff(recentList, () => store.host.getHistory(3).then((entries) => {
        if (entries.length === 0) {
            const p = document.createElement('p');
            p.className = 'home-recent__empty';
            p.textContent = 'No dictations yet \u2014 hold your key and speak.';
            recentList.append(p);
            return;
        }
        for (const entry of entries)
            recentList.append(recentRow(entry));
    }));
    recent.append(recentList, c.button('See all', () => {
        location.hash = '#/history';
    }, { variant: 'ghost', icon: 'history' }));
    root.append(reveal(recent));
    // ---- Quick links ----
    const quick = c.section('Quick links');
    const links = document.createElement('div');
    links.className = 'home-quick';
    links.append(c.button('Speech settings', () => {
        location.hash = '#/speech';
    }, { variant: 'ghost', icon: 'settings' }), c.button('Cleanup rules', () => {
        location.hash = '#/cleanup';
    }, { variant: 'ghost', icon: 'broom' }), c.button('History', () => {
        location.hash = '#/history';
    }, { variant: 'ghost', icon: 'history' }));
    quick.append(links);
    root.append(reveal(quick));
}
export function register() {
    registerPage({ id: 'home', title: 'Home', nav: true, render });
}
