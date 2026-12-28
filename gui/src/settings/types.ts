/** Host bridge + settings model contract.
 *
 *  The GUI never touches config.json or the OS: everything flows through a
 *  HostBridge. In the browser the MockHost serves a localStorage-backed
 *  settings store plus clearly-labeled demo data; in the Windows app the
 *  WebView2Host speaks the JSON message protocol below. The protocol is
 *  documented here so the C++ host side can be written against it later.
 *
 *  Settings keys mirror `SettingsStore::BuildSchema()` (README "Settings
 *  reference"). Additive only; unknown keys preserved.
 */

export interface SettingsState {
  // hotkeys / capture
  hotkey_ptt: string;
  hotkey_handsfree: string;
  hotkey_cancel: string;
  hotkey_command: string;
  hotkey_paste_last: string;
  hotkey_code: number;
  double_tap_window_ms: number;
  min_hold_ms: number;
  max_recording_ms: number;
  hands_free_silence_ms: number;
  avoid_altgr_conflict: boolean;
  // engine master switch (SettingsStore: {"dictation_enabled", Bool, 1})
  dictation_enabled: boolean;
  // capture device (SettingsStore: {"mic_device", String, ""} — empty = system
  // default. #48: the Linux daemon's reload applies a changed name at the
  // next dictation; the Windows app still reads it once at startup, so a
  // change there needs a restart)
  mic_device: string;
  // speech
  whisper_model_path: string;
  whisper_language: string;
  vad_threshold: number;
  streaming_stt: boolean;
  streaming_min_segment_ms: number;
  streaming_pause_ms: number;
  // lift soft segments without clipping (engine-side, SettingsStore Bool 0)
  quiet_speech_boost: boolean;
  // cloud STT (consent-gated)
  stt_provider: 'local' | 'gnani' | 'elevenlabs' | 'muse';
  stt_consent_accepted: boolean;
  // Issue #40: opt-out for attaching personal-dictionary terms to cloud STT
  // requests (Gnani/ElevenLabs send them as "keyterms", Muse as "keywords").
  // false = the pre-#40 behavior: terms ride along with the audio. Mirrors
  // the engine schema row of the same name (SettingsStore BuildSchema).
  stt_cloud_dictionary_off: boolean;
  stt_language: string;
  stt_timeout_ms: number;
  stt_max_clips: number;
  // cleanup LLM
  llm_model_path: string;
  cleanup_enabled: boolean;
  cleanup_min_words: number;
  cleanup_timeout_ms: number;
  spoken_commands_aggressive: boolean;
  dictionary_fuzzy: boolean;
  // engine modes (SnippetStore.cpp: `contains` matches anywhere; anything
  // else is whole-phrase). 'prefix' was never an engine value.
  snippet_mode: 'whole' | 'contains';
  command_timeout_ms: number;
  // injection / feedback / privacy
  inject_delay_ms: number;
  sound_enabled: boolean;
  sound_volume: number;
  history_enabled: boolean;
  keep_raw_in_history: boolean;
  history_max_entries: number;
  history_max_age_days: number;
  debug_log_transcripts: boolean;
  // remote (gRPC)
  use_remote: boolean;
  remote_endpoint: string;
  // GUI-only (web front-end)
  gui_theme: string;
}

export type HostEvent =
  | { type: 'dictation'; state: 'idle' | 'listening' | 'thinking' | 'done'; text?: string }
  | { type: 'level'; level: number } // 0..1 mic level
  | { type: 'stats'; today: DayStats }
  | { type: 'history-appended'; entry: HistoryEntry };

export interface DayStats {
  dictations: number;
  words: number;
  corrections: number;
}

export interface HistoryEntry {
  id: string;
  at: string; // ISO timestamp
  app: string;
  text: string;
  words: number;
  cleanup: boolean;
}

export interface DictionaryEntry {
  id: string;
  spoken: string;
  written: string;
}

export interface SnippetEntry {
  id: string;
  trigger: string;
  expands: string;
}

export interface AppProfile {
  id: string;
  match: string;
  pasteChord: string;
  toneProfile: 'default' | 'soft' | 'none';
}

export interface HostBridge {
  /** full settings snapshot */
  getSettings(): Promise<SettingsState>;
  /** partial update; resolves with the merged state; unknown keys rejected */
  saveSettings(patch: Partial<SettingsState>): Promise<SettingsState>;
  onEvent(cb: (e: HostEvent) => void): void;
  /** Remove a listener added by onEvent. Optional (additive): a host that
   *  cannot unsubscribe keeps the tombstone fallback in events.ts. */
  offEvent?(cb: (e: HostEvent) => void): void;
  getHistory(limit: number): Promise<HistoryEntry[]>;
  getDictionary(): Promise<DictionaryEntry[]>;
  getSnippets(): Promise<SnippetEntry[]>;
  getProfiles(): Promise<AppProfile[]>;
  /** "not now" — user dismissed onboarding */
  completeOnboarding(): Promise<void>;
  /** Issue #54: run the configured cloud provider's connectivity/key test
   * (0.1 s of silence; redacted category + latency). Optional (additive,
   * like offEvent): hosts without the command surface an honest refusal —
   * the page must never fabricate a result. */
  sttTest?(): Promise<SttTestOutcome>;
}

/** The provider test's answer, as the host bridge reports it (issue #54).
 * `attempted=false` is a refusal or degrade (consent/key missing, or no
 * host stack) — `detail` carries the redacted reason; `category` is the
 * provider's redacted failure vocabulary when a round-trip ran. */
export interface SttTestOutcome {
  attempted: boolean;
  ok: boolean;
  provider: string;
  category: string;
  latencyMs: number;
  detail: string;
}

/** WebView2 JSON protocol (for the future C++ host; stable shape):
 *  guest -> host:  { id, cmd: "getSettings" | "saveSettings" | "getHistory"
 *                    | "getDictionary" | "getSnippets" | "getProfiles"
 *                    | "completeOnboarding" | "sttTest", patch?, limit? }
 *  host -> guest:  { id, ok: true, result } | { id, ok: false, error }
 *  host push:     { event: HostEvent }
 * The WebView2Host in host-webview.ts implements HostBridge over this
 * shape via window.chrome.webview.postMessage.
 */
