/** Default settings + the runtime validation that protects them.
 *
 * The defaults mirror `SettingsStore::BuildSchema()` (README "Settings
 * reference") and are the single source of truth both host bridges validate
 * against. The schema is additive-only: a newer GUI may meet older stored
 * data, so every read merges over these defaults and drops what it does not
 * recognize. Dropping is safe for on-disk data because the GUI only ever
 * sends patches — unknown keys preserved by the C++ side are simply not
 * shown, never destroyed.
 */

import type { SettingsState } from './types.js';

export const DEFAULT_SETTINGS: SettingsState = {
  // hotkeys / capture
  hotkey_ptt: '',
  hotkey_handsfree: '',
  hotkey_cancel: 'Escape',
  hotkey_command: '',
  hotkey_paste_last: '',
  hotkey_code: 165,
  double_tap_window_ms: 400,
  min_hold_ms: 250,
  max_recording_ms: 30000,
  hands_free_silence_ms: 1500,
  avoid_altgr_conflict: true,
  // speech
  whisper_model_path: 'ggml-base.en.bin',
  whisper_language: 'auto',
  vad_threshold: 0.6,
  streaming_stt: true,
  streaming_min_segment_ms: 3000,
  streaming_pause_ms: 700,
  // cloud STT (consent-gated)
  stt_provider: 'local',
  stt_consent_accepted: false,
  stt_language: 'indic-auto',
  stt_timeout_ms: 15000,
  stt_max_clips: 40,
  // cleanup LLM
  llm_model_path: '',
  cleanup_enabled: true,
  cleanup_min_words: 4,
  cleanup_timeout_ms: 2000,
  spoken_commands_aggressive: false,
  snippet_mode: 'whole',
  command_timeout_ms: 8000,
  // injection / feedback / privacy
  inject_delay_ms: 0,
  sound_enabled: true,
  sound_volume: 0.3,
  history_enabled: true,
  debug_log_transcripts: false,
  // remote (gRPC)
  use_remote: false,
  remote_endpoint: 'localhost:50051',
  // GUI-only (web front-end)
  gui_theme: 'slate-noir',
};

/** Enum-valued keys, validated by membership (everything else by typeof).
 *  Kept beside the defaults because they ARE part of the schema. */
const ENUMS: Readonly<Record<string, ReadonlySet<string>>> = {
  stt_provider: new Set(['local', 'gnani', 'elevenlabs', 'muse']),
  snippet_mode: new Set(['whole', 'prefix']),
};

/** Keep only entries the schema knows: a known key, the default's primitive
 *  type, and enum membership where applicable. Everything else — foreign
 *  keys from JS callers (including `__proto__` and other inherited names),
 *  stale keys from older GUIs, wrong-typed values — is dropped, mirroring
 *  the additive-only schema rule from types.ts. */
export function validEntries(raw: unknown): Record<string, unknown> {
  const valid: Record<string, unknown> = {};
  if (typeof raw !== 'object' || raw === null) return valid;
  const source = raw as Record<string, unknown>; // narrowed to object above
  for (const key of Object.keys(source)) {
    // Own-property membership: foreign AND inherited names ('constructor',
    // '__proto__', ...) are rejected before anything is read.
    if (!Object.prototype.hasOwnProperty.call(DEFAULT_SETTINGS, key)) continue;
    const def: unknown = DEFAULT_SETTINGS[key as keyof SettingsState]; // own key: honest cast
    const value = source[key];
    if (def === undefined || value === undefined) continue; // impossible / no-op
    if (typeof value !== typeof def) continue; // wrong type: keep the default
    const allowed = ENUMS[key];
    if (allowed !== undefined && !allowed.has(value as string)) continue;
    valid[key] = value;
  }
  return valid;
}

/** A full snapshot from an untrusted or stale source, merged over the
 *  defaults: missing keys get their default, unknown keys disappear. The
 *  leading `{}` matters — it keeps Object.assign from mutating the shared
 *  DEFAULT_SETTINGS object. */
export function coerceSettings(raw: unknown): SettingsState {
  return Object.assign({}, DEFAULT_SETTINGS, validEntries(raw));
}
