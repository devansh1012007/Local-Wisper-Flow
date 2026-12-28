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
import { THEMES } from '../themes/definitions.js';
export const DEFAULT_SETTINGS = {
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
    dictation_enabled: true,
    mic_device: '',
    // speech
    whisper_model_path: 'ggml-base.en.bin',
    whisper_language: 'auto',
    vad_threshold: 0.6,
    streaming_stt: true,
    streaming_min_segment_ms: 3000,
    streaming_pause_ms: 700,
    quiet_speech_boost: false,
    // cloud STT (consent-gated)
    stt_provider: 'local',
    stt_consent_accepted: false,
    // Issue #40: dictionary terms ride along on cloud requests by default
    // (the engine schema's pre-#40 behavior); true sends audio only.
    stt_cloud_dictionary_off: false,
    stt_language: 'indic-auto',
    stt_timeout_ms: 15000,
    stt_max_clips: 40,
    // cleanup LLM
    llm_model_path: '',
    cleanup_enabled: true,
    cleanup_min_words: 4,
    cleanup_timeout_ms: 2000,
    spoken_commands_aggressive: false,
    dictionary_fuzzy: true,
    snippet_mode: 'whole',
    command_timeout_ms: 8000,
    // injection / feedback / privacy
    inject_delay_ms: 0,
    sound_enabled: true,
    sound_volume: 0.3,
    history_enabled: true,
    keep_raw_in_history: false,
    history_max_entries: 1000,
    history_max_age_days: 90,
    debug_log_transcripts: false,
    // remote (gRPC)
    use_remote: false,
    remote_endpoint: 'localhost:50051',
    // GUI-only (web front-end)
    gui_theme: 'slate-noir',
};
/** Enum-valued keys, validated by membership (everything else by typeof).
 *  Kept beside the defaults because they ARE part of the schema.
 *  gui_theme is one of the 20 theme ids (definitions.ts is pure data, so
 *  importing it here creates no cycle); an unknown id falls back to the
 *  default 'slate-noir' — the same fallback applyTheme itself applies. */
const ENUMS = {
    stt_provider: new Set(['local', 'gnani', 'elevenlabs', 'muse']),
    snippet_mode: new Set(['whole', 'prefix']),
    gui_theme: new Set(THEMES.map((t) => t.id)),
};
/** Numeric keys with their allowed ranges — the ENGINE's own clamps,
 *  mirrored key-by-key from `SettingsStore::BuildSchema()`
 *  (src/core/SettingsStore.cpp, e.g. {"min_hold_ms", Int, 250, "", 50, 5000,
 *  false}). POLICY: a value outside the ENGINE's scheme is dropped and the
 *  DEFAULT is used, in the same additive-only schema spirit as unknown keys:
 *  the ENGINE clamps its inputs, and the GUI refuses to render values the
 *  engine itself would never keep (hand-edited config, corrupt JSON, NaN)
 *  rather than painting a slider outside its own min/max. Matching the
 *  engine clamps exactly means an engine-valid persisted value (set via the
 *  TUI or a hand-edited config.json, e.g. min_hold_ms=2000) survives the
 *  read and displays truthfully instead of silently dropping to the
 *  default. Nothing is destroyed on disk — the hosts only ever receive
 *  valid patches. (Page sliders may still render a narrower operating
 *  window via their own min/max args; RANGES here is the acceptance
 *  boundary for persisted and incoming values, not the slider geometry.) */
const RANGES = {
    hotkey_code: [0, 255], // Windows virtual-key code (default 165 = VK_RMENU)
    double_tap_window_ms: [100, 2000],
    min_hold_ms: [50, 5000],
    max_recording_ms: [1000, 120000],
    hands_free_silence_ms: [0, 10000],
    inject_delay_ms: [0, 500],
    sound_volume: [0, 1],
    vad_threshold: [0, 1],
    streaming_min_segment_ms: [1000, 30000],
    streaming_pause_ms: [300, 5000],
    stt_timeout_ms: [1000, 60000],
    stt_max_clips: [1, 200],
    cleanup_min_words: [1, 100],
    cleanup_timeout_ms: [200, 30000],
    command_timeout_ms: [500, 60000],
    history_max_entries: [10, 100000],
    history_max_age_days: [1, 3650],
};
/** Keep only entries the schema knows: a known key, the default's primitive
 *  type, and enum membership where applicable. Everything else — foreign
 *  keys from JS callers (including `__proto__` and other inherited names),
 *  stale keys from older GUIs, wrong-typed values — is dropped, mirroring
 *  the additive-only schema rule from types.ts. */
export function validEntries(raw) {
    const valid = {};
    if (typeof raw !== 'object' || raw === null)
        return valid;
    const source = raw; // narrowed to object above
    for (const key of Object.keys(source)) {
        // Own-property membership: foreign AND inherited names ('constructor',
        // '__proto__', ...) are rejected before anything is read.
        if (!Object.prototype.hasOwnProperty.call(DEFAULT_SETTINGS, key))
            continue;
        const def = DEFAULT_SETTINGS[key]; // own key: honest cast
        const value = source[key];
        if (def === undefined || value === undefined)
            continue; // impossible / no-op
        if (typeof value !== typeof def)
            continue; // wrong type: keep the default
        const allowed = ENUMS[key];
        if (allowed !== undefined && !allowed.has(value))
            continue;
        // Range policy (RANGES above): out-of-range or non-finite numbers are
        // dropped the same way as wrong types — the DEFAULT stands in.
        const range = RANGES[key];
        if (range !== undefined) {
            const v = value; // RANGES keys are numeric; typeof matched above
            const [min, max] = range;
            if (!Number.isFinite(v) || v < min || v > max)
                continue;
            if (key === 'hotkey_code' && !Number.isInteger(v))
                continue; // vkey codes are integers
        }
        valid[key] = value;
    }
    return valid;
}
/** A full snapshot from an untrusted or stale source, merged over the
 *  defaults: missing keys get their default, unknown keys disappear. The
 *  leading `{}` matters — it keeps Object.assign from mutating the shared
 *  DEFAULT_SETTINGS object. */
export function coerceSettings(raw) {
    return Object.assign({}, DEFAULT_SETTINGS, validEntries(raw));
}
