/** Speech — hotkeys, capture (device, timing, quiet-speech boost), model,
 *  VAD, streaming segmentation and feedback tones. Owner: W2-B3 (Wave B);
 *  W6-D3 fixes: honest hotkey grammar copy (W5-R4-F5), the mic_device
 *  input (W5-R4-F4) and the quiet_speech_boost toggle (W5-R4-F8a). All
 *  19 schema speech keys plus those two engine keys live on this page as
 *  ledger rows; every control commits straight to the store (optimistic
 *  merge; the store rolls back on rejection).
 *
 *  Issue #48 (mic picker / live meter, honest scope): this front-end is a
 *  browser page served by a host bridge — it has NO device enumeration of
 *  the engine's capture devices (the HostBridge protocol has no listDevices
 *  command; the frozen contract is settings + push events only). So
 *  mic_device stays a free-text input here, and the live level meter draws
 *  ONLY from the host's `level` events ({ type: 'level'; level: number },
 *  types.ts) — real engine audio inside the Windows app, nothing at all in
 *  a plain browser (the MockHost deliberately never invents level data),
 *  where the fallback notice explains that the picker + meter need the
 *  desktop host. No level is ever fabricated. The real picker lives in the
 *  Linux TUI (SettingsMenuModel) where the enumeration seam exists.
 *
 *  Live gating: the two streaming-timing rows REBUILD whenever streaming_stt
 *  settles, so the sliders are recreated with options.disabled (native
 *  input[disabled] + aria-disabled carry the real disabled semantics).
 *  initAll() must then re-run on the section: the router calls it once per
 *  route render, so a mid-page re-render re-attaches the data-attribute
 *  interactions itself (interactions/index.ts contract).
 */

import { registerPage, onRouteChange } from '../router.js';
import { c } from '../components/index.js';
import type { SelectOption } from '../components/index.js';
import { store, hostEvents } from '../settings/store.js';
import { initAll } from '../interactions/index.js';
import { engineSettings, saveEngineKeys } from './shared.js';
import type { EngineSettings } from './shared.js';

/** Local Whisper language hint — value 'auto' lets Whisper autodetect. */
const LANGUAGE_OPTIONS: SelectOption[] = [
  { value: 'auto', label: 'Auto' },
  { value: 'en', label: 'English' },
  { value: 'hi', label: 'Hindi' },
  { value: 'de', label: 'German' },
  { value: 'fr', label: 'French' },
  { value: 'es', label: 'Spanish' },
  { value: 'ja', label: 'Japanese' },
];

/** data-reveal carrier — mask sweep on entry (reveal-mask.ts contract). */
function reveal(el: HTMLElement): HTMLElement {
  el.setAttribute('data-reveal', '');
  return el;
}

/* ---- #48: the mic meter (host `level` events only) ---------------------- */

/** The level subscription of the previous render — cleaned at the top of
 *  render() and, via the one route-change listener registered below, after
 *  every navigation away (the home.ts lifecycle pattern: module-level refs
 *  because the store has no unsubscribe). */
let unsubLevel: (() => void) | null = null;

onRouteChange(() => {
  unsubLevel?.();
  unsubLevel = null;
});

/** The meter word's three honest states + silence — computed ONLY from a
 *  level the host actually pushed (never invented, see the header). */
type LevelState = 'ok' | 'quiet' | 'clip' | 'silent';

function levelState(level: number): LevelState {
  if (level >= 0.98) return 'clip';
  if (level > 0 && level < 0.02) return 'quiet';
  if (level === 0) return 'silent';
  return 'ok';
}

function levelBadge(state: LevelState): HTMLSpanElement {
  switch (state) {
    case 'clip':
      return c.statusBadge('warn', 'Clipping \u2014 lower the input gain or move away');
    case 'quiet':
      return c.statusBadge('warn', 'Too quiet \u2014 raise the input gain or check the mic');
    case 'silent':
      return c.statusBadge('idle', 'Silent');
    default:
      return c.statusBadge('ok', 'Level OK');
  }
}

/** The meter block: a hairline track + accent fill (width = the level), a
 *  role=meter exposing 0..1 to assistive tech, and the status badge whose
 *  word carries the state (color never alone, CONVENTIONS.md rule 5). */
function buildMicMeter(): { root: HTMLElement; setLevel: (level: number) => void } {
  const root = document.createElement('div');
  root.className = 'speech-meter';
  const bar = document.createElement('div');
  bar.className = 'speech-meter__bar';
  bar.setAttribute('role', 'meter');
  bar.setAttribute('aria-valuemin', '0');
  bar.setAttribute('aria-valuemax', '1');
  bar.setAttribute('aria-valuenow', '0');
  bar.setAttribute('aria-label', 'Microphone level (host events)');
  const fill = document.createElement('span');
  fill.className = 'speech-meter__fill';
  fill.style.width = '0%';
  bar.append(fill);
  let badge = levelBadge('silent');
  root.append(bar, badge);
  let current: LevelState = 'silent';
  const setLevel = (level: number): void => {
    const clamped = Math.max(0, Math.min(1, level));
    fill.style.width = `${Math.round(clamped * 100)}%`;
    bar.setAttribute('aria-valuenow', clamped.toFixed(2));
    const next = levelState(clamped);
    if (next !== current) {
      const fresh = levelBadge(next);
      badge.replaceWith(fresh);
      badge = fresh;
      current = next;
    }
  };
  return { root, setLevel };
}

/** The browser-preview fallback notice (#48): no host -> no device list,
 *  no levels. Says what works instead (the exact-name free text) and where
 *  the picker + meter actually live. */
function micMeterNotice(): HTMLElement {
  const p = document.createElement('p');
  p.className = 'speech-meter__note';
  p.textContent =
    'A device picker and a live level meter need the desktop host \u2014 this ' +
    'browser preview has no engine audio and no capture-device list. Keep the ' +
    'exact device name (empty = system default); local-wisper-flow doctor prints ' +
    'the device names the engine sees.';
  return p;
}

function render(root: HTMLElement): void {
  // #48: tear down the previous render's level subscription before the
  // rebuilt page drops its elements (same discipline as home.ts's demo).
  unsubLevel?.();
  unsubLevel = null;

  // engineSettings(): the snapshot widened with the engine keys this page
  // wires that the schema type does not carry yet (see shared.ts).
  const s = engineSettings();

  const page = document.createElement('div');
  page.className = 'speech-page';

  /* ---- Hotkeys ----
   *
   *  Grammar truth (W5-R4-F5): the engine's parser (HotkeyBinding::Parse,
   *  src/core/HotkeyBinding.cpp) splits chords on '+' and matches whole
   *  tokens against a fixed name list — 'RightAlt', NOT 'Right Alt' (a
   *  space inside a name is unparseable and the engine warns + drops the
   *  binding). Named keys: Ctrl/Control, Shift, Alt, LeftAlt, RightAlt,
   *  Win/Windows/Super, Escape/Esc, Space, Tab, Insert/Ins, CapsLock,
   *  ScrollLock, Pause; F1..F24; or a 0xNN hex code. Single letters are
   *  NOT valid tokens. The copy below teaches only spellings the parser
   *  accepts. These are free-text inputs (no key-capture UI) — the
   *  helpers carry the grammar. */
  const hotkeys = reveal(c.section(
    'Hotkeys',
    'Global keys that start, stop and steer dictation.'));
  hotkeys.append(
    c.row('Press-to-talk key',
      c.input(s.hotkey_ptt, (v) => {
        return store.save({ hotkey_ptt: v });
      }, { mono: true, placeholder: 'RightAlt' }),
      'Key held to dictate — type the key name without spaces, joining chords with + (e.g. RightAlt, Ctrl+Win, F5); single letters are not supported'),
    c.row('Cancel key',
      c.input(s.hotkey_cancel, (v) => {
        return store.save({ hotkey_cancel: v });
      }, { mono: true }),
      'Cancels the running dictation — key name without spaces, e.g. Escape'),
    c.row('Hands-free key',
      c.input(s.hotkey_handsfree, (v) => {
        return store.save({ hotkey_handsfree: v });
      }, { mono: true }),
      'Toggles hands-free mode — empty disables; key name without spaces, e.g. Ctrl+Win'),
    c.row('Command key',
      c.input(s.hotkey_command, (v) => {
        return store.save({ hotkey_command: v });
      }, { mono: true }),
      'Command mode on the selected text — empty disables; key name without spaces, e.g. F9'),
    c.row('Paste last key',
      c.input(s.hotkey_paste_last, (v) => {
        return store.save({ hotkey_paste_last: v });
      }, { mono: true }),
      'Pastes the last transcript — empty disables; key name without spaces, e.g. Insert'),
  );

  /* ---- Capture timing ---- */
  const capture = reveal(c.section(
    'Capture timing',
    'How a press becomes a dictation.'));

  /* Boost quiet speech (W5-R4-F8a, engine key quiet_speech_boost, default
   * false): the engine lifts the loudness of quiet speech segments before
   * STT (DictationEngine's NormalizeLoudness paths). Label + helper are
   * the engine's own prior UI copy. The settle-sync mirrors the store
   * after the save so a dropped or rolled-back patch never leaves the
   * toggle showing an unpersisted state. */
  const boostToggle = c.toggle(s.quiet_speech_boost === true, (v) => {
    void saveEngineKeys({ quiet_speech_boost: v })
      .then(() => syncBoost(store.get()))
      .catch(() => syncBoost(store.get()));
  });
  function syncBoost(state: EngineSettings): void {
    boostToggle.setAttribute(
      'aria-checked', state.quiet_speech_boost === true ? 'true' : 'false');
  }

  // #48: the mic meter rides right under the mic_device row. Inside the
  // desktop host the engine pushes real `level` events while capturing ->
  // the bar + the too-quiet/clipping words. In a plain browser the MockHost
  // never pushes any -> the fallback notice instead (no invented levels).
  const micMeter =
    store.hostKind === 'webview' ? buildMicMeter() : null;
  if (micMeter !== null) {
    unsubLevel = hostEvents(store.host, (e) => {
      if (e.type === 'level') micMeter.setLevel(e.level);
    });
  }
  const micMeterBlock = micMeter !== null ? micMeter.root : micMeterNotice();

  capture.append(
    // Microphone device (W5-R4-F4, engine key mic_device, default "") — the
    // input/capture side of the section. Empty = the session default; an
    // unmatched name falls back to the default device with a logged
    // warning (src/main.cpp W08-1) — hence "exact device name". The Linux
    // daemon applies a changed name at the next dictation (#48); the
    // Windows app reads it at startup.
    c.row('Microphone device',
      c.input(s.mic_device ?? '', (v) => {
        return saveEngineKeys({ mic_device: v });
      }, { mono: true }),
      'Empty = system default. Exact device name as the engine sees it.'),
    micMeterBlock,
    c.row('Double-tap window',
      c.slider(s.double_tap_window_ms, 100, 1000, 50, (v) => {
        return store.save({ double_tap_window_ms: v });
      }, { unit: 'ms' }),
      'Double-tap detection window'),
    c.row('Minimum hold',
      c.slider(s.min_hold_ms, 100, 800, 50, (v) => {
        return store.save({ min_hold_ms: v });
      }, { unit: 'ms' }),
      'Shortest hold treated as dictation'),
    c.row('Maximum recording',
      c.slider(s.max_recording_ms, 5000, 60000, 5000, (v) => {
        return store.save({ max_recording_ms: v });
      }, { unit: 'ms' }),
      'Hard recording cap'),
    c.row('Hands-free silence',
      c.slider(s.hands_free_silence_ms, 500, 3000, 100, (v) => {
        return store.save({ hands_free_silence_ms: v });
      }, { unit: 'ms' }),
      'Silence that ends a hands-free utterance'),
    c.row('Paste delay',
      c.slider(s.inject_delay_ms, 0, 500, 10, (v) => {
        return store.save({ inject_delay_ms: v });
      }, { unit: 'ms' }),
      'Extra delay before paste for slow apps'),
    c.row('Avoid AltGr conflicts',
      c.toggle(s.avoid_altgr_conflict, (v) => {
        return store.save({ avoid_altgr_conflict: v });
      }),
      'Keep the dictation key off AltGr chords'),
    c.row('Boost quiet speech', boostToggle, 'Lifts a soft voice without clipping'),
  );

  /* ---- Speech model ---- */
  const model = reveal(c.section(
    'Speech model',
    'On-device Whisper plus the Silero voice-activity gate.'));
  model.append(
    c.row('Whisper model',
      c.input(s.whisper_model_path, (v) => {
        return store.save({ whisper_model_path: v });
      }, { mono: true, placeholder: 'ggml-base.en.bin' }),
      'Local Whisper ggml model — downloads are hash-checked in setup'),
    c.row('Language',
      c.select(s.whisper_language, LANGUAGE_OPTIONS, (v) => {
        return store.save({ whisper_language: v });
      }),
      'Language hint for local Whisper'),
    c.row('VAD threshold',
      c.slider(s.vad_threshold, 0.3, 0.9, 0.05, (v) => {
        return store.save({ vad_threshold: v });
      }, { format: (v) => v.toFixed(2) }),
      'Silero VAD speech threshold — higher ignores more quiet audio'),
  );

  /* ---- Streaming ----
   * The two timing rows are gated live by streaming_stt: on every settled
   * toggle commit the group is rebuilt with options.disabled so the sliders
   * carry native disabled semantics (input[disabled] + aria-disabled), and
   * the .is-disabled class dims the whole group — labels and helpers
   * included. Values are re-read from the store so the rows always mirror
   * the persisted state. */
  const streaming = reveal(c.section(
    'Streaming',
    'Long dictations can land as segments instead of one block.'));

  const buildTimingRows = (disabled: boolean): HTMLElement => {
    const st = store.get();
    const group = document.createElement('div');
    group.className = 'speech-timing';
    if (disabled) group.classList.add('is-disabled');
    group.append(
      c.row('Minimum segment',
        c.slider(st.streaming_min_segment_ms, 1000, 10000, 500, (v) => {
          return store.save({ streaming_min_segment_ms: v });
        }, { unit: 'ms', disabled }),
        'Minimum audio before a segment may commit'),
      c.row('Commit pause',
        c.slider(st.streaming_pause_ms, 300, 2000, 100, (v) => {
          return store.save({ streaming_pause_ms: v });
        }, { unit: 'ms', disabled }),
        'Pause length that commits a segment'),
    );
    return group;
  };

  let timingRows = buildTimingRows(!s.streaming_stt);
  const syncTimingRows = (streamingOn: boolean): void => {
    const next = buildTimingRows(!streamingOn);
    timingRows.replaceWith(next);
    timingRows = next;
    // Re-attach the micro-interactions on the fresh rows: the router runs
    // initAll once per route render, not after mid-page re-renders.
    initAll(streaming);
  };

  streaming.append(
    c.row('Commit in segments',
      c.toggle(s.streaming_stt, (v) => {
        void store.save({ streaming_stt: v })
          .then((merged) => syncTimingRows(merged.streaming_stt))
          .catch(() => syncTimingRows(store.get().streaming_stt));
      }),
      'Commit long dictations in segments at pauses'),
    timingRows,
  );

  /* ---- Feedback ----
   * Start/finish tones (README "Settings reference": sound_enabled "tone
   * feedback", sound_volume 0.3 "tone volume"). */
  const feedback = reveal(c.section(
    'Feedback',
    'Tones that mark when a dictation starts and finishes.'));
  feedback.append(
    c.row('Tone feedback',
      c.toggle(s.sound_enabled, (v) => {
        return store.save({ sound_enabled: v });
      }),
      'Tone feedback for dictation start and finish'),
    c.row('Tone volume',
      c.slider(s.sound_volume, 0, 1, 0.05, (v) => {
        return store.save({ sound_volume: v });
      }, { format: (v) => v.toFixed(2) }),
      'Tone volume'),
  );

  page.append(hotkeys, capture, model, streaming, feedback);
  root.append(page);
}

export function register(): void {
  registerPage({ id: 'speech', title: 'Speech', nav: true, render });
}
