/** Speech — hotkeys, capture timing, model, VAD, streaming segmentation and
 *  feedback tones. Owner: W2-B3 (Wave B). All 19 speech keys of the settings
 *  schema live on this page as ledger rows; every control commits straight
 *  to the store (optimistic merge; the store rolls back on rejection).
 *
 *  Live gating: the two streaming-timing rows REBUILD whenever streaming_stt
 *  settles, so the sliders are recreated with options.disabled (native
 *  input[disabled] + aria-disabled carry the real disabled semantics).
 *  initAll() must then re-run on the section: the router calls it once per
 *  route render, so a mid-page re-render re-attaches the data-attribute
 *  interactions itself (interactions/index.ts contract).
 */

import { registerPage } from '../router.js';
import { c } from '../components/index.js';
import type { SelectOption } from '../components/index.js';
import { store } from '../settings/store.js';
import { initAll } from '../interactions/index.js';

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

function render(root: HTMLElement): void {
  const s = store.get();

  const page = document.createElement('div');
  page.className = 'speech-page';

  /* ---- Hotkeys ---- */
  const hotkeys = reveal(c.section(
    'Hotkeys',
    'Global keys that start, stop and steer dictation.'));
  hotkeys.append(
    c.row('Press-to-talk key',
      c.input(s.hotkey_ptt, (v) => {
        void store.save({ hotkey_ptt: v });
      }, { mono: true, placeholder: 'Right Alt' }),
      'Key held to dictate — e.g. Right Alt'),
    c.row('Cancel key',
      c.input(s.hotkey_cancel, (v) => {
        void store.save({ hotkey_cancel: v });
      }, { mono: true }),
      'Cancels the running dictation'),
    c.row('Hands-free key',
      c.input(s.hotkey_handsfree, (v) => {
        void store.save({ hotkey_handsfree: v });
      }, { mono: true }),
      'Toggles hands-free mode — empty disables'),
    c.row('Command key',
      c.input(s.hotkey_command, (v) => {
        void store.save({ hotkey_command: v });
      }, { mono: true }),
      'Command mode on the selected text — empty disables'),
    c.row('Paste last key',
      c.input(s.hotkey_paste_last, (v) => {
        void store.save({ hotkey_paste_last: v });
      }, { mono: true }),
      'Pastes the last transcript — empty disables'),
  );

  /* ---- Capture timing ---- */
  const capture = reveal(c.section(
    'Capture timing',
    'How a press becomes a dictation.'));
  capture.append(
    c.row('Double-tap window',
      c.slider(s.double_tap_window_ms, 100, 1000, 50, (v) => {
        void store.save({ double_tap_window_ms: v });
      }, { unit: 'ms' }),
      'Double-tap detection window'),
    c.row('Minimum hold',
      c.slider(s.min_hold_ms, 100, 800, 50, (v) => {
        void store.save({ min_hold_ms: v });
      }, { unit: 'ms' }),
      'Shortest hold treated as dictation'),
    c.row('Maximum recording',
      c.slider(s.max_recording_ms, 5000, 60000, 5000, (v) => {
        void store.save({ max_recording_ms: v });
      }, { unit: 'ms' }),
      'Hard recording cap'),
    c.row('Hands-free silence',
      c.slider(s.hands_free_silence_ms, 500, 3000, 100, (v) => {
        void store.save({ hands_free_silence_ms: v });
      }, { unit: 'ms' }),
      'Silence that ends a hands-free utterance'),
    c.row('Paste delay',
      c.slider(s.inject_delay_ms, 0, 500, 10, (v) => {
        void store.save({ inject_delay_ms: v });
      }, { unit: 'ms' }),
      'Extra delay before paste for slow apps'),
    c.row('Avoid AltGr conflicts',
      c.toggle(s.avoid_altgr_conflict, (v) => {
        void store.save({ avoid_altgr_conflict: v });
      }),
      'Keep the dictation key off AltGr chords'),
  );

  /* ---- Speech model ---- */
  const model = reveal(c.section(
    'Speech model',
    'On-device Whisper plus the Silero voice-activity gate.'));
  model.append(
    c.row('Whisper model',
      c.input(s.whisper_model_path, (v) => {
        void store.save({ whisper_model_path: v });
      }, { mono: true, placeholder: 'ggml-base.en.bin' }),
      'Local Whisper ggml model — downloads are hash-checked in setup'),
    c.row('Language',
      c.select(s.whisper_language, LANGUAGE_OPTIONS, (v) => {
        void store.save({ whisper_language: v });
      }),
      'Language hint for local Whisper'),
    c.row('VAD threshold',
      c.slider(s.vad_threshold, 0.3, 0.9, 0.05, (v) => {
        void store.save({ vad_threshold: v });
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
          void store.save({ streaming_min_segment_ms: v });
        }, { unit: 'ms', disabled }),
        'Minimum audio before a segment may commit'),
      c.row('Commit pause',
        c.slider(st.streaming_pause_ms, 300, 2000, 100, (v) => {
          void store.save({ streaming_pause_ms: v });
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
        void store.save({ sound_enabled: v });
      }),
      'Tone feedback for dictation start and finish'),
    c.row('Tone volume',
      c.slider(s.sound_volume, 0, 1, 0.05, (v) => {
        void store.save({ sound_volume: v });
      }, { format: (v) => v.toFixed(2) }),
      'Tone volume'),
  );

  page.append(hotkeys, capture, model, streaming, feedback);
  root.append(page);
}

export function register(): void {
  registerPage({ id: 'speech', title: 'Speech', nav: true, render });
}
