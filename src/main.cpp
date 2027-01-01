#include "core/ConfigManager.h"

#include <iostream>
#include <string>

#ifdef _WIN32
#include "audio/MiniaudioCapture.h"
#include "audio/TonePlayer.h"
#include "core/AppContextResolver.h"
#include "core/CommandModeController.h"
#include "core/DictationCleanup.h"
#include "core/DictationEngine.h"
#include "core/DictationFSM.h"
#include "core/DictionaryStore.h"
#include "core/EngineTypes.h"
#include "core/HistoryStore.h"
#include "core/HotkeyBinding.h"
#include "core/HotkeyTracker.h"
#include "core/IClock.h"
#include "core/IEngineSink.h"
#include "core/ILlmProvider.h"
#include "core/IInferenceProvider.h"
#include "core/InjectionException.h"
#include "core/ITextInjector.h"
#include "core/Log.h"
#include "core/PersonalDictionary.h"
#include "core/SettingsStore.h"
#include "core/SnippetStore.h"
#include "core/SpokenCommandProcessor.h"
#include "core/StatsStore.h"
#include "core/TextPipeline.h"
#include "core/TransformManager.h"
#include "core/TransformStore.h"
#include "core/AppVersion.h"
#include "core/CloudKeyterms.h"
#include "core/ConsentGate.h"
#include "core/CrashReporter.h"
#include "core/SttRouter.h"
#include "core/UiBus.h"
#include "core/UnavailableProviders.h"
#include "llm/LocalLlamaProvider.h"
#include "os/ActiveWindow.h"
#include "os/CrashHandler.h"
#include "os/DataDir.h"
#include "os/LinuxCleanupPrompts.h"
#include "os/LinuxSecrets.h"
#include "os/SingleInstance.h"
#include "os/WindowsHotkeyListener.h"
#include "os/WindowsTextInjector.h"
#include "os/WindowsTray.h"
#include "os/WindowsTrayModel.h"
#include "stt/cloud/ElevenLabsProvider.h"
#include "stt/cloud/GnaniProvider.h"
#include "stt/cloud/LanguageMap.h"
#include "os/ModelSleepState.h"
#include "stt/cloud/ProviderLanguages.h"
#include "stt/cloud/MuseProvider.h"
#include "stt/cloud/RetryingTransport.h"
#include "stt/cloud/WindowsHttpClient.h"
#include "stt/DictionaryPrompt.h"
#include "stt/LocalProviderStack.h"
#include "stt/LocalWhisperProvider.h"
#include "ui/MainWindow.h"
#include "ui/Overlay.h"
#include "ui/theme/ThemePalette.h"
#include "ui/pages/DictionaryPage.h"
#include "ui/pages/HistoryPage.h"
#include "ui/pages/InsightsPage.h"
#include "ui/pages/ProfilesPage.h"
#include "ui/pages/SnippetsPage.h"
#include "ui/pages/TransformsPage.h"
#ifdef LWF_HAVE_VAD
#include "vad/SileroVadProvider.h"
#endif

#include <windows.h>
#include <shellapi.h>  // ShellExecuteA + SW_SHOWNORMAL for the OpenLogsFolder command

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

constexpr std::uint32_t kSampleRate = 16000;

// W03-4 rework (post-fix review, RV-FB N1): the Log singleton's transcript
// opt-in is the second half of debug_log_transcripts. The engine-side flag
// alone can never write a transcript (double gate: engine flag + Log
// opt-in + Debug level), so every surface that builds a ConfigManager must
// push the setting into Log, or the documented flag stays end-to-end dead.
void ApplyTranscriptLogSettings(ConfigManager& config) {
    const bool on = config.Store().GetBool("debug_log_transcripts");
    lwf::Log::SetTranscriptLogging(on);
    if (on) {
        // Transcript lines are written at Debug level (Log::Transcript), so
        // opting in also lowers the level - the user explicitly asked for
        // debug transcript logging.
        lwf::Log::SetLevel(lwf::LogLevel::Debug);
    }
}

// Single-slot attention message written by the engine thread and drained by
// the main loop. Keeps every UI call on the main thread.
class AttentionBox {
public:
    void Set(std::string message) {
        std::lock_guard<std::mutex> lock(mutex_);
        message_ = std::move(message);
        pending_ = true;
    }

    bool Take(std::string& out) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!pending_) {
            return false;
        }
        pending_ = false;
        out = message_;
        return true;
    }

private:
    std::mutex mutex_;
    std::string message_;
    bool pending_ = false;
};

// Issue #52 (live partial transcript): same single-slot shape as
// AttentionBox for the partial line. The engine's streaming path writes on
// the StreamingDictator worker thread (the latest committed text wins; an
// empty write is the clear callback) and the main loop drains it into the
// overlay, so every UI call stays on the main thread.
class PartialTranscriptBox {
public:
    void Set(std::string text) {
        std::lock_guard<std::mutex> lock(mutex_);
        text_ = std::move(text);
        pending_ = true;
    }

    bool Take(std::string& out) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!pending_) {
            return false;
        }
        pending_ = false;
        out = text_;
        return true;
    }

private:
    std::mutex mutex_;
    std::string text_;
    bool pending_ = false;
};

class EngineBridge final : public IEngineSink {
public:
    EngineBridge(AttentionBox& attention, PartialTranscriptBox& partial,
                 WindowsTray& tray, HistoryStore& history)
        : attention_(attention), partial_(partial), tray_(tray), history_(history) {}

    void OnStatus(const std::string& message) override {
        lwf::Log::Info("engine: " + message);
        if (message.find("select some text") != std::string::npos) {
            attention_.Set(message);
        }
        // A cancelled dictation needs no visual event; the badge simply
        // returns to Ready.
    }

    void OnError(ErrorCode code, const std::string& detail) override {
        lwf::Log::Error(std::string(ToString(code)) + ": " + detail);
        attention_.Set(UserMessage(code));
        tray_.NotifyError(code, detail);
    }

    void RecordHistory(const HistoryEntry& entry) { history_.Append(entry); }

    // P0-5 (audit H4): same hook as the Linux bridge - the engine reports
    // every completed dictation before injection; history is the no-silent-
    // loss safety net (FR-10). Appends are gated by the store itself.
    void OnDictationResult(const HistoryEntry& entry) override { history_.Append(entry); }

    // Completion is signaled only after InjectText succeeds. The UI loop
    // consumes this atomic signal instead of polling the transient EMITTING
    // state (which can begin and end between two 50 ms loop iterations).
    void OnDictationInjected() override { delivered_.store(true); }
    bool TakeDeliveredSignal() { return delivered_.exchange(false); }

    // Issue #52 (live partial transcript): the overlay's live line - the
    // committed streaming text, or empty to clear (cancel / session end).
    // Deliberately NOT logged: the partial is transcript payload and the
    // log surface stays transcript-free (transcript logging is the
    // opt-in-gated Log::Transcript path only).
    void OnPartialTranscript(const std::string& text) override { partial_.Set(text); }

private:
    AttentionBox& attention_;
    PartialTranscriptBox& partial_;
    WindowsTray& tray_;
    HistoryStore& history_;
    std::atomic<bool> delivered_{false};
};

class PassthroughLlm final : public ILlmProvider {
public:
    std::string Process(const std::string& text, const std::string&) override { return text; }
};

// #26 (mic recovery): placeholder capture for a failed MiniaudioCapture
// init at startup - keeps the ctor throw from killing the app through the
// fatal handler. Mirrors the Linux daemon's W08-2 degrade shape
// (NullAudioCapture there, UnavailableStt for missing models here): the
// tray, overlay and settings keep working. Start() is a no-op success, so
// BeginCapture never throws - there is no per-press E-10, and the engine's
// Reinitialize() seam (which only fires on a Start() throw) is never
// reached; each press arms, records nothing and discards as no speech,
// the same per-press shape as the light build. A degraded app stays
// degraded until restart: plugging a microphone in mid-run restores
// nothing, and restarting the app re-runs the capture init and restores
// dictation.
class NullAudioCapture final : public IAudioCapture {
public:
    void Start() override {}
    void Stop() override {}
};

}  // namespace

int main() {
    try {
        SingleInstance instance("LwfSingleInstanceMutex");
        if (!instance.IsFirstInstance()) {
            instance.SignalOpenSettings();
            std::cout << "Another instance is already running." << std::endl;
            return 0;
        }

        const std::string data_dir = GetDataDir();
        lwf::Log::Init(data_dir + "\\logs");
        lwf::Log::Info(std::string("Local WisperFlow ") + lwf::AppVersion() +
                       " starting, data dir " + data_dir);

        static std::atomic<int> g_fsm_diag{0};
        lwf::CrashHandler::Install(data_dir + "\\logs", &g_fsm_diag);

        const std::string config_path = data_dir + "\\config.json";
        if (!std::filesystem::exists(config_path)) {
            const std::string exe_side = GetExeDir() + "\\config.json";
            std::error_code import_ec;
            if (std::filesystem::exists(exe_side)) {
                std::filesystem::copy_file(exe_side, config_path,
                                           std::filesystem::copy_options::overwrite_existing,
                                           import_ec);
            }
        }
        ConfigManager config(config_path);
        ApplyTranscriptLogSettings(config);
        for (const std::string& clamped : config.Store().ClampedOnLastLoad()) {
            lwf::Log::Warning(std::string("config value clamped: ") + clamped);
        }
        config.Store().SetBool("first_run", config.Store().GetBool("first_run"));

        UiBus ui_bus;
        AttentionBox attention;
        // Issue #52: the overlay's live partial line, drained into the
        // overlay below.
        PartialTranscriptBox partial_transcript;
        Overlay overlay;
        WindowsTray tray(ui_bus, config.Store());

        std::vector<std::pair<ErrorCode, std::string>> startup_errors;
        if (config.Store().CorruptOnLastLoad()) {
            lwf::Log::Error("config was corrupt; defaults loaded");
            startup_errors.emplace_back(
                ErrorCode::ConfigCorrupt,
                "config.json was corrupt and has been moved aside; defaults loaded");
        }

        // #26 (mic recovery): a missing microphone at startup must degrade
        // like the sibling providers below (a whisper-model failure surfaces
        // a startup notice and the app keeps running) instead of throwing
        // into the fatal handler and exiting. The engine runs on the null
        // capture for the rest of the run - presses record nothing and
        // discard, and connecting a microphone mid-run changes nothing (a
        // restart re-runs the capture init and restores dictation); the
        // startup_errors notice is surfaced through the bridge below
        // exactly like the model ones.
        NullAudioCapture null_audio;
        std::unique_ptr<MiniaudioCapture> audio;
        try {
            audio = std::make_unique<MiniaudioCapture>(
                kSampleRate, 1, config.Store().GetString("mic_device"));
        } catch (const std::bad_alloc&) {
            throw;  // out-of-memory stays fatal like every other allocation
        } catch (const std::exception& e) {
            lwf::Log::Error(std::string("audio capture init failed (E-10): ") + e.what() +
                            " - dictation is offline until a microphone appears");
            startup_errors.emplace_back(
                ErrorCode::MicUnavailable,
                "no microphone detected; dictation is offline until a microphone is connected");
        }
        IAudioCapture& audio_ref =
            audio != nullptr ? static_cast<IAudioCapture&>(*audio)
                             : static_cast<IAudioCapture&>(null_audio);
        std::unique_ptr<LocalWhisperProvider> local_stt;
        try {
            local_stt = std::make_unique<LocalWhisperProvider>(
                ResolveModelPath(config.WhisperModelPath()));
            // R17-1: apply the configured whisper language (""/"auto" leaves
            // the provider on auto-detect, matching the schema default).
            local_stt->SetLanguage(config.Store().GetString("whisper_language"));
        } catch (const std::bad_alloc&) {
            lwf::Log::Error("whisper model load ran out of memory");
            startup_errors.emplace_back(
                ErrorCode::ModelLoadFailed,
                "not enough memory to load the speech model; pick a smaller model in Settings");
        } catch (const std::exception& e) {
            lwf::Log::Error(std::string("whisper model failed to load: ") + e.what());
            startup_errors.emplace_back(ErrorCode::ModelMissing,
                                        "speech model is missing; open Settings > Speech");
        }
        UnavailableStt unavailable_stt;
        IInferenceProvider& local_stack =
            local_stt ? static_cast<IInferenceProvider&>(*local_stt)
                      : static_cast<IInferenceProvider&>(unavailable_stt);
        WindowsTextInjector injector;

        AppContextResolver app_context;
        if (!app_context.Load(data_dir + "\\app_profiles.json")) {
            app_context.UseBuiltInProfiles();
        }
        injector.SetPasteChordProvider([&app_context] {
            IActiveWindow* active = CreateActiveWindow();
            const ActiveWindowInfo info = active->Get();
            return app_context.Resolve(info.process_name, info.window_title).paste_chord;
        });
        injector.SetInjectDelayMs(config.Store().GetInt("inject_delay_ms"));

        PassthroughLlm passthrough_llm;
        std::optional<LocalLlamaProvider> llama_provider;
        ILlmProvider* llm = &passthrough_llm;
        bool cleanup_llm_available = false;
        const std::string llm_model_path = ResolveModelPath(config.LlmModelPath());
        if (!llm_model_path.empty()) {
            try {
                llama_provider.emplace(llm_model_path);
                llm = &*llama_provider;
                cleanup_llm_available = true;
                lwf::Log::Info("llm model loaded: " + llm_model_path);
            } catch (const std::bad_alloc&) {
                lwf::Log::Error("llm model load ran out of memory");
                startup_errors.emplace_back(
                    ErrorCode::ModelLoadFailed,
                    "not enough memory to load the language model; pick a smaller model in Settings");
            } catch (const std::exception& e) {
                lwf::Log::Warning(std::string("llm disabled: ") + e.what());
                startup_errors.emplace_back(ErrorCode::ModelMissing,
                                            "language model is missing; cleanup is disabled");
            }
        }

        PersonalDictionary dictionary;
        dictionary.Load(data_dir + "\\dictionary.json");
        // Issue #24: the personal dictionary must reach local whisper, not
        // only the post-processing Enforce pass. The cloud providers below
        // get dictionary.Words() as keyterms; the local provider gets the
        // same words as the bounded initial-prompt prefix (merged with the
        // streaming rolling context inside LocalWhisperProvider).
        if (local_stt) {
            local_stt->SetPromptPrefix(DictionaryPromptPrefix(dictionary));
        }
        SnippetStore snippets;
        if (!snippets.Load(data_dir + "\\snippets.json")) {
            snippets.SetEntries({});
        }
        snippets.SetMode(config.Store().GetString("snippet_mode"));
        SpokenCommandProcessor spoken;
        spoken.SetAggressive(config.Store().GetBool("spoken_commands_aggressive"));

        DictationCleanup cleanup(llm);
        if (!cleanup_llm_available) {
            cleanup.SetEnabled(false);
        } else {
            cleanup.SetEnabled(config.Store().GetBool("cleanup_enabled"));
        }
        cleanup.SetMinWords(config.Store().GetInt("cleanup_min_words"));
        cleanup.SetTimeoutMs(config.Store().GetInt("cleanup_timeout_ms"));
        std::mutex win_prompt_mu;
        std::string win_active_cleanup_prompt =
            lwf::prompts::ActivePromptText(lwf::prompts::LoadPrompts(data_dir));
        cleanup.SetContextSource([&win_prompt_mu, &win_active_cleanup_prompt] {
            CleanupContext ctx;
            std::lock_guard<std::mutex> lock(win_prompt_mu);
            ctx.prompt_addendum = win_active_cleanup_prompt;
            return ctx;
        });
        TextPipeline pipeline(cleanup);
        pipeline.SetSpokenCommands(&spoken);
        pipeline.SetDictionary(&dictionary);
        pipeline.SetSnippets(&snippets);

        const std::string stt_provider_name = config.SttProvider();
        const bool stt_consent = config.SttConsentAccepted();
        // Issue #40: cloud requests carry the personal dictionary's words as
        // vendor term hints alongside the audio; stt_cloud_dictionary_off
        // (additive, default false = pre-#40 behavior) empties that payload
        // so only audio leaves the machine. Read once here because the
        // provider instances below pin their term lists at construction -
        // toggling the opt-out applies at the next launch, the same restart
        // semantics as switching cloud vendor.
        const std::vector<std::string> cloud_keyterms =
            CloudDictionaryKeyterms(dictionary.Words(),
                                    config.Store().GetBool(kSttCloudDictionaryOffKey));
        std::unique_ptr<ISttProvider> cloud_provider;
        WindowsHttpClient http_client;
        // Issue #38: one retry/deadline wrapper around the client, alive for
        // the whole run (the providers hold the reference for their
        // lifetime, so one wrapper - and one HTTP session inside the
        // client - serves every clip of every utterance; the providers call
        // BeginUtterance() at their clip-loop start to re-arm the deadline).
        // The total budget derives from the settings the per-request budget
        // already comes from: every clip may spend its full stt_timeout_ms,
        // so the utterance deadline is stt_timeout_ms * (stt_max_clips + 1)
        // - the pre-#38 worst case plus one request's worth of slack for the
        // single retry - while the per-phase drift and retry overhead that
        // used to compound unbounded past it is now hard-capped. The backoff
        // is a fixed 250 ms (no jitter; the 429 Retry-After header is not
        // parsed - see docs/STT_CLOUD.md).
        const int retry_total_ms = config.SttTimeoutMs() * (config.SttMaxClips() + 1);
        RetryingTransport stt_transport(http_client,
                                         std::chrono::milliseconds(retry_total_ms),
                                         std::chrono::milliseconds(250));
        const std::string win_secrets_path = lwf::secrets::SecretsPath(data_dir);
        if (IsKnownCloudProvider(stt_provider_name)) {
            const char* key_env = ApiKeyEnvFor(stt_provider_name);
            const std::string api_key =
                key_env != nullptr ? lwf::secrets::ResolveSecret(key_env, win_secrets_path)
                                   : std::string();
            SttConsentInputs consent_inputs;
            consent_inputs.provider = stt_provider_name;
            consent_inputs.consent_accepted = stt_consent;
            consent_inputs.api_key_present = !api_key.empty();
            const SttConsentVerdict verdict = EvaluateCloudConsent(consent_inputs);
            if (verdict.decision != SttConsentDecision::CloudAllowed) {
                lwf::Log::Warning("stt_provider=" + stt_provider_name + " ignored: " +
                                  verdict.reason);
            } else if (stt_provider_name == "gnani") {
                GnaniProviderSettings gnani_settings;
                gnani_settings.api_key_id = api_key;
                gnani_settings.language = config.SttLanguage();
                gnani_settings.timeout_ms = config.SttTimeoutMs();
                gnani_settings.max_clips = static_cast<std::size_t>(config.SttMaxClips());
                gnani_settings.keyterms = cloud_keyterms;
                cloud_provider = std::make_unique<GnaniProvider>(stt_transport, gnani_settings);
                lwf::Log::Info("cloud provider gnani enabled (language " + config.SttLanguage() +
                               ")");
            } else if (stt_provider_name == "elevenlabs") {
                ElevenLabsProviderSettings elevenlabs_settings;
                elevenlabs_settings.api_key = api_key;
                elevenlabs_settings.language_code =
                    sttlang::ElevenLabsLanguageCode(config.SttLanguage());
                elevenlabs_settings.timeout_ms = config.SttTimeoutMs();
                elevenlabs_settings.max_clips = static_cast<std::size_t>(config.SttMaxClips());
                elevenlabs_settings.keyterms = cloud_keyterms;
                cloud_provider =
                    std::make_unique<ElevenLabsProvider>(stt_transport, elevenlabs_settings);
                lwf::Log::Info("cloud provider elevenlabs enabled");
            } else if (stt_provider_name == "muse") {
                MuseProviderSettings muse_settings;
                muse_settings.api_key = api_key;
                muse_settings.language_bias = sttlang::MuseLanguageBias(config.SttLanguage());
                muse_settings.keywords = cloud_keyterms;
                muse_settings.timeout_ms = config.SttTimeoutMs();
                muse_settings.max_clips = static_cast<std::size_t>(config.SttMaxClips());
                cloud_provider = std::make_unique<MuseProvider>(stt_transport, muse_settings);
                lwf::Log::Info("cloud provider muse enabled");
            }
        } else if (stt_provider_name != "local") {
            lwf::Log::Warning("unknown stt_provider '" + stt_provider_name + "'; using local");
        }
        SttRoutingConfig stt_routing;
        // Issue #20: provider and consent are live sources reading the same
        // SettingsStore the settings UI writes (Get* are mutex-guarded, so
        // the engine thread may read them while the UI thread mutates), so
        // revoking consent or switching to local applies at the next
        // utterance instead of the next launch. The cloud instance itself
        // is built once above, so cloud_provider_name pins the gate to the
        // vendor that object implements: a mid-run switch to a different
        // cloud provider routes local until restart.
        stt_routing.provider_source = [&config] { return config.SttProvider(); };
        stt_routing.consent_source = [&config] { return config.SttConsentAccepted(); };
        stt_routing.api_key_source = [stt_provider_name, win_secrets_path] {
            const char* env_name = ApiKeyEnvFor(stt_provider_name);
            return env_name != nullptr
                       ? lwf::secrets::ResolveSecret(env_name, win_secrets_path)
                       : std::string();
        };
        if (cloud_provider != nullptr) {
            stt_routing.cloud_provider_name = stt_provider_name;
        }
        auto local_chain = std::make_unique<LocalProviderStack>(local_stack, passthrough_llm);
        SttRouter stt_router(std::move(local_chain), std::move(cloud_provider), stt_routing);

        HistoryStore history(data_dir + "\\history.jsonl",
                             config.Store().GetBool("history_enabled"),
                             config.Store().GetBool("keep_raw_in_history"),
                             config.Store().GetInt("history_max_entries"),
                             config.Store().GetInt("history_max_age_days"));

        EngineBridge bridge(attention, partial_transcript, tray, history);
        // Issue #54: the router's routing decisions become engine status
        // lines ("engine: cloud (gnani)" / "engine: local (fell back: ...)"),
        // so the fallback is visible on a live surface instead of only in
        // lwf.log. The sink runs on the engine worker thread; EngineBridge's
        // OnStatus is Log-only (mutex-guarded), which is cross-thread-safe.
        stt_router.SetStatusSink([&bridge](const SttEngineStatus& status) {
            bridge.OnStatus(FormatEngineStatus(status));
        });
        for (const auto& notice : startup_errors) {
            bridge.OnError(notice.first, notice.second);
        }
        const std::string unseen_crash = lwf::CrashReporter::FindUnseenCrash(data_dir + "\\logs");
        if (!unseen_crash.empty()) {
            bridge.OnError(ErrorCode::Unknown, "The app closed unexpectedly last time - see logs");
            lwf::CrashReporter::MarkSeen(unseen_crash);
        }

        ToneGenerator::TonePlayer tone_player;
        WindowsSelectionCapture selection_capture;
        CommandModeController command_controller(selection_capture, llm, injector);
        EngineSettings settings;
        settings.min_hold_ms = config.Store().GetInt("min_hold_ms");
        settings.max_recording_ms = config.Store().GetInt("max_recording_ms");
        settings.hands_free_silence_ms = config.Store().GetInt("hands_free_silence_ms");
        settings.quiet_speech_boost = config.Store().GetBool("quiet_speech_boost");
        // Post-fix FB contract keys (2026-12-21): the schema rows
        // (command_timeout_ms 8000/500..60000, dictionary_fuzzy on,
        // debug_log_transcripts off) existed while no consumer read them.
        settings.command_timeout_ms = config.Store().GetInt("command_timeout_ms");
        settings.dictionary_fuzzy = config.Store().GetBool("dictionary_fuzzy");
        settings.debug_log_transcripts = config.Store().GetBool("debug_log_transcripts");
        settings.sound_enabled = config.Store().GetBool("sound_enabled");
        settings.sound_volume = config.Store().GetDouble("sound_volume");
        settings.streaming_stt = config.Store().GetBool("streaming_stt");
        settings.streaming_min_segment_ms = config.Store().GetInt("streaming_min_segment_ms");
        settings.streaming_pause_ms = config.Store().GetInt("streaming_pause_ms");
        // Issue #19: the pause switch rides the EngineSettings snapshot so
        // the engine (not this loop) is the gate authority for hotkey events.
        settings.dictation_enabled = config.Store().GetBool("dictation_enabled");
        // Issue #25: mic tail kept after a push-to-talk release so the
        // utterance's last syllable is not clipped (0 = the old immediate
        // stop).
        settings.release_hangover_ms = config.Store().GetInt("release_hangover_ms");
        // Issue #47: opt-in pre-roll buffer - the engine keeps the mic open
        // between dictations and prepends the last preroll_ms of pre-press
        // audio to the next session so the first word is never lost. Off by
        // default; preroll_ms clamps to 0..1000 (ClampPrerollMs mirrors the
        // schema row).
        settings.preroll_enabled = config.Store().GetBool("preroll_enabled");
        settings.preroll_ms = config.Store().GetInt("preroll_ms");
        // Issue #51: opt-in trim of leading/trailing silence from the
        // STT-bound audio at the recorded VAD speech span (with the pad
        // below kept around it). Off by default.
        settings.silence_trim_enabled = config.Store().GetBool("silence_trim_enabled");
        settings.silence_trim_pad_ms = config.Store().GetInt("silence_trim_pad_ms");
        // Issue #50: optional local DSP stage (noise suppression + AGC) on
        // the capture stream, before VAD and STT. Off by default; the
        // engine applies the flags per session (BeginCapture snapshot).
        settings.noise_suppression_enabled =
            config.Store().GetBool("noise_suppression_enabled");
        settings.noise_suppression_strength =
            config.Store().GetInt("noise_suppression_strength");
        settings.agc_enabled = config.Store().GetBool("agc_enabled");
        // The Linux-port restructure (9fd9e5b) dropped the FSM instance
        // from the Windows branch when the GUI tree stopped compiling; the
        // engine, MainWindow and the state poll below all need it.
        DictationFSM fsm;
        fsm.SetTransitionListener([](State, Trigger, State current) {
            g_fsm_diag.store(static_cast<int>(current), std::memory_order_relaxed);
        });
        RealClock clock;
#ifdef LWF_HAVE_VAD
        std::unique_ptr<SileroVadProvider> vad_provider;
        try {
            vad_provider = std::make_unique<SileroVadProvider>(
                data_dir + "\\models\\silero_vad.onnx",
                static_cast<float>(config.VadThreshold()));
        } catch (const std::exception& e) {
            lwf::Log::Error(std::string("vad model failed to load; running without silence gating: ") +
                            e.what());
            bridge.OnError(ErrorCode::ModelMissing,
                           "voice activity model is missing; running without silence gating");
        }
        DictationEngine engine(audio_ref, vad_provider.get(), stt_router, pipeline, injector, fsm,
                               clock, bridge, settings);
#else
        // The Linux light-build shape (the guard the Linux-port commit put
        // on both branches at 9fd9e5b; the Windows copy was lost in later
        // drift): no ONNX Runtime in this build - the engine runs without
        // silence gating instead of failing to link.
        DictationEngine engine(audio_ref, /*vad=*/nullptr, stt_router, pipeline, injector, fsm,
                               clock, bridge, settings);
#endif
        engine.SetToneFeedback(&tone_player);
        engine.SetCommandController(&command_controller);

        std::vector<Binding> hotkey_bindings = LoadBindings(config.Store());
        HotkeyTracker::Options hotkey_options;
        hotkey_options.avoid_altgr_conflict = config.Store().GetBool("avoid_altgr_conflict");
        hotkey_options.double_tap_window_ms = config.Store().GetInt("double_tap_window_ms");
        hotkey_options.stuck_key_guard_ms = HotkeyTracker::StuckKeyGuardMsForRecording(
            config.Store().GetInt("max_recording_ms"));
        WindowsHotkeyListener hotkey(hotkey_bindings, hotkey_options);
        hotkey.Start();

        tray.Start();

        MainWindow full(fsm, audio_ref, config.Store(), ui_bus);

        // KINK-10 wiring (2026-12-28): the six ported studio pages, injected
        // with the same stores the engine path above owns (the pre-2026-12-21
        // Set*Page injection shape). Everything here outlives `full` (the
        // pages' stores are constructed above it, so ~MainWindow runs before
        // any of them die).
        //
        // DictionaryStore is the editable front of the same dictionary.json
        // the startup PersonalDictionary read; the page's on_engine_refresh
        // seam routes through the ApplySettings command - the sanctioned
        // #24 path (fresh prompt_dictionary load + prompt-prefix push; the
        // engine worker's shared `dictionary` Enforce object is never
        // mutated mid-run).
        DictionaryStore dictionary_store(data_dir + "\\dictionary.json");
        // StatsStore: same construction as the daemon's (default-enabled;
        // the old keep_usage_stats key is gone). The Windows engine bridge
        // does not record stats at HEAD, so the page honestly shows what
        // stats.json holds (empty until a recorder lands).
        StatsStore usage_stats(data_dir + "\\stats.json");
        TransformStore transforms;
        transforms.Load(data_dir + "\\transforms.json");
        // TransformManager executes page runs through the same ILlmProvider
        // the cleanup stack selected (the passthrough when no LLM model is
        // configured - a run then returns the text unchanged, which the
        // page's diff view shows honestly).
        TransformManager transform_manager(*llm, data_dir + "\\transforms.json");
        full.SetDictionaryPage(std::make_unique<lwf::ui::pages::DictionaryPage>(
            dictionary_store, [&ui_bus] { ui_bus.PostCommand(UiCommandType::ApplySettings); }));
        full.SetHistoryPage(std::make_unique<lwf::ui::pages::HistoryPage>(
            history, config.Store(), data_dir + "\\history.jsonl",
            [](const std::string& path) {
                ShellExecuteA(nullptr, "open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            },
            [&full] { full.OpenPrivacyPage(); }));
        full.SetInsightsPage(std::make_unique<lwf::ui::insights::InsightsPage>(usage_stats));
        full.SetProfilesPage(
            std::make_unique<lwf::ui::pages::ProfilesPage>(app_context, data_dir));
        full.SetSnippetsPage(std::make_unique<lwf::ui::pages::SnippetsPage>(
            snippets, data_dir + "\\snippets.json",
            [](const std::string& path) {
                ShellExecuteA(nullptr, "open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }));
        full.SetTransformsPage(std::make_unique<lwf::ui::TransformsPage>(transforms, transform_manager));
        full.SetSecretsPath(win_secrets_path);
        full.SetLanguageFetchFn([win_secrets_path](const std::string& provider) {
            const std::string norm = lwf::stt::NormalizeProviderName(provider);
            if (norm == "local") {
                return lwf::stt::FetchProviderLanguages(norm, "", nullptr);
            }
            const std::string env_name = lwf::stt::ApiKeyEnvForProvider(norm);
            const std::string api_key =
                env_name.empty() ? std::string()
                                 : lwf::secrets::ResolveSecret(env_name, win_secrets_path);
            if (api_key.empty()) {
                return lwf::stt::FetchProviderLanguages(norm, "", nullptr);
            }
            WindowsHttpClient lang_http;
            return lwf::stt::FetchProviderLanguages(norm, api_key, &lang_http, 5000);
        });
        lwf::ModelSleepController win_sleep_ctrl;
        std::thread win_wake_thread;
        struct ThreadJoinGuard {
            std::thread& t;
            ~ThreadJoinGuard() {
                if (t.joinable()) {
                    t.join();
                }
            }
        } win_wake_guard{win_wake_thread};
        auto win_enter_sleep = [&]() {
            if (!win_sleep_ctrl.EnterSleep()) {
                return;
            }
            engine.PostEvent(EngineEventType::Cancel);
            if (local_stt) {
                local_stt->Unload();
            }
            if (llama_provider.has_value()) {
                llama_provider->Unload();
            }
            lwf::Log::Info("windows: entered sleep mode (models unloaded)");
            tray.NotifyInfo("Local WisperFlow",
                            "Models unloaded — press your hotkey anytime to wake");
        };
        auto win_wake_if_sleeping = [&]() -> bool {
            const auto res = win_sleep_ctrl.TriggerWakeOnHotkey();
            if (res == lwf::WakeTriggerResult::NotSleeping) {
                return false;
            }
            const auto now = std::chrono::steady_clock::now();
            if (res == lwf::WakeTriggerResult::AlreadyWaking) {
                if (win_sleep_ctrl.ShouldEmitRepeatWakeNotice(now)) {
                    tray.NotifyInfo("Local WisperFlow", lwf::kWakeNotificationMessage);
                }
                return true;
            }
            win_sleep_ctrl.RecordWakeNotice(now);
            tray.NotifyInfo("Local WisperFlow", lwf::kWakeNotificationMessage);
            if (win_wake_thread.joinable()) {
                win_wake_thread.join();
            }
            win_wake_thread = std::thread([&]() {
                bool ok = true;
                if (local_stt) {
                    ok = local_stt->Reload() && ok;
                }
                if (llama_provider.has_value()) {
                    ok = llama_provider->Reload() && ok;
                }
                win_sleep_ctrl.CompleteWake(ok);
                if (ok) {
                    tray.NotifyInfo("Local WisperFlow", "Models awake — ready for dictation");
                } else {
                    tray.NotifyError(ErrorCode::ModelLoadFailed,
                                     "failed to reload models from sleep");
                }
            });
            return true;
        };
        full.SetSleepCallbacks(
            win_enter_sleep,
            [&win_sleep_ctrl]() { return static_cast<int>(win_sleep_ctrl.State()); });
        full.SetDataDir(data_dir);
        tray.SetSleepStateProvider(
            [&win_sleep_ctrl]() { return static_cast<int>(win_sleep_ctrl.State()); });

        if (!full.Init()) {
            lwf::Log::Error("full window init failed");
            tray.Stop();
            hotkey.Stop();
            return 1;
        }

        lwf::Log::Info("ready: hold the hotkey and speak");
        // Restore the mini badge position the user last dragged it to
        // (negative sentinel = never moved: default anchor above the tray).
        overlay.SetSavedPosition(config.Store().GetInt("mini_x"),
                                 config.Store().GetInt("mini_y"));
        overlay.SetPositionPersistHandler([&config](int x, int y) {
            config.Store().SetInt("mini_x", x);
            config.Store().SetInt("mini_y", y);
            config.Save();
        });
        if (overlay.Init()) {
            overlay.SetReduceMotion(config.Store().GetBool("reduce_motion"));
            overlay.SetPalette(lwf::ui::ResolvePalette(
                config.Store().GetString("theme"), lwf::ui::IsSystemLightTheme()));
            overlay.SetActivateHandler([&ui_bus] {
                ui_bus.PostCommand(UiCommandType::SetEnabled, "1");
            });
        } else {
            lwf::Log::Error("mini badge init failed; continuing without it");
        }
        if (full.FirstRunNeeded()) {
            full.SetVisible(true);
        }

        std::atomic<bool> quit{false};
        auto done_flash_until = std::chrono::steady_clock::time_point{};
        const auto done_flash_duration = std::chrono::milliseconds(600);
        while (!quit.load()) {
            glfwPollEvents();

            UiCommand command;
            while (ui_bus.PollCommand(command)) {
                switch (command.type) {
                    case UiCommandType::OpenSettings:
                        full.SetVisible(true);
                        break;
                    case UiCommandType::OpenHistory:
                        // KINK-10 wiring: the tray's History item now lands on
                        // the wired History page (the logs-folder stand-in
                        // predates it; the folder stays reachable via the
                        // explicit OpenLogsFolder item below).
                        full.OpenHistoryPage();
                        break;
                    case UiCommandType::OpenLogsFolder:
                        ShellExecuteA(nullptr, "open", (data_dir + "\\logs").c_str(), nullptr,
                                      nullptr, SW_SHOWNORMAL);
                        break;
                    case UiCommandType::SetEnabled:
                        config.Store().SetBool("dictation_enabled", command.payload == "1");
                        config.Save();
                        // Issue #19: push the pause switch into the engine -
                        // the tray menu, the GUI toggle row and the badge all
                        // funnel through this command, and the engine's own
                        // gate (plus its pause-cancel) needs the live value or
                        // a Paused badge would still record.
                        engine.SetDictationEnabled(command.payload == "1");
                        break;
                    case UiCommandType::Sleep:
                        win_enter_sleep();
                        break;
                    case UiCommandType::Wake:
                        win_wake_if_sleeping();
                        break;
                    case UiCommandType::StartLearnHotkey:
                        hotkey.BeginLearnMode();
                        break;
                    case UiCommandType::ApplySettings: {
                        config.Save();
                        hotkey.UpdateBindings(LoadBindings(config.Store()));
                        // CR-005: the engine copied `settings` at construction,
                        // so mutating that local never reached the live engine.
                        // Rebuild the complete set - every field the startup
                        // builder reads - and push it in with SetSettings.
                        EngineSettings new_settings;
                        new_settings.min_hold_ms = config.Store().GetInt("min_hold_ms");
                        new_settings.max_recording_ms =
                            config.Store().GetInt("max_recording_ms");
                        new_settings.hands_free_silence_ms =
                            config.Store().GetInt("hands_free_silence_ms");
                        new_settings.quiet_speech_boost =
                            config.Store().GetBool("quiet_speech_boost");
                        // Post-fix FB contract keys - keep the ApplySettings
                        // rebuild in lockstep with the startup builder above.
                        new_settings.command_timeout_ms =
                            config.Store().GetInt("command_timeout_ms");
                        new_settings.dictionary_fuzzy =
                            config.Store().GetBool("dictionary_fuzzy");
                        new_settings.debug_log_transcripts =
                            config.Store().GetBool("debug_log_transcripts");
                        new_settings.sound_enabled = config.Store().GetBool("sound_enabled");
                        new_settings.sound_volume = config.Store().GetDouble("sound_volume");
                        new_settings.streaming_stt = config.Store().GetBool("streaming_stt");
                        new_settings.streaming_min_segment_ms =
                            config.Store().GetInt("streaming_min_segment_ms");
                        new_settings.streaming_pause_ms =
                            config.Store().GetInt("streaming_pause_ms");
                        // Issue #19: keep the live pause switch in the rebuilt
                        // snapshot too (SetSettings applies the same gate and
                        // pause-cancel semantics as SetDictationEnabled).
                        new_settings.dictation_enabled =
                            config.Store().GetBool("dictation_enabled");
                        // Issue #25: keep the ApplySettings rebuild in
                        // lockstep with the startup builder above.
                        new_settings.release_hangover_ms =
                            config.Store().GetInt("release_hangover_ms");
                        // Issue #47: keep the pre-roll keys in the same
                        // rebuild (SetSettings swaps the ring and the rolling
                        // capture follows on the worker's next Tick).
                        new_settings.preroll_enabled =
                            config.Store().GetBool("preroll_enabled");
                        new_settings.preroll_ms = config.Store().GetInt("preroll_ms");
                        // Issue #51: same lockstep for the silence trim pair.
                        new_settings.silence_trim_enabled =
                            config.Store().GetBool("silence_trim_enabled");
                        new_settings.silence_trim_pad_ms =
                            config.Store().GetInt("silence_trim_pad_ms");
                        // Issue #50: keep the DSP stage's keys in the same
                        // SetSettings rebuild (the engine re-applies them at
                        // the next session's BeginCapture).
                        new_settings.noise_suppression_enabled =
                            config.Store().GetBool("noise_suppression_enabled");
                        new_settings.noise_suppression_strength =
                            config.Store().GetInt("noise_suppression_strength");
                        new_settings.agc_enabled = config.Store().GetBool("agc_enabled");
                        engine.SetSettings(new_settings);
                        // Issue #141: history_enabled is a privacy switch, so
                        // the ApplySettings path pushes it into the store the
                        // same way the Linux SIGHUP reload does. Today that
                        // re-applies the startup value: no Windows control
                        // writes history_enabled yet (MainWindow never calls
                        // Store().Set* for it) and this platform never reloads
                        // the config from disk. The call keeps the path
                        // correct for when a control is added. It is safe from
                        // the UI thread: HistoryStore::Append checks enabled_
                        // under the same mutex SetEnabled takes, and the
                        // engine worker appends from its own thread.
                        history.SetEnabled(config.Store().GetBool("history_enabled"));
                        // Issue #49: the GUI's VAD sensitivity slider writes
                        // vad_threshold; push it into the running engine the
                        // same live way the Linux daemon's SIGHUP reload does,
                        // so the next scored window uses the new bar.
                        engine.SetVadThreshold(static_cast<float>(config.VadThreshold()));
                        spoken.SetAggressive(
                            config.Store().GetBool("spoken_commands_aggressive"));
                        snippets.SetMode(config.Store().GetString("snippet_mode"));
                        overlay.SetReduceMotion(config.Store().GetBool("reduce_motion"));
                        overlay.SetPalette(lwf::ui::ResolvePalette(
                            config.Store().GetString("theme"), lwf::ui::IsSystemLightTheme()));
                        {
                            const std::string refreshed_prompt =
                                lwf::prompts::ActivePromptText(lwf::prompts::LoadPrompts(data_dir));
                            std::lock_guard<std::mutex> lock(win_prompt_mu);
                            win_active_cleanup_prompt = refreshed_prompt;
                        }
                        // Issue #24: ApplySettings is the Windows
                        // settings-apply hook - re-read the dictionary file
                        // (it is only ever written by an outside editor while
                        // the app runs; the in-app dictionary page is not
                        // wired at HEAD) and refresh the local whisper prompt
                        // prefix. The fresh local object is deliberate: the
                        // engine worker Enforces from the shared `dictionary`
                        // concurrently and PersonalDictionary is not
                        // thread-safe, so the reload must not mutate it; only
                        // the provider sees the refresh, and its
                        // SetPromptPrefix is mutex-guarded.
                        PersonalDictionary prompt_dictionary;
                        prompt_dictionary.Load(data_dir + "\\dictionary.json");
                        if (local_stt) {
                            local_stt->SetPromptPrefix(
                                DictionaryPromptPrefix(prompt_dictionary));
                        }
                        break;
                    }
                    case UiCommandType::ToggleAutostart:
                        Autostart::SetEnabled(!Autostart::IsEnabled());
                        break;
                    case UiCommandType::Quit:
                        quit.store(true);
                        break;
                }
            }

            std::string learned;
            if (hotkey.TryTakeLearnedBinding(learned)) {
                config.Store().SetString("hotkey_ptt", learned);
                config.Save();
                hotkey.UpdateBindings(LoadBindings(config.Store()));
                full.SetDetectedHotkey(learned);
            }

            EngineEvent event;
            while (hotkey.PollEvent(event)) {
                if (win_sleep_ctrl.IsSleepingOrWaking()) {
                    if (lwf::IsSessionStartingEvent(event.type)) {
                        win_wake_if_sleeping();
                    }
                    continue;
                }
                // Issue #19: every hotkey event goes to the engine ungated -
                // the engine's own dictation_enabled gate drops the
                // session-starting events while paused and always lets the
                // release/cancel through.
                engine.PostEvent(event.type);
            }

            const State state = fsm.GetCurrentState();
            // Issue #105 (2026-12-28): ARMED joins the armed set - a
            // hands-free session that has not yet heard speech must be
            // cancellable with Escape too (the FSM has always had the
            // ARMED + CANCEL -> IDLE transition; only this gate hid it).
            hotkey.SetCancelArmed(state == State::ARMED || state == State::CAPTURING ||
                                  state == State::TRANSCRIBING);

            StatusSnapshotValue status;
            status.state = static_cast<int>(state);
            status.audio_level = audio_ref.AudioLevel();
            status.mode = engine.LastText().empty() ? 0 : 1;
            status.enabled = config.Store().GetBool("dictation_enabled");
            // Issue #54: the last engine used rides the UiBus snapshot (the
            // tray/GUI query surface). Empty until the first routing
            // decision; a cancelled dictation never sets it.
            {
                const std::string engine_line = FormatEngineStatus(stt_router.LastEngine());
                status.engine_valid = !engine_line.empty();
                if (status.engine_valid) {
                    std::snprintf(status.engine_line, sizeof(status.engine_line), "%s",
                                  engine_line.c_str());
                }
            }
            ui_bus.PublishStatus(status);
            const int win_sleep_state = static_cast<int>(win_sleep_ctrl.State());
            tray.SetTooltipStatus(lwf::wintray::TooltipForStatus(
                lwf::wintray::MapStateToTrayStatus(state, status.enabled, win_sleep_state)));
            overlay.PushLevel(audio_ref.AudioLevel());

            // Mini badge state, derived here so the engine thread never
            // touches the UI. Attention beats the done flash, which beats
            // Sleeping/Waking (when idle) and the live FSM state; the badge
            // itself handles the dwell times.
            std::string attention_message;
            if (attention.Take(attention_message)) {
                overlay.SetState(OverlayModel::PillState::Attention, attention_message);
            } else if (bridge.TakeDeliveredSignal()) {
                done_flash_until = std::chrono::steady_clock::now() + done_flash_duration;
                overlay.SetState(OverlayModel::PillState::Done, {});
            } else if (state != State::IDLE ||
                       std::chrono::steady_clock::now() >= done_flash_until) {
                OverlayModel::PillState mini_state;
                if (state == State::IDLE && win_sleep_state == 2) {
                    mini_state = OverlayModel::PillState::Waking;
                } else if (state == State::IDLE && win_sleep_state == 1) {
                    mini_state = OverlayModel::PillState::Sleeping;
                } else {
                    switch (state) {
                        case State::CAPTURING:
                            mini_state = OverlayModel::PillState::Listening;
                            break;
                        case State::TRANSCRIBING:
                        case State::POSTPROCESSING:
                        case State::EMITTING:
                            mini_state = OverlayModel::PillState::Thinking;
                            break;
                        default:
                            mini_state = config.Store().GetBool("dictation_enabled")
                                             ? OverlayModel::PillState::Ready
                                             : OverlayModel::PillState::Paused;
                            break;
                    }
                }
                overlay.SetState(mini_state, {});
            }

            // Issue #52 (live partial transcript): drain the latest committed
            // streaming text (or its clear) into the badge's partial line,
            // main-thread only like the state calls above.
            std::string partial_text;
            if (partial_transcript.Take(partial_text)) {
                overlay.SetPartialTranscript(partial_text);
            }

            full.SetLastTranscript(engine.LastText());
            full.RunOnce(1.0f / 60.0f);
            full.TakeCloseRequest();  // close hides; the tray owns Quit
            overlay.RenderFrame(1.0f / 60.0f);
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
        }

        if (win_wake_thread.joinable()) {
            win_wake_thread.join();
        }
        engine.Stop();
        hotkey.Stop();
        tray.Stop();
        tone_player.Shutdown();
        overlay.Shutdown();
        full.Shutdown();
        glfwTerminate();
        lwf::Log::Info("shutdown complete");
        return 0;
    } catch (const std::exception& e) {
        lwf::Log::Error(std::string("fatal: ") + e.what());
        std::cerr << "Fatal: " << e.what() << std::endl;
        return 1;
    }
}

#else

// Linux entry (plan 2026-11-21): a background daemon plus an interactive
// TUI control plane. --daemon wires the composition root (hotkey -> engine
// -> STT -> injector) and runs until SIGINT/SIGTERM; the default mode opens
// the ncurses settings UI; --smoke keeps the old banner contract.

#include "core/ConfigManager.h"
#ifdef LWF_BUILD_FULL
#include "audio/MiniaudioCapture.h"
#include "audio/TonePlayer.h"
#endif
#include "core/CommandModeController.h"
#include "core/AppContextResolver.h"
#include "core/AppVersion.h"
#include "core/CloudKeyterms.h"
#include "core/ConsentGate.h"
#include "core/CrashReporter.h"
#include "core/DictationCleanup.h"
#include "core/DictationEngine.h"
#include "core/DictationFSM.h"
#include "core/EngineTypes.h"
#include "core/HistoryStore.h"
#include "core/HotkeyBinding.h"
#include "core/HotkeyTracker.h"
#include "core/IClock.h"
#include "core/IEngineSink.h"
#include "core/IHotkeyListener.h"
#include "core/IInferenceProvider.h"
#include "core/InjectionException.h"
#include "core/ITextInjector.h"
#include "core/Log.h"
#include "core/PersonalDictionary.h"
#include "core/SettingsStore.h"
#include "core/SnippetStore.h"
#include "core/SpokenCommandProcessor.h"
#include "core/SttRouter.h"
#include "core/TextPipeline.h"
#include "core/UnavailableProviders.h"
#include "stt/DictionaryPrompt.h"
#include "stt/LocalProviderStack.h"
#include "stt/cloud/ElevenLabsProvider.h"
#include "stt/cloud/GnaniProvider.h"
#include "stt/cloud/LanguageMap.h"
#include "stt/cloud/MuseProvider.h"
#ifdef LWF_HAVE_CURL
#include "stt/cloud/CurlHttpClient.h"
#endif
#ifdef LWF_BUILD_FULL
#include "llm/LocalLlamaProvider.h"
#include "stt/LocalWhisperProvider.h"
#endif
#ifdef LWF_HAVE_VAD
#include "vad/SileroVadProvider.h"
#endif
#include "os/CrashHandler.h"
#include "os/ActiveWindow.h"
#include "os/LinuxAppProfiles.h"
#include "os/DataDir.h"
#include "os/LinuxDaemonUpgrade.h"
#include "os/LinuxRestart.h"
#include "os/LinuxHotkeyEvdev.h"
#include "os/LinuxCleanupPrompts.h"
#include "os/LinuxSecrets.h"
#include "os/ModelSleepState.h"
#include "stt/cloud/LinuxCloudFactory.h"
#include "os/LinuxNotifier.h"
#include "os/LinuxSelectionCapture.h"
#include "os/LinuxPlatform.h"
#ifdef LWF_HAVE_X11
// Issue #81: the concrete X11 listener for learn mode (BeginLearnMode /
// TryTakeLearnedBinding sit beside IHotkeyListener, not on it). The header
// is Xlib-free; the TU that defines the class is compiled only when X11
// was found - exactly what this define says - and without it the
// dynamic_cast below would reference an undefined typeinfo.
#include "os/LinuxHotkeyListener.h"
#endif
// Issue #81: the learn-outcome file the TUI polls (Xlib-free; written in
// every build shape).
#include "os/LinuxLearnStatus.h"
#include "os/LinuxReloadScope.h"
#include "os/LinuxTextInjector.h"
#include "os/LinuxTray.h"
#include "os/SingleInstance.h"
#include "cli/Autostart.h"
#include "cli/CalibrateCommand.h"
#include "cli/Doctor.h"
#include "cli/LibraryCommand.h"
#include "cli/ModelCommand.h"
#include "cli/SetupFlow.h"
#include "cli/StatusCommand.h"
#include "cli/SttCommand.h"
#include "cli/SttTest.h"
#include "cli/TriggerSocket.h"
#include "core/StatsStore.h"
#include "core/SpeechRuntimeReadiness.h"
#ifdef LWF_HAVE_CURSES
#include "ui/tui/TuiApp.h"
#endif

#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <vector>

namespace {

constexpr std::uint32_t kSampleRate = 16000;

// W03-4 rework (post-fix review, RV-FB N1), Linux twin of the helper in the
// Windows block above: the Log singleton's transcript opt-in is the second
// half of debug_log_transcripts. The engine-side flag alone can never write
// a transcript (double gate: engine flag + Log opt-in + Debug level), so
// every surface that builds a ConfigManager must push the setting into
// Log, or the documented flag stays end-to-end dead.
void ApplyTranscriptLogSettings(ConfigManager& config) {
    const bool on = config.Store().GetBool("debug_log_transcripts");
    lwf::Log::SetTranscriptLogging(on);
    if (on) {
        // Transcript lines are written at Debug level (Log::Transcript), so
        // opting in also lowers the level - the user explicitly asked for
        // debug transcript logging.
        lwf::Log::SetLevel(lwf::LogLevel::Debug);
    }
}

// SIGINT/SIGTERM/SIGHUP are converted to flags; everything else stays
// async-signal-safe.
volatile std::sig_atomic_t g_quit_requested = 0;
volatile std::sig_atomic_t g_reload_requested = 0;

extern "C" void DaemonSignalHandler(int signal_number) {
    if (signal_number == SIGHUP) {
        g_reload_requested = 1;
    } else {
        g_quit_requested = 1;
    }
}

void InstallSignalHandlers() {
    struct sigaction action{};
    action.sa_handler = &DaemonSignalHandler;
    action.sa_flags = SA_RESTART;
    ::sigemptyset(&action.sa_mask);
    ::sigaction(SIGINT, &action, nullptr);
    ::sigaction(SIGTERM, &action, nullptr);
    ::sigaction(SIGHUP, &action, nullptr);
    // P0-2 (audit C1): do NOT set SIGCHLD to SIG_IGN here. Children
    // (notify-send, wl-copy/xclip) are spawned via LinuxProcess::Run, which
    // reaps in every path and additionally holds a reaping disposition over
    // its fork+wait window; a global SIG_IGN used to make Run's waitpid fail
    // with ECHILD so every child - every toast, every Wayland clipboard
    // write - reported failure.
}

// Light builds (LWF_BUILD_FULL=OFF) still run the daemon loop, but capture
// and STT are absent: the engine discards cleanly and the startup notice
// explains why.
class NullAudioCapture final : public IAudioCapture {
public:
    void Start() override {}
    void Stop() override {}
};

class PassthroughLlm final : public ILlmProvider {
public:
    std::string Process(const std::string& text, const std::string&) override { return text; }
};

// Engine surface for the daemon: log everything, toast the user-visible
// transitions, keep history.
//
// Issue #52 (live partial transcript): this bridge deliberately does NOT
// override IEngineSink::OnPartialTranscript. The partial text is transcript
// payload for surfaces that already render transcripts (the Windows overlay,
// the future web GUI host); the Linux daemon surface is status-only by the
// privacy rule - notifier toasts never carry transcripts, and D1 (no GUI
// windows on Linux) leaves no on-screen overlay to render a line. The
// default no-op keeps this sink transcript-free.
class DaemonBridge final : public IEngineSink {
public:
    DaemonBridge(LinuxNotifier& notifier, HistoryStore& history, StatsStore& stats)
        : notifier_(notifier), history_(history), stats_(stats) {}

    void OnStatus(const std::string& message) override {
        lwf::Log::Info("engine: " + message);
    }

    void OnError(ErrorCode code, const std::string& detail) override {
        lwf::Log::Error(std::string(ToString(code)) + ": " + detail);
        notifier_.NotifyError(code, detail);
        {
            std::lock_guard<std::mutex> lock(tray_error_mutex_);
            tray_error_ = true;
            tray_error_detail_ = ToString(code);
        }
        // P2-4 (FR-14): an injection failure right after a reported result
        // counts as a failed delivery, with the reason. OnDictationResult
        // runs on this same engine thread, so the pending flag is sound.
        if (result_pending_ && (code == ErrorCode::InjectFailed ||
                                code == ErrorCode::InjectBlockedElevated ||
                                code == ErrorCode::ClipboardBusy)) {
            stats_.RecordFailure(0, ToString(code));
            result_pending_ = false;
        }
    }

    // P0-5 (audit H4): the engine calls this before injection, so the
    // transcript survives an injection failure. HistoryStore::Append is
    // the single authority for the history_enabled gate (the daemon passes
    // the setting into the store at construction); the double gate that
    // used to live here is collapsed.
    void OnDictationResult(const HistoryEntry& entry) override {
        history_.Append(entry);
        stats_.Record([&] {
            DictationRecord record;
            record.timestamp_local = entry.timestamp;
            record.duration_ms = entry.duration_ms;
            record.session_ms = entry.duration_ms;
            record.final_text = entry.text;
            record.raw_text = entry.raw;
            return record;
        }());
        result_pending_ = true;
    }

    // P2-4 (FR-14): the structured delivery signal - see DictationEngine.
    void OnDictationInjected() override {
        stats_.RecordDelivery(0);
        result_pending_ = false;
        ClearTrayError();
        notifier_.Notify("Done", "text was delivered to the focused app", 2000,
                         LinuxNotifier::Urgency::Low);
    }

    void OnDictationCopied() override {
        // The Linux injector has already shown the actionable paste hint.
        // A clipboard copy is not delivery and must not increment the counter.
        result_pending_ = false;
        ClearTrayError();
        lwf::Log::Info("dictation copied to clipboard; manual paste still required");
    }

    // Issue #53: the last failed dictation's audio is held in memory and a
    // `--trigger retry` can recover it. The toast is the user's only cue
    // that speaking again is NOT required - fire it exactly when the slot
    // fills (the engine signals once per hold; the release toggle needs no
    // toast, the recovered text itself is the signal). Same engine-thread
    // contract as OnError's NotifyError above.
    void OnRetryAvailable(bool available) override {
        if (available) {
            notifier_.Notify("Dictation",
                             "speech recognition failed - retry available "
                             "(local-wisper-flow --trigger retry)",
                             5000, LinuxNotifier::Urgency::Normal);
        }
    }

    // Issue #84: status-only error projection for the tray indicator.
    struct TrayErrorState {
        bool has_error = false;
        std::string detail;
    };
    TrayErrorState GetTrayError() const {
        std::lock_guard<std::mutex> lock(tray_error_mutex_);
        return {tray_error_, tray_error_ ? tray_error_detail_ : std::string{}};
    }
    void ClearTrayError() {
        std::lock_guard<std::mutex> lock(tray_error_mutex_);
        tray_error_ = false;
        tray_error_detail_.clear();
    }

private:
    LinuxNotifier& notifier_;
    HistoryStore& history_;
    StatsStore& stats_;
    bool result_pending_ = false;
    mutable std::mutex tray_error_mutex_;
    bool tray_error_ = false;
    std::string tray_error_detail_;
};

void PrintBanner(ConfigManager& config) {
    std::cout << "Local WisperFlow core build: hotkey=" << config.HotkeyCode()
              << " model=" << config.WhisperModelPath()
              << " stt_provider=" << config.SttProvider()
              << " stt_consent=" << (config.SttConsentAccepted() ? "true" : "false")
              << std::endl;
}

std::string ConfigPath(const std::string& data_dir) {
    // P2: shared seeding (exe-dir defaults import) moved into
    // os/DataDir.cpp so every CLI subcommand seeds identically.
    return ConfigPathWithSeeding(data_dir);
}

#ifdef LWF_HAVE_X11
// Issue #81: the concrete X11 listener behind the IHotkeyListener the loop
// holds, or null when the backend is evdev. Learn mode (XGrabKeyboard on the
// whole keyboard) exists only there.
LinuxHotkeyListener* X11Listener(IHotkeyListener* hotkey) {
    return dynamic_cast<LinuxHotkeyListener*>(hotkey);
}
#endif

// P1-8 (FR-16, UP-N10): apply the configured bindings to the live listener -
// the X11 backend re-grabs on its next loop pass and the evdev backend swaps
// its tracker bindings under its own lock, so a changed hotkey takes effect
// without a restart. Issue #81 factored the SIGHUP reload's hotkey step so
// a chord learned through the trigger socket is applied through the SAME
// path: one definition of "the listener's bindings match config.json".
// INVARIANT: stays outside the LWF_HAVE_X11 guard - it talks to the
// IHotkeyListener interface only, so an X11-less build (evdev or no backend)
// still reloads bindings.
void ApplyHotkeyBindings(IHotkeyListener& hotkey, ConfigManager& config) {
    const std::vector<Binding> reloaded =
        lwf::linuxplatform::LoadBindingsLinux(config.Store());
    hotkey.UpdateBindings(reloaded);
    lwf::Log::Info("hotkey bindings reloaded (" +
                   std::to_string(reloaded.size()) + " active)");
}

// Issue #81: publish how a learn request ended to the TUI
// (<data dir>/learn.status, see os/LinuxLearnStatus.h). The outcome itself
// is logged where it is decided; this only reports a write that failed, in
// which case the TUI falls back to watching hotkey_ptt and its own window.
void PublishLearnStatus(const std::string& status_path,
                        const lwf::linuxplatform::LearnStatus& status) {
    if (!lwf::linuxplatform::WriteLearnStatus(status_path, status)) {
        lwf::Log::Error("hotkey learn mode: the outcome could not be written to " +
                        status_path);
    }
}

LinuxHotkeyEvdev* EvdevListener(IHotkeyListener* hotkey) {
    return dynamic_cast<LinuxHotkeyEvdev*>(hotkey);
}

// Unified Linux learn-mode request handler: supports X11 (LinuxHotkeyListener)
// when compiled and active, AND native Wayland/evdev (LinuxHotkeyEvdev) when
// hotkey_evdev_enabled is active.
void RequestHotkeyLearn(IHotkeyListener* hotkey, const std::string& status_path,
                        lwf::linuxplatform::LearnSession& session) {
    lwf::Log::Info("hotkey learn mode requested");
    const std::int64_t now = lwf::linuxplatform::SteadyNowMs();
#ifdef LWF_HAVE_X11
    if (LinuxHotkeyListener* x11 = X11Listener(hotkey)) {
        const std::optional<std::string> refusal =
            lwf::linuxplatform::LearnRequestRefusal(true, x11->WorkerAlive());
        if (refusal.has_value()) {
            lwf::Log::Warning("hotkey learn mode ignored: " + *refusal +
                              " (the X connection may have been lost; restart the daemon)");
            PublishLearnStatus(status_path,
                               {now, lwf::linuxplatform::LearnOutcome::Ignored, *refusal});
            return;
        }
        x11->BeginLearnMode();
        session.NoteRequested(now);
        return;
    }
#endif
    if (LinuxHotkeyEvdev* evdev = EvdevListener(hotkey)) {
        if (!evdev->WorkerAlive()) {
            const std::string reason = "the evdev hotkey worker is not running";
            lwf::Log::Warning("hotkey learn mode ignored: " + reason);
            PublishLearnStatus(status_path,
                               {now, lwf::linuxplatform::LearnOutcome::Ignored, reason});
            return;
        }
        evdev->BeginLearnMode();
        session.NoteRequested(now);
        return;
    }
#ifdef LWF_HAVE_X11
    const std::optional<std::string> refusal =
        lwf::linuxplatform::LearnRequestRefusal(false, false);
    const std::string reason =
        refusal.has_value() ? *refusal
                            : "the X11 hotkey backend is not active (evdev session or Wayland)";
#else
    const std::string reason = "built without X11 and evdev hotkey backend is not active";
#endif
    lwf::Log::Warning("hotkey learn mode ignored: " + reason);
    PublishLearnStatus(status_path, {now, lwf::linuxplatform::LearnOutcome::Ignored, reason});
}

void TakeLearnedHotkey(IHotkeyListener& hotkey, ConfigManager& config,
                       lwf::linuxplatform::LearnSession& session,
                       const std::string& status_path) {
    bool listener_busy = false;
    std::string learned;
    bool took_binding = false;
    bool supported = false;
#ifdef LWF_HAVE_X11
    if (LinuxHotkeyListener* x11 = X11Listener(&hotkey)) {
        supported = true;
        listener_busy = x11->WorkerAlive() && x11->LearnBusy();
        took_binding = x11->TryTakeLearnedBinding(learned);
    }
#endif
    if (!supported) {
        if (LinuxHotkeyEvdev* evdev = EvdevListener(&hotkey)) {
            supported = true;
            listener_busy = evdev->WorkerAlive() && evdev->LearnBusy();
            took_binding = evdev->TryTakeLearnedBinding(learned);
        }
    }
    if (!supported) {
        return;
    }
    const std::int64_t now = lwf::linuxplatform::SteadyNowMs();
    std::optional<lwf::linuxplatform::LearnStatus> outcome =
        session.Poll(now, took_binding, listener_busy);
    if (!took_binding) {
        if (outcome.has_value()) {
            lwf::Log::Info("hotkey learn mode ended without a chord (the listener logged "
                           "the reason: Escape, its own budget, or a refused keyboard "
                           "grab)");
            PublishLearnStatus(status_path, *outcome);
        }
        return;
    }
    const std::optional<Binding> binding =
        HotkeyBinding::Parse(learned, BindingRole::PushToTalk);
    if (!binding.has_value()) {
        lwf::Log::Error("hotkey learn mode captured an unparseable chord; nothing saved");
        outcome->outcome = lwf::linuxplatform::LearnOutcome::Ignored;
        outcome->detail = "the captured chord could not be read; nothing was saved";
        PublishLearnStatus(status_path, *outcome);
        return;
    }
    const std::string label = HotkeyBinding::Serialize(*binding);
    config.Reload();
    for (const std::string& clamped : config.Store().ClampedOnLastLoad()) {
        lwf::Log::Warning(std::string("config value clamped: ") + clamped);
    }
    if (config.Store().CorruptOnLastLoad()) {
        lwf::Log::Error("hotkey learned: config.json was corrupt; moved aside and "
                        "the reloaded defaults (or backup) plus the chord were saved");
    }
    config.Store().SetString("hotkey_ptt", label);
    const bool saved = config.Save();
    if (!saved) {
        lwf::Log::Error("hotkey learned: config.json could not be saved - the chord "
                        "applies now but will not survive a reload");
        outcome->outcome = lwf::linuxplatform::LearnOutcome::Ignored;
        outcome->detail = "the chord was captured but could not be saved to config.json";
    }
    lwf::Log::Info("hotkey learned: " + label);
    ApplyHotkeyBindings(hotkey, config);
    if (saved) {
        outcome->detail = label;
    }
    PublishLearnStatus(status_path, *outcome);
}

int RunDaemon() {
    const std::string data_dir = GetDataDir();
    const std::string logs_dir = data_dir + "/logs";
    lwf::Log::Init(logs_dir);

    // P1-10 (audit M9): tri-state single-instance gate. A real conflict
    // (another live daemon holds the flock) exits 0 like before; a lock
    // that cannot be OPENED (missing dir, permissions, symlink at the lock
    // path) is an error and exits 1 - it must not masquerade as "already
    // running". The lock file lives under $XDG_RUNTIME_DIR or the
    // per-user data dir, never /tmp. The log is initialized first so all
    // three outcomes leave a distinct line in lwf.log.
    auto instance = std::make_unique<SingleInstance>("localwisperflow-daemon");
    switch (instance->Result()) {
        case SingleInstanceResult::Conflict:
            lwf::Log::Info("single-instance: another daemon holds the lock; exiting");
            std::cout << "Local WisperFlow daemon is already running." << std::endl;
            return 0;
        case SingleInstanceResult::Error:
            lwf::Log::Error("single-instance: daemon lock could not be opened; exiting");
            std::cout << "Local WisperFlow daemon lock could not be opened (see " << logs_dir
                      << "/lwf.log)." << std::endl;
            return 1;
        case SingleInstanceResult::Ok:
            lwf::Log::Info("single-instance: daemon lock acquired");
            break;
    }

    lwf::Log::Info(std::string("Local WisperFlow daemon ") + lwf::AppVersion() +
                   " starting, data dir " + data_dir + ", session " +
                   lwf::linuxplatform::ToString(lwf::linuxplatform::DetectSession()));

    static std::atomic<int> g_fsm_diag{0};
    lwf::CrashHandler::Install(logs_dir, &g_fsm_diag);

    InstallSignalHandlers();

    ConfigManager config(ConfigPath(data_dir));
    ApplyTranscriptLogSettings(config);
    for (const std::string& clamped : config.Store().ClampedOnLastLoad()) {
        lwf::Log::Warning(std::string("config value clamped: ") + clamped);
    }
    if (config.Store().CorruptOnLastLoad()) {
        lwf::Log::Error("config was corrupt; defaults loaded");
    }

    LinuxNotifier notifier;
    notifier.SetEnabled(config.Store().GetBool("daemon_toasts"));

    const auto caps = lwf::linuxplatform::ProbeCapabilities();
    lwf::Log::Info(std::string("capabilities: x11_hotkey=") + (caps.x11_hotkey ? "1" : "0") +
                   " portal_hotkey=" + (caps.portal_hotkey ? "1" : "0") +
                   " evdev_hotkey=" + (caps.evdev_hotkey ? "1" : "0") +
                   " xtest_inject=" + (caps.xtest_inject ? "1" : "0") +
                   " tui=" + (caps.tui ? "1" : "0") + " toasts=" + (caps.toasts ? "1" : "0"));

    // --- audio -----------------------------------------------------------
    // W08-2 (2026-12-21 post-fix review): a capture-init failure (no
    // microphone, PipeWire/PulseAudio down at login) must degrade like every
    // sibling provider below - the MiniaudioCapture ctor throw used to
    // propagate to "Fatal:" exit 1, and the autostart unit's
    // Restart=on-failure + RestartSec=2 turned it into a 2-second restart
    // loop at every login. The daemon stays up (trigger socket, hotkey,
    // status) and dictation reports E-10 until a capture device appears;
    // the light build's NullAudioCapture is the same degraded shape by
    // design. The engine already handles a failing capture at runtime
    // (DictationEngine -> MicUnavailable).
    NullAudioCapture null_audio;
    bool capture_available = true;
#ifdef LWF_BUILD_FULL
    // W08-1: mic_device names the capture device to open ("" = the
    // session default, the previous behavior; a name that matches no
    // capture device falls back to the default with a logged warning -
    // MiniaudioCapture logs it).
    std::unique_ptr<MiniaudioCapture> audio;
    try {
        audio = std::make_unique<MiniaudioCapture>(
            kSampleRate, 1, config.Store().GetString("mic_device"));
    } catch (const std::bad_alloc&) {
        throw;  // out-of-memory stays fatal like every other allocation
    } catch (const std::exception& e) {
        capture_available = false;
        lwf::Log::Error(std::string("audio capture init failed (E-10): ") + e.what() +
                        " - dictation offline until a microphone appears "
                        "(local-wisper-flow doctor checks the audio hardware)");
        // RV-FH N3: no toast here - the startup readiness summary below
        // owns the single user-facing E-10 notification, so a capture failure
        // does not toast twice.
    }
    IAudioCapture& audio_ref =
        audio != nullptr ? static_cast<IAudioCapture&>(*audio)
                         : static_cast<IAudioCapture&>(null_audio);
    // #48 (mic picker): the mic_device the live capture opened with. The
    // SIGHUP reload block compares this against the reloaded value and, on
    // a change, pushes engine.SetMicDevice() so the NEXT dictation runs on
    // the new device without a daemon restart. Only tracked when the capture
    // actually initialized - on the null-capture degrade path (audio ==
    // nullptr, E-10) the engine runs NullAudioCapture and a mic_device
    // change stays restart-only: there is no live capture object to
    // re-open (a restart re-runs the ctor above and restores dictation).
    std::string mic_device_applied = config.Store().GetString("mic_device");
#else
    IAudioCapture& audio_ref = null_audio;
#endif

    // --- STT ---------------------------------------------------------------
    UnavailableStt unavailable_stt;
#ifdef LWF_BUILD_FULL
    std::unique_ptr<LocalWhisperProvider> local_stt;
    try {
        local_stt = std::make_unique<LocalWhisperProvider>(
            ResolveModelPath(config.WhisperModelPath()));
        // R17-1: apply the configured whisper language (""/"auto" leaves the
        // provider on auto-detect, matching the schema default).
        local_stt->SetLanguage(config.Store().GetString("whisper_language"));
    } catch (const std::bad_alloc&) {
        lwf::Log::Error("whisper model load ran out of memory");
        notifier.NotifyError(ErrorCode::ModelLoadFailed,
                             "not enough memory for the speech model");
    } catch (const std::exception& e) {
        lwf::Log::Error(std::string("whisper model failed to load: ") + e.what());
        notifier.NotifyError(ErrorCode::ModelMissing, "speech model is missing");
    }
    IInferenceProvider& local_stack =
        local_stt ? static_cast<IInferenceProvider&>(*local_stt)
                  : static_cast<IInferenceProvider&>(unavailable_stt);
#else
    lwf::Log::Warning("built with LWF_BUILD_FULL=OFF: dictation and tone "
                      "feedback need a full build (see docs/UBUNTU_DEPS.md)");
    IInferenceProvider& local_stack = unavailable_stt;
#endif

    // --- dictionary ----------------------------------------------------------
    // Moved ahead of the cloud wiring below (issue #55): the cloud providers
    // pin their dictionary keyterms at construction, exactly like the Windows
    // main does, so the dictionary must be loaded first. The cleanup and
    // snippet consumers below keep reading it in the same order as before.
    PersonalDictionary dictionary;
    dictionary.Load(data_dir + "/dictionary.json");
#ifdef LWF_BUILD_FULL
    // Issue #24: the personal dictionary must reach local whisper, not only
    // the post-processing Enforce pass. The cloud providers below get
    // Words() as keyterms (via CloudDictionaryKeyterms); the local provider
    // gets the same words as the bounded initial-prompt prefix. Guarded like
    // SetLanguage above because local_stt stays null when the model failed to
    // load.
    if (local_stt) {
        local_stt->SetPromptPrefix(DictionaryPromptPrefix(dictionary));
    }
#endif

    // --- cloud STT stack (issue #55) -----------------------------------------
    // The Windows main's cloud block, ported to the libcurl transport: the
    // providers were already portable (lwf_core) - only the transport was
    // Windows-only. The consent gate is the same one (core/ConsentGate.h:
    // known provider + recorded consent + env-only key), and the routing
    // sources below stay live so the daemon's SIGHUP reload of
    // stt_consent_accepted / stt_provider applies at the next utterance.
    const std::string stt_provider_name = config.SttProvider();
    // Issue #40: cloud requests carry the personal dictionary's words as
    // vendor term hints alongside the audio; stt_cloud_dictionary_off
    // (additive, default false = pre-#40 behavior) empties that payload so
    // only audio leaves the machine. Read once here because the provider
    // instances below pin their term lists at construction - toggling the
    // opt-out applies at the next launch, the same restart semantics as
    // switching cloud vendor.
    const std::vector<std::string> cloud_keyterms =
        CloudDictionaryKeyterms(dictionary.Words(),
                                config.Store().GetBool(kSttCloudDictionaryOffKey));
    lwf::cloud::LinuxCloudProviderBundle cloud_bundle;
    {
        const char* key_env = ApiKeyEnvFor(stt_provider_name);
        const std::string secrets_path = lwf::secrets::SecretsPath(data_dir);
        const std::string api_key =
            key_env != nullptr ? lwf::secrets::ResolveSecret(key_env, secrets_path)
                               : std::string();
        cloud_bundle = lwf::cloud::BuildLinuxCloudProvider(
            stt_provider_name, config.SttConsentAccepted(), api_key, config.SttLanguage(),
            config.SttTimeoutMs(), static_cast<std::size_t>(config.SttMaxClips()),
            cloud_keyterms);
        if (!cloud_bundle.status_message.empty()) {
            if (cloud_bundle.provider != nullptr) {
                lwf::Log::Info(cloud_bundle.status_message);
            } else {
                lwf::Log::Warning(cloud_bundle.status_message);
            }
        }
    }
    std::unique_ptr<ISttProvider> cloud_provider = std::move(cloud_bundle.provider);
    // Preserve provider readiness before ownership is moved into SttRouter.
    const bool cloud_stt_available = cloud_provider != nullptr;
    SttRoutingConfig stt_routing;
    // Issue #20: provider and consent are live sources reading the same
    // SettingsStore the settings surfaces write (Get* are mutex-guarded, so
    // the engine thread may read them while another thread mutates), so
    // revoking consent or switching to local applies at the next utterance
    // instead of the next launch - and the daemon's SIGHUP reload feeds the
    // same store. The cloud instance itself is built once above, so
    // cloud_provider_name pins the gate to the vendor that object
    // implements: a mid-run switch to a different cloud provider routes
    // local until restart.
    stt_routing.provider_source = [&config] { return config.SttProvider(); };
    stt_routing.consent_source = [&config] { return config.SttConsentAccepted(); };
    const std::string secrets_path_for_router = lwf::secrets::SecretsPath(data_dir);
    stt_routing.api_key_source = [stt_provider_name, secrets_path_for_router] {
        const char* env_name = ApiKeyEnvFor(stt_provider_name);
        return env_name != nullptr
                   ? lwf::secrets::ResolveSecret(env_name, secrets_path_for_router)
                   : std::string();
    };
    if (cloud_provider != nullptr) {
        stt_routing.cloud_provider_name = stt_provider_name;
    }
    PassthroughLlm passthrough_llm;
    auto local_chain = std::make_unique<LocalProviderStack>(local_stack, passthrough_llm);
    SttRouter stt_router(std::move(local_chain), std::move(cloud_provider), stt_routing);

    // --- cleanup pipeline ---------------------------------------------------
    ILlmProvider* llm = &passthrough_llm;
    bool cleanup_llm_available = false;
#ifdef LWF_BUILD_FULL
    std::optional<LocalLlamaProvider> llama_provider;
    const std::string llm_model_path = ResolveModelPath(config.LlmModelPath());
    if (!llm_model_path.empty()) {
        try {
            llama_provider.emplace(llm_model_path);
            llm = &*llama_provider;
            cleanup_llm_available = true;
            lwf::Log::Info("llm model loaded: " + llm_model_path);
        } catch (const std::exception& e) {
            lwf::Log::Warning(std::string("llm disabled: ") + e.what());
        }
    }
#endif
    SnippetStore snippets;
    if (!snippets.Load(data_dir + "/snippets.json")) {
        snippets.SetEntries({});
    }
    snippets.SetMode(config.Store().GetString("snippet_mode"));
    SpokenCommandProcessor spoken;
    spoken.SetAggressive(config.Store().GetBool("spoken_commands_aggressive"));

    DictationCleanup cleanup(llm);
    if (!cleanup_llm_available) {
        cleanup.SetEnabled(false);
    } else {
        cleanup.SetEnabled(config.Store().GetBool("cleanup_enabled"));
    }
    cleanup.SetMinWords(config.Store().GetInt("cleanup_min_words"));
    cleanup.SetTimeoutMs(config.Store().GetInt("cleanup_timeout_ms"));
    TextPipeline pipeline(cleanup);
    pipeline.SetSpokenCommands(&spoken);
    pipeline.SetDictionary(&dictionary);
    pipeline.SetSnippets(&snippets);

    // --- injector -----------------------------------------------------------
    auto injector = lwf::linuxplatform::CreateTextInjector();
    injector->SetNotifier(&notifier);
    injector->SetInjectDelayMs(config.Store().GetInt("inject_delay_ms"));
    injector->SetClipboardRestoreDelayMs(
        config.Store().GetInt("clipboard_restore_delay_ms"));

    // Issue #87: per-application profiles - the Linux twin of the Windows
    // composition root (app_profiles.json, else the built-in profiles; the
    // active window resolved against them per dictation). Both sources run
    // on the engine thread only. The resolver is immutable after this load,
    // so the engine thread's reads never race a writer: app_profiles.json is
    // read at startup and an edit applies at the next daemon restart, as in
    // the Windows app.
    // DECISION: the built-in profiles are the Windows defaults, so their
    // paste chords are not applied here - the injector's own terminal-aware
    // chord is the better Linux default; a profile from the user's file is
    // honored in full. Cleanup instructions apply from either source.
    AppContextResolver app_context;
    const bool profiles_from_file = app_context.Load(data_dir + "/app_profiles.json");
    if (profiles_from_file) {
        lwf::Log::Info("app profiles: " + std::to_string(app_context.ProfileNames().size()) +
                       " profiles loaded from app_profiles.json");
    } else {
        app_context.UseBuiltInProfiles();
        lwf::Log::Info("app profiles: no app_profiles.json; using the built-in profiles "
                       "for cleanup only (paste chords stay terminal-aware)");
    }
    for (const std::string& warning : app_context.Warnings()) {
        lwf::Log::Warning("app profiles: " + warning);
    }
    if (lwf::linuxplatform::DetectSession() != lwf::linuxplatform::Session::X11) {
        lwf::Log::Info("app profiles: the active window is unknown on this session "
                       "(wayland or headless); per-app profiles are not applied");
    }
    IActiveWindow* active_window = CreateActiveWindow();
    // An unknown chord is reported once per profile (not on every
    // dictation); the set is touched on the injecting thread only, like the
    // resolver and the active window.
    std::set<std::string> warned_chord_profiles;
    injector->SetInjectionOptionsProvider([&app_context, active_window, profiles_from_file,
                                           &warned_chord_profiles] {
        const AppProfile& profile =
            lwf::linuxprofiles::ResolveActiveProfile(app_context, *active_window);
        const auto options = lwf::linuxprofiles::InjectionOptionsFor(profile, profiles_from_file);
        const std::string warning =
            lwf::linuxprofiles::UnknownChordWarning(profile, options, warned_chord_profiles);
        if (!warning.empty()) {
            lwf::Log::Warning("app profiles: " + warning);
        }
        return options;
    });
    std::mutex active_prompt_mu;
    std::string active_cleanup_prompt;
    {
        const auto loaded_prompts = lwf::prompts::LoadPrompts(data_dir);
        active_cleanup_prompt = lwf::prompts::ActivePromptText(loaded_prompts);
        if (!active_cleanup_prompt.empty()) {
            lwf::Log::Info("cleanup prompt mode active: " +
                           lwf::prompts::ActivePromptName(loaded_prompts));
        }
    }
    cleanup.SetContextSource([&app_context, active_window, &active_prompt_mu,
                              &active_cleanup_prompt] {
        CleanupContext ctx = lwf::linuxprofiles::CleanupContextFor(
            lwf::linuxprofiles::ResolveActiveProfile(app_context, *active_window));
        std::string user_prompt;
        {
            std::lock_guard<std::mutex> lock(active_prompt_mu);
            user_prompt = active_cleanup_prompt;
        }
        if (!user_prompt.empty()) {
            if (!ctx.prompt_addendum.empty()) {
                ctx.prompt_addendum += "\n";
            }
            ctx.prompt_addendum += user_prompt;
        }
        return ctx;
    });

    // Linux command mode captures the active PRIMARY selection without
    // mutating CLIPBOARD. These dependencies outlive the engine worker.
    LinuxSelectionCapture selection_capture(lwf::linuxplatform::DetectSession());
    CommandModeController command_controller(
        selection_capture, cleanup_llm_available ? llm : nullptr, *injector);

    // --- engine -------------------------------------------------------------
    HistoryStore history(data_dir + "/history.jsonl",
                         config.Store().GetBool("history_enabled"),
                         config.Store().GetBool("keep_raw_in_history"),
                         config.Store().GetInt("history_max_entries"),
                         config.Store().GetInt("history_max_age_days"));
    // P2-4 (FR-14): local-only usage counters (words and delivery outcomes,
    // never transcripts - the file stays stats.json under the 0700 data dir).
    StatsStore stats(data_dir + "/stats.json");
    DaemonBridge bridge(notifier, history, stats);
    // Issue #54: the router's routing decisions persist into stats.json's
    // reserved last_engine record and log as engine status lines - the
    // surfaces (`status`, the TUI overlay, the report) read the record
    // without a live daemon and without lwf.log. The sink runs on the
    // engine worker thread; DaemonBridge::OnStatus is Log-only
    // (mutex-guarded), and StatsStore is mutex-guarded - both
    // cross-thread-safe.
    stt_router.SetStatusSink([&bridge, &stats](const SttEngineStatus& status) {
        bridge.OnStatus(FormatEngineStatus(status));
        stats.RecordEngine(0, status);
    });

    const std::string unseen_crash = lwf::CrashReporter::FindUnseenCrash(logs_dir);
    if (!unseen_crash.empty()) {
        bridge.OnError(ErrorCode::Unknown, "The daemon stopped unexpectedly - see logs");
        lwf::CrashReporter::MarkSeen(unseen_crash);
    }

    EngineSettings settings;
    settings.min_hold_ms = config.Store().GetInt("min_hold_ms");
    settings.max_recording_ms = config.Store().GetInt("max_recording_ms");
    settings.hands_free_silence_ms = config.Store().GetInt("hands_free_silence_ms");
    settings.sound_enabled = config.Store().GetBool("sound_enabled");
    settings.sound_volume = config.Store().GetDouble("sound_volume");
    settings.streaming_stt = config.Store().GetBool("streaming_stt");
    settings.streaming_min_segment_ms = config.Store().GetInt("streaming_min_segment_ms");
    settings.streaming_pause_ms = config.Store().GetInt("streaming_pause_ms");
    // Issue #25: mic tail kept after a push-to-talk release so the
    // utterance's last syllable is not clipped (0 = the old immediate stop).
    settings.release_hangover_ms = config.Store().GetInt("release_hangover_ms");
    // Issue #47: opt-in pre-roll buffer (schema rows preroll_enabled, default
    // off, and preroll_ms, default 350, range 0..1000): when enabled the
    // engine holds the mic open between dictations (rolling capture) and
    // prepends the pre-press window to the next session's STT input. Live
    // (hot_apply=true, issue #141 - a privacy switch): the SIGHUP reload
    // block refreshes these two fields on this snapshot and pushes it with
    // SetSettings, which rebuilds the pre-roll ring and closes rolling
    // capture when disabled.
    settings.preroll_enabled = config.Store().GetBool("preroll_enabled");
    settings.preroll_ms = config.Store().GetInt("preroll_ms");
    // Issue #51: opt-in trim of leading/trailing silence from the STT-bound
    // audio at the recorded VAD speech span; the pad is kept around it.
    // Restart-only (hot_apply=false): the SIGHUP reload pushes this startup
    // snapshot with only dictation_enabled and the pre-roll keys refreshed
    // (see the reload block below), so these fields keep their startup
    // values until a restart.
    settings.silence_trim_enabled = config.Store().GetBool("silence_trim_enabled");
    settings.silence_trim_pad_ms = config.Store().GetInt("silence_trim_pad_ms");
    // Issue #50: optional local DSP stage (noise suppression + AGC) on the
    // capture stream, before VAD and STT (src/audio/Dsp.h). Restart-only
    // (hot_apply=false) for the same reason as the trim keys above - the
    // reload never refreshes these fields on the snapshot it pushes; the
    // engine applies the flags per session at BeginCapture.
    settings.noise_suppression_enabled = config.Store().GetBool("noise_suppression_enabled");
    settings.noise_suppression_strength =
        config.Store().GetInt("noise_suppression_strength");
    settings.agc_enabled = config.Store().GetBool("agc_enabled");
    // Post-fix FB contract keys (2026-12-21, cluster FB pins the
    // EngineSettings side): wire the schema rows the engine consumes -
    // quiet_speech_boost (schema row restored by FB; the field existed but
    // no daemon path read the setting), command_timeout_ms (schema default
    // 8000, range 500..60000; the engine clamps), dictionary_fuzzy (on by
    // default), debug_log_transcripts (off by default).
    settings.quiet_speech_boost = config.Store().GetBool("quiet_speech_boost");
    settings.command_timeout_ms = config.Store().GetInt("command_timeout_ms");
    settings.dictionary_fuzzy = config.Store().GetBool("dictionary_fuzzy");
    settings.debug_log_transcripts = config.Store().GetBool("debug_log_transcripts");
    // Issue #19: the pause switch rides the startup snapshot; the reload
    // block keeps it live through SetDictationEnabled so the engine (not the
    // daemon loop below) stays the single gate authority.
    settings.dictation_enabled = config.Store().GetBool("dictation_enabled");

#ifdef LWF_BUILD_FULL
    // W01-4/W08-1: tone feedback on Linux. TonePlayer is the same
    // miniaudio playback path the Windows GUI uses (src/audio/TonePlayer.cpp
    // is compiled into this target only in the full build; the light build
    // has no miniaudio and keeps compiling without it - the same gating as
    // the whisper/llama providers). sound_volume flows through the engine:
    // DictationEngine::PlayTone passes the live settings snapshot to every
    // Play. Constructed only when sound_enabled so a silent daemon never
    // spawns the playback worker thread; with the setting off, tones_ stays
    // null and PlayTone no-ops (the Windows path with the setting off).
    // Declared before the engine so ~DictationEngine runs first - the
    // engine holds a raw pointer to the player. Both sound_* keys are
    // restart-only (hot_apply=false); the reload block below documents
    // that a restart is required.
    std::unique_ptr<ToneGenerator::TonePlayer> tone_player;
    if (settings.sound_enabled) {
        tone_player = std::make_unique<ToneGenerator::TonePlayer>();
    }
#endif

    DictationFSM fsm;
    fsm.SetTransitionListener([](State, Trigger, State current) {
        g_fsm_diag.store(static_cast<int>(current), std::memory_order_relaxed);
    });
    RealClock clock;
#ifdef LWF_HAVE_VAD
    std::unique_ptr<SileroVadProvider> vad_provider;
    try {
        std::string vad_model_path = data_dir + "/models/silero_vad.onnx";
        if (!std::filesystem::is_regular_file(vad_model_path)) {
            // Production .debs ship the pinned model beside the executable;
            // a user-managed data-dir copy still takes precedence.
            const std::string packaged_model = GetExeDir() + "/silero_vad.onnx";
            if (std::filesystem::is_regular_file(packaged_model)) {
                vad_model_path = packaged_model;
            }
        }
        vad_provider = std::make_unique<SileroVadProvider>(
            vad_model_path, static_cast<float>(config.VadThreshold()));
    } catch (const std::exception& e) {
        lwf::Log::Warning(std::string("vad model failed to load; running without silence "
                                     "gating: ") +
                          e.what());
    }
    DictationEngine engine(audio_ref, vad_provider.get(), stt_router, pipeline, *injector, fsm,
                           clock, bridge, settings);
    engine.SetCommandController(&command_controller);
#else
    DictationEngine engine(audio_ref, /*vad=*/nullptr, stt_router, pipeline, *injector, fsm,
                           clock, bridge, settings);
    engine.SetCommandController(&command_controller);
#endif
#ifdef LWF_BUILD_FULL
    if (tone_player != nullptr) {
        engine.SetToneFeedback(tone_player.get());
    }
#endif

    std::unique_ptr<IHotkeyListener> hotkey =
        lwf::linuxplatform::CreateHotkeyListener(config.Store());
    engine.Start();

    // P2-7 (FR-05 fallback 3): the trigger socket lets a desktop shortcut
    // drive the daemon (toggle/cancel/paste-last) on sessions where a
    // global hotkey is unavailable (Wayland default). Best effort: the
    // daemon stays up without it when the path is unusable.
    lwf::ModelSleepController linux_sleep_ctrl;
    std::thread linux_wake_thread;
    auto linux_enter_sleep = [&]() {
        if (!linux_sleep_ctrl.EnterSleep()) {
            lwf::Log::Info("daemon: already sleeping or waking");
            return;
        }
        engine.PostEvent(EngineEventType::Cancel);
#ifdef LWF_BUILD_FULL
        if (local_stt) {
            local_stt->Unload();
        }
        if (llama_provider.has_value()) {
            llama_provider->Unload();
        }
#endif
        lwf::Log::Info("daemon: entered sleep mode (models unloaded)");
        notifier.Notify("Local WisperFlow",
                        "Models unloaded — press your hotkey anytime to wake", 3500,
                        LinuxNotifier::Urgency::Low);
    };
    auto linux_wake_if_sleeping = [&]() -> bool {
        const auto res = linux_sleep_ctrl.TriggerWakeOnHotkey();
        if (res == lwf::WakeTriggerResult::NotSleeping) {
            return false;
        }
        const auto now = std::chrono::steady_clock::now();
        if (res == lwf::WakeTriggerResult::AlreadyWaking) {
            if (linux_sleep_ctrl.ShouldEmitRepeatWakeNotice(now)) {
                notifier.Notify("Local WisperFlow", lwf::kWakeNotificationMessage, 5000,
                                LinuxNotifier::Urgency::Normal);
            }
            return true;
        }
        linux_sleep_ctrl.RecordWakeNotice(now);
        lwf::Log::Info("daemon: hotkey pressed while sleeping; waking models");
        notifier.Notify("Local WisperFlow", lwf::kWakeNotificationMessage, 5000,
                        LinuxNotifier::Urgency::Normal);
        if (linux_wake_thread.joinable()) {
            linux_wake_thread.join();
        }
        linux_wake_thread = std::thread([&]() {
            bool ok = true;
#ifdef LWF_BUILD_FULL
            if (local_stt) {
                ok = local_stt->Reload() && ok;
            }
            if (llama_provider.has_value()) {
                ok = llama_provider->Reload() && ok;
            }
#endif
            linux_sleep_ctrl.CompleteWake(ok);
            if (ok) {
                lwf::Log::Info("daemon: models reloaded and ready");
                notifier.Notify("Local WisperFlow", "Models awake — ready for dictation", 3000,
                                LinuxNotifier::Urgency::Low);
            } else {
                notifier.NotifyError(ErrorCode::ModelLoadFailed,
                                     "failed to reload models from sleep");
            }
        });
        return true;
    };

    lwf::cli::trigger::Server trigger_server;
    trigger_server.Start();

    // Issue #84: optional StatusNotifierItem tray indicator. Silently degrades
    // when libdbus-1, DBUS_SESSION_BUS_ADDRESS, or StatusNotifierWatcher is
    // absent (headless/CI stays unaffected).
    lwf::linuxtray::LinuxTray tray;
    tray.Start();

    // Issue #81: the learn-outcome file the TUI polls while a capture
    // waits, and the one learn session this daemon can have in flight
    // (a second learn-hotkey request restarts it).
    const std::string learn_status_path = lwf::linuxplatform::LearnStatusPath(data_dir);
    lwf::linuxplatform::LearnSession learn_session;
    // Issue #81 (round 3): the status file holds CLOCK_MONOTONIC stamps,
    // which restart at boot - a line kept across a reboot could pass the
    // TUI's stamp test ("Hotkey set to <old chord>" on the first capture
    // after a reboot). A daemon start (every boot starts one) removes it.
    if (!lwf::linuxplatform::RemoveLearnStatus(learn_status_path)) {
        lwf::Log::Warning("hotkey learn mode: a stale status file could not be "
                          "removed at start: " + learn_status_path);
    }

    // P0-1 (audit L3 + UP-N5, FR-12): honest readiness. The daemon may say
    // "ready" only when a hotkey backend exists AND the speech engine is
    // available; otherwise it reports the first missing piece and never
    // claims readiness. The old unconditional "daemon ready" made a light
    // build look healthy while it could never transcribe.
    // Issue #75 (2026-12-28): build capability and model load state are
    // separate facts. On a FULL build whose model failed to load, the
    // load-time handler above already notified the specific cause
    // (ModelLoadFailed / ModelMissing, with the reason) - reporting E-01
    // "no speech engine in this build" ON TOP of that both double-notifies
    // and misleads (it tells a full-build user to install the full package
    // they are already running). The classifier keeps the three states
    // apart: a light build (E-01), a full build with no provider at all
    // (E-02), and a full build with at least one live provider (the ready
    // path - a failed local model next to a consented cloud provider
    // dictates through the cloud).
    bool full_speech_build = false;
    bool local_stt_available = false;
#ifdef LWF_BUILD_FULL
    full_speech_build = true;
    local_stt_available = local_stt != nullptr;
#endif
    const SpeechRuntimeReadiness speech_readiness =
        EvaluateSpeechRuntimeReadiness(full_speech_build,
                                       local_stt_available,
                                       cloud_stt_available);
    // Issue #88: answer read-only `ping` health probes with actual backend
    // readiness and FSM state (no transcripts, no secrets).
    const bool engine_available = speech_readiness == SpeechRuntimeReadiness::Ready;
    const bool has_hotkey = hotkey != nullptr;
    bool has_vad = false;
#ifdef LWF_HAVE_VAD
    has_vad = vad_provider != nullptr;
#endif
    trigger_server.SetStatusProvider(
        [engine_available, has_hotkey, capture_available, has_vad, &fsm]() {
            return std::string("engine=") + (engine_available ? "ok" : "missing") +
                   " hotkey=" + (has_hotkey ? "ok" : "none") +
                   " capture=" + (capture_available ? "ok" : "none") +
                   " vad=" + (has_vad ? "ok" : "none") +
                   " state=" + ToString(fsm.GetCurrentState());
        });
    if (speech_readiness == SpeechRuntimeReadiness::BuildUnavailable) {
        notifier.NotifyError(ErrorCode::EngineUnavailable, "");
        lwf::Log::Error("daemon degraded: no speech engine in this build (E-01); "
                        "dictation unavailable - install the full package or rebuild "
                        "with LWF_BUILD_FULL=ON (see docs/UBUNTU_DEPS.md)");
    } else if (speech_readiness == SpeechRuntimeReadiness::ProviderUnavailable) {
        // The binary has the full STT engine, but none of its configured
        // providers initialized: the model failed to load (the load-time
        // handler above already notified the specific cause - no second
        // notification here) and no consented cloud provider took its place.
        // In the common local case this is E-02 (the model is missing or
        // invalid); it must never be mislabeled as E-01.
        lwf::Log::Error("daemon degraded: the speech model failed to load (see the "
                        "model error above) and no cloud STT provider "
                        "initialized (E-02); dictation unavailable - check the "
                        "model file, cloud consent and provider credentials; run "
                        "local-wisper-flow model list and doctor");
    } else if (hotkey == nullptr) {
        notifier.Notify("Dictation daemon",
                        "no global hotkey in this session - dictation unavailable",
                        6000, LinuxNotifier::Urgency::Normal);
        lwf::Log::Error("daemon degraded: no hotkey backend in this session (X11 "
                        "grab unavailable and evdev opt-in off); dictation "
                        "unavailable");
    } else if (!capture_available) {
        // W08-2: the capture device could not be initialized. The daemon
        // stays up and keeps serving trigger/status; dictation reports
        // E-10 until a microphone appears (plugging one in, or a
        // mic_device change on this degraded path, needs a daemon restart
        // - the engine is on the null capture and the #48 live mic switch
        // only re-opens a live capture object; a restart re-runs the
        // capture ctor and restores dictation).
        notifier.Notify("Dictation daemon",
                        "no microphone (E-10) - dictation offline until one appears",
                        6000, LinuxNotifier::Urgency::Normal);
        lwf::Log::Error("daemon degraded: audio capture unavailable (E-10); "
                        "dictation offline - check the microphone and run "
                        "local-wisper-flow doctor");
    } else {
        notifier.Notify("Dictation daemon", "ready - press the hotkey and speak", 3000,
                        LinuxNotifier::Urgency::Low);
        lwf::Log::Info("daemon ready: hold the hotkey and speak");
    }

    bool restart_requested = false;
    State previous_state = State::IDLE;
    while (!g_quit_requested) {
        if (g_reload_requested) {
            g_reload_requested = 0;
            config.Reload();
            // R16-2: Reload() silently renames a corrupt file to .bad and
            // reverts every setting to defaults. Surface it the same way the
            // startup path does - per-key clamp warnings plus a corrupt
            // notice - so a revert to defaults never looks like a clean
            // reload.
            for (const std::string& clamped : config.Store().ClampedOnLastLoad()) {
                lwf::Log::Warning(std::string("config value clamped: ") + clamped);
            }
            const bool reload_corrupt = config.Store().CorruptOnLastLoad();
            if (reload_corrupt) {
                lwf::Log::Error("config reload: file was corrupt; moved aside and "
                                "defaults loaded");
                notifier.NotifyError(ErrorCode::ConfigCorrupt,
                                     "config.json was corrupt; defaults loaded");
            }
            // P1-5 (audit M2): this block runs on the main thread while the
            // engine thread reads the same knobs inside TextPipeline /
            // LinuxTextInjector. Every setter below is now race-safe:
            // notifier enabled_ went atomic with P1-13, spoken aggressive_,
            // cleanup enabled_ and injector inject_delay_ms_ / clipboard
            // restore delay are atomic
            // scalars, and the snippet mode swaps a copy-on-write
            // shared_ptr under a small mutex (std::string move-assign was a
            // torn-read hazard).
            notifier.SetEnabled(config.Store().GetBool("daemon_toasts"));
            injector->SetInjectDelayMs(config.Store().GetInt("inject_delay_ms"));
            injector->SetClipboardRestoreDelayMs(
                config.Store().GetInt("clipboard_restore_delay_ms"));
            spoken.SetAggressive(config.Store().GetBool("spoken_commands_aggressive"));
            cleanup.SetEnabled(cleanup_llm_available &&
                               config.Store().GetBool("cleanup_enabled"));
            {
                const auto reloaded_prompts = lwf::prompts::LoadPrompts(data_dir);
                const std::string new_prompt = lwf::prompts::ActivePromptText(reloaded_prompts);
                std::lock_guard<std::mutex> lock(active_prompt_mu);
                if (new_prompt != active_cleanup_prompt) {
                    active_cleanup_prompt = new_prompt;
                    lwf::Log::Info("cleanup prompt reloaded: " +
                                   lwf::prompts::ActivePromptName(reloaded_prompts));
                }
            }
            // Issue #19: push the live pause switch into the engine (hot key
            // dictation_enabled, so the reload honors it). The engine is the
            // gate authority now - the hotkey loop below posts every event
            // ungated - and a pause landing mid-session cancels the capture
            // in the engine like the cancel hotkey instead of leaving the mic
            // running until max_recording_ms.
            // Privacy switches apply live: disabling history stops subsequent
            // writes, and disabling pre-roll stops the rolling capture between
            // sessions and drops the retained in-memory ring. Keep the local
            // startup snapshot in sync before using SetSettings so a reload
            // cannot overwrite the dictation pause state with a stale value.
            history.SetEnabled(config.Store().GetBool("history_enabled"));
            settings.dictation_enabled = config.Store().GetBool("dictation_enabled");
            settings.preroll_enabled = config.Store().GetBool("preroll_enabled");
            settings.preroll_ms = config.Store().GetInt("preroll_ms");
            engine.SetSettings(settings);
#ifdef LWF_BUILD_FULL
            // #48 (mic picker): a CHANGED mic_device applies without a
            // restart on the live-capture path - pushed into the engine,
            // which re-opens the capture (SetDeviceName -> Reinitialize)
            // before the next dictation press. The TUI's mic picker is
            // what writes the key (a pick saves + SIGHUPs exactly this
            // block). Deliberately skipped on the degraded E-10 path
            // (audio == nullptr: the engine runs the null capture, there
            // is no live device to re-open - restart-only, see the W08-2
            // comment above) and in light builds (no capture at all).
            if (audio != nullptr) {
                const std::string mic_device_now = config.Store().GetString("mic_device");
                if (mic_device_now != mic_device_applied) {
                    mic_device_applied = mic_device_now;
                    engine.SetMicDevice(mic_device_now);
                    lwf::Log::Info(
                        "mic_device changed to '" +
                        (mic_device_now.empty() ? std::string("(session default)")
                                                : mic_device_now) +
                        "' - the next dictation uses the new device");
                }
            }
#endif
            // Issue #49: vad_threshold is live now (the one-click calibration
            // write path). The reload pushes the reloaded value into the
            // running engine, which forwards it to the VAD provider - the
            // very next scored 512-sample window uses the new bar. This is
            // what makes the calibration "apply live" without a restart.
            engine.SetVadThreshold(static_cast<float>(config.VadThreshold()));
            // P1-8 (FR-16, UP-N10): apply the hotkey binding immediately -
            // the X11 backend re-grabs on its next loop pass and the evdev
            // backend swaps its tracker bindings under its own lock, so a
            // changed hotkey takes effect without a restart. Issue #81: the
            // step lives in ApplyHotkeyBindings so a learned chord (which
            // never passes through here) is applied the same way.
            if (hotkey != nullptr) {
                ApplyHotkeyBindings(*hotkey, config);
            } else {
                // R13-1: a daemon started before the graphical session
                // (systemd unit race) used to keep its null hotkey forever.
                // Retry the exact startup construction - the factory
                // re-probes the session and applies the same caps and
                // enable conditions, and it starts the listener itself.
                // Another miss stays silent here (the factory logs its
                // own reasons).
                hotkey = lwf::linuxplatform::CreateHotkeyListener(config.Store());
                if (hotkey != nullptr) {
                    notifier.Notify("Dictation daemon",
                                    "hotkey now available - press it and speak", 3000,
                                    LinuxNotifier::Urgency::Low);
                }
            }
            // Reload dictionary enforcement and snippets by swapping
            // immutable snapshots. TextPipeline atomically acquires a shared
            // snapshot at the start of each utterance, so an in-flight
            // dictation may finish on the previous data but never races a
            // mutation of PersonalDictionary or SnippetStore.
            auto refreshed_dictionary = std::make_shared<PersonalDictionary>();
            if (!refreshed_dictionary->Load(data_dir + "/dictionary.json")) {
                lwf::Log::Warning("dictionary reload: no usable dictionary; "
                                  "the empty dictionary is now active");
            }
            pipeline.SetDictionary(refreshed_dictionary);

            auto refreshed_snippets = std::make_shared<SnippetStore>();
            if (!refreshed_snippets->Load(data_dir + "/snippets.json")) {
                refreshed_snippets->SetEntries({});
                lwf::Log::Warning("snippet reload: no usable snippets; "
                                  "the empty snippet set is now active");
            }
            refreshed_snippets->SetMode(config.Store().GetString("snippet_mode"));
            pipeline.SetSnippets(refreshed_snippets);
            // The schema-derived reload-scope line below names config keys
            // only; the dictionary.json / snippets.json content is not a key,
            // so the snapshot swap gets its own line (same reason as the
            // prompt-prefix line in the full-build block below).
            lwf::Log::Info("dictionary and snippets reloaded");
#ifdef LWF_BUILD_FULL
            // The local provider's prompt prefix is separately protected by
            // its mutex; feed it the same new dictionary snapshot. Cloud
            // provider keyterms are captured at startup and remain restart-only.
            if (local_stt) {
                local_stt->SetPromptPrefix(DictionaryPromptPrefix(*refreshed_dictionary));
                // The old reload-scope literal also named "dictionary prompt
                // prefix" as live; the schema-derived line below cannot (it is
                // not a key), hence this separate line. The prefix is pushed
                // from the snapshot even when the load above warned: the
                // corrupt / unsupported cases already warn from inside Load
                // and the reload logs the empty dictionary, so an unreadable
                // file clears the prefix rather than leaving a stale glossary.
                lwf::Log::Info("dictionary prompt prefix refreshed");
            }
#endif
            // Honest scope (FR-16): what a reload does and does NOT touch -
            // derived, not hand-written (issue #141). The schema's hot_apply
            // flag carries the Linux reload truth (kink 3, 2026-12-19): every
            // key the reload block above pushes into the running objects is
            // hot_apply=true, and the TUI labels + MarkSaved's restart list
            // read the same flag (SettingsMenuModel::LinuxKeyAppliesOnReload).
            // FormatReloadScope partitions the schema keys by that flag, so
            // these lines cannot drift from the block above again - the way
            // the old literal did (pre-roll listed restart-only, history folded
            // into a restart-only wildcard). The privacy switches are live
            // since #141: history_enabled through HistoryStore::SetEnabled,
            // and preroll_enabled / preroll_ms through the SetSettings push,
            // which refreshes exactly those fields plus dictation_enabled on
            // the startup snapshot - every other EngineSettings field keeps
            // its startup value until a restart. Info names the live keys and
            // only counts the restart-only keys: listing all of them made a
            // ~1.2 KB line that also named Windows-only keys (hotkey_code,
            // mini_x, ...) a Linux restart never reads either; the full list
            // rides at Debug. Three live effects are not config keys and so
            // are not named by the line: the hotkey bindings (reloaded above),
            // the dictionary.json / snippets.json snapshots (swapped and logged
            // above) and, in full builds, the dictionary.json prompt prefix
            // (logged above as well).
            if (!reload_corrupt) {
                std::vector<std::string> reloaded_keys;
                for (const SettingsStore::SchemaEntry& entry : SettingsStore::Schema()) {
                    reloaded_keys.emplace_back(entry.key);
                }
                const lwf::linuxplatform::ReloadScope scope =
                    lwf::linuxplatform::FormatReloadScope(reloaded_keys, config.Store());
                lwf::Log::Info(scope.InfoLine());
                lwf::Log::Debug(scope.DebugLine());
            }
            if (lwf::linuxplatform::ExecutableReplacedOnDisk()) {
                lwf::Log::Warning(lwf::linuxplatform::UpgradeRestartNotice());
            }
        }

        EngineEvent event;
        if (hotkey != nullptr) {
            while (hotkey->PollEvent(event)) {
                if (linux_sleep_ctrl.IsSleepingOrWaking()) {
                    if (lwf::IsSessionStartingEvent(event.type)) {
                        linux_wake_if_sleeping();
                    }
                    continue;
                }
                // Issue #19: every hotkey event reaches the engine - its own
                // dictation_enabled gate drops the session-starting events
                // while paused, while release and cancel always pass through
                // (the old loop-side gate dropped the release too, so a pause
                // mid-recording kept the mic hot until max_recording_ms).
                engine.PostEvent(event.type);
            }
        }

        // P2-7: socket commands join the same engine event stream the
        // hotkey feeds - posted from THIS thread, so the engine sees them
        // in order and nothing new needs to be thread-safe.
        lwf::cli::trigger::Command trigger_command;
        if (trigger_server.PollCommand(trigger_command)) {
            const State state = fsm.GetCurrentState();
            switch (trigger_command) {
                case lwf::cli::trigger::Command::Toggle:
                    if (linux_wake_if_sleeping()) {
                        break;
                    }
                    // Issue #28: Toggle is the engine's own hands-free
                    // start/stop event - the same one the hotkey tracker
                    // posts for a hands-free binding. The old
                    // PttPress/PttRelease pair left hands_free_ false, so
                    // the hands-free silence auto-stop never fired while
                    // the log claimed a hands-free capture, and a second
                    // toggle behaved like a push-to-talk release. Post
                    // Toggle and let the engine dispatch on its state: IDLE
                    // starts hands-free, CAPTURING stops and transcribes,
                    // ARMED stops with the honest pre-speech discard.
                    //
                    // R16-1/issue #19: the trigger path posts ungated - the
                    // engine's dictation_enabled gate is the single
                    // authority and drops the Toggle itself while paused.
                    engine.PostEvent(EngineEventType::Toggle);
                    if (state == State::IDLE) {
                        lwf::Log::Info("trigger: toggle -> start hands-free capture");
                    } else if (state == State::CAPTURING || state == State::ARMED) {
                        lwf::Log::Info("trigger: toggle -> stop hands-free capture");
                    } else {
                        lwf::Log::Info("trigger: toggle ignored (engine busy)");
                    }
                    break;
                case lwf::cli::trigger::Command::Cancel:
                    // Cancel stays ungated (R16-1): it can only stop a
                    // capture in flight, never start one.
                    engine.PostEvent(EngineEventType::Cancel);
                    lwf::Log::Info("trigger: cancel");
                    break;
                case lwf::cli::trigger::Command::PasteLast:
                    // Issue #19: gated inside the engine like every other
                    // session-starting event - a paused daemon must not inject.
                    engine.PostEvent(EngineEventType::PasteLast);
                    lwf::Log::Info("trigger: paste-last");
                    break;
                case lwf::cli::trigger::Command::Retry:
                    if (linux_wake_if_sleeping()) {
                        break;
                    }
                    // Issue #53: recover the last failed dictation without
                    // speaking again - the engine re-runs the held clip
                    // through the CURRENT router, so a provider switch made
                    // since the failure applies at retry time. Gated inside
                    // the engine like PasteLast (a paused daemon must not
                    // inject); with no clip held the engine answers with an
                    // honest "nothing to retry" status.
                    engine.PostEvent(EngineEventType::Retry);
                    lwf::Log::Info("trigger: retry");
                    break;
                case lwf::cli::trigger::Command::LearnHotkey:
                    // Issue #81: the TUI cannot grab the keyboard itself -
                    // the daemon's X11 listener learns the chord on its
                    // worker; the loop takes the result below and the TUI
                    // reads it from the status file.
                    if (hotkey != nullptr) {
                        RequestHotkeyLearn(hotkey.get(), learn_status_path, learn_session);
                    } else {
                        lwf::Log::Warning(
                            "hotkey learn mode requested with no hotkey backend; ignored");
                        PublishLearnStatus(learn_status_path,
                                           {lwf::linuxplatform::SteadyNowMs(),
                                            lwf::linuxplatform::LearnOutcome::Ignored,
                                            "the daemon has no hotkey backend"});
                    }
                    break;
                case lwf::cli::trigger::Command::Ping:
                    // Answered immediately by trigger::Server::PollCommand;
                    // never queued onto the engine event stream.
                    break;
                case lwf::cli::trigger::Command::Restart:
                    lwf::Log::Info("trigger: restart requested");
                    restart_requested = true;
                    g_quit_requested = 1;
                    break;
                case lwf::cli::trigger::Command::Sleep:
                    lwf::Log::Info("trigger: sleep requested");
                    linux_enter_sleep();
                    break;
                case lwf::cli::trigger::Command::Quit:
                    lwf::Log::Info("trigger: quit requested");
                    g_quit_requested = 1;
                    break;
            }
        }
        // Issue #81: a chord captured in learn mode (requested above, or by
        // `--trigger learn-hotkey`) is saved as hotkey_ptt and applied like a
        // reload on this thread, in loop order; the same pass publishes the
        // session's outcome for the TUI.
        if (hotkey != nullptr) {
            TakeLearnedHotkey(*hotkey, config, learn_session, learn_status_path);
        }

        // Issue #84: drain tray menu actions on the daemon thread so pause/
        // resume shares the exact engine.SetSettings authority as SIGHUP.
        lwf::linuxtray::LinuxTrayAction tray_action = lwf::linuxtray::LinuxTrayAction::None;
        while (tray.PollAction(tray_action)) {
            switch (tray_action) {
                case lwf::linuxtray::LinuxTrayAction::TogglePause: {
                    const bool next_enabled = !settings.dictation_enabled;
                    config.Store().SetBool("dictation_enabled", next_enabled);
                    if (!config.Save()) {
                        lwf::Log::Warning("tray: failed to save config after pause toggle");
                    }
                    settings.dictation_enabled = next_enabled;
                    engine.SetSettings(settings);
                    lwf::Log::Info(next_enabled ? "tray: dictation resumed"
                                                : "tray: dictation paused");
                    break;
                }
                case lwf::linuxtray::LinuxTrayAction::OpenSettings: {
                    // Launch the TUI in a terminal emulator using a double-fork
                    // so the grandchild is reparented to init and never leaves a
                    // zombie process when closed; reap the immediate child now.
                    const auto spawn_detached = [](const char* term) {
                        std::string self_exe = "local-wisper-flow";
                        char exe_buf[4096];
                        const ssize_t exe_len =
                            ::readlink("/proc/self/exe", exe_buf, sizeof(exe_buf) - 1);
                        if (exe_len > 0 && static_cast<size_t>(exe_len) < sizeof(exe_buf) - 1) {
                            exe_buf[exe_len] = '\0';
                            self_exe.assign(exe_buf, static_cast<size_t>(exe_len));
                        }
                        const pid_t pid = ::fork();
                        if (pid < 0) {
                            return false;
                        }
                        if (pid == 0) {
                            const pid_t grand = ::fork();
                            if (grand == 0) {
                                (void)::setsid();
                                ::execlp(term, term, "-e", self_exe.c_str(), nullptr);
                                ::_exit(127);
                            }
                            ::_exit(grand < 0 ? 1 : 0);
                        }
                        int status = 0;
                        ::waitpid(pid, &status, 0);
                        return WIFEXITED(status) && WEXITSTATUS(status) == 0;
                    };
                    const char* terminal = std::getenv("TERMINAL");
                    const char* chosen = nullptr;
                    if (terminal != nullptr && terminal[0] != '\0' &&
                        lwf::process::Exists(terminal)) {
                        chosen = terminal;
                    } else if (lwf::process::Exists("x-terminal-emulator")) {
                        chosen = "x-terminal-emulator";
                    }
                    if (chosen != nullptr) {
                        if (spawn_detached(chosen)) {
                            lwf::Log::Info(std::string("tray: launched settings UI via ") + chosen);
                        } else {
                            lwf::Log::Warning(std::string("tray: failed to launch settings UI via ") +
                                              chosen);
                        }
                    } else {
                        notifier.Notify("Local WisperFlow",
                                        "run 'local-wisper-flow' in a terminal to open settings",
                                        4000, LinuxNotifier::Urgency::Low);
                        lwf::Log::Info("tray: open settings requested (no terminal found)");
                    }
                    break;
                }
                case lwf::linuxtray::LinuxTrayAction::Sleep:
                    lwf::Log::Info("tray: sleep requested");
                    linux_enter_sleep();
                    break;
                case lwf::linuxtray::LinuxTrayAction::Restart:
                    lwf::Log::Info("tray: restart requested");
                    restart_requested = true;
                    g_quit_requested = 1;
                    break;
                case lwf::linuxtray::LinuxTrayAction::Quit:
                    lwf::Log::Info("tray: quit requested");
                    g_quit_requested = 1;
                    break;
                case lwf::linuxtray::LinuxTrayAction::None:
                    break;
            }
        }

        const State state = fsm.GetCurrentState();
        if (hotkey != nullptr) {
            // Issue #105: same fix on the live-daemon path - ARMED is
            // armed (see the FSM note above).
            hotkey->SetCancelArmed(state == State::ARMED || state == State::CAPTURING ||
                                   state == State::TRANSCRIBING);
        }
        if (state == State::CAPTURING && previous_state != State::CAPTURING) {
            // Start cue: at most one per 2 s (P1-13, spec 3.6).
            notifier.NotifyStartCue("Listening...", "release the hotkey to transcribe", 2000,
                                    LinuxNotifier::Urgency::Low);
            bridge.ClearTrayError();
        }
        const DaemonBridge::TrayErrorState tray_err = bridge.GetTrayError();
        const lwf::SleepState sleep_state = linux_sleep_ctrl.State();
        const bool is_sleeping =
            sleep_state == lwf::SleepState::Sleeping || sleep_state == lwf::SleepState::Waking;
        const lwf::linuxtray::LinuxTrayState tray_state =
            lwf::linuxtray::MapFsmStateToTrayState(state, settings.dictation_enabled,
                                                   tray_err.has_error, is_sleeping);
        const std::string tray_detail =
            tray_err.has_error
                ? tray_err.detail
                : (sleep_state == lwf::SleepState::Waking
                       ? "Waking up - loading models..."
                       : std::string());
        tray.UpdateState(tray_state, settings.dictation_enabled, tray_detail);
        previous_state = state;

        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    if (linux_wake_thread.joinable()) {
        linux_wake_thread.join();
    }
    engine.Stop();
#ifdef LWF_BUILD_FULL
    // The engine worker is joined above, so no Play can race this; join
    // the tone player's worker before the remaining teardown (mirrors the
    // Windows loop; the ~TonePlayer fallback does the same).
    if (tone_player != nullptr) {
        tone_player->Shutdown();
    }
#endif
    // R06-1 (defense in depth): the engine worker is joined above, so
    // nothing can restart the device - stop audio explicitly before the
    // engine object is torn down. The engine is declared after audio, so
    // ~DictationEngine runs first; a capture still running must not feed
    // chunks into a dying engine. Stop() is part of the IAudioCapture
    // contract (the light build's NullAudioCapture::Stop is a no-op), so
    // this holds in every build. CL-A's engine-dtor fix is the primary
    // guard.
    try {
        audio_ref.Stop();
    } catch (const std::exception& e) {
        lwf::Log::Warning(std::string("audio stop on shutdown failed: ") + e.what());
    }
    if (hotkey != nullptr) {
        hotkey->Stop();
    }
    tray.Stop();
    trigger_server.Stop();
    lwf::Log::Info("shutdown complete");

    if (restart_requested) {
        if (lwf::linuxplatform::IsSystemdManaged(std::getenv("INVOCATION_ID"))) {
            instance.reset();
            lwf::Log::Info(
                "restarting daemon via systemd (exit " +
                std::to_string(lwf::linuxplatform::kSystemdRestartExitCode) + ")");
            return lwf::linuxplatform::kSystemdRestartExitCode;
        }
        char exe_buf[4096];
        const ssize_t exe_len = ::readlink("/proc/self/exe", exe_buf, sizeof(exe_buf) - 1);
        std::string raw_exe;
        if (exe_len > 0 && static_cast<size_t>(exe_len) < sizeof(exe_buf) - 1) {
            exe_buf[exe_len] = '\0';
            raw_exe.assign(exe_buf, static_cast<size_t>(exe_len));
        }
        const std::string exe_path = lwf::linuxplatform::ResolveRestartExecutable(raw_exe);
        const std::vector<std::string> argv_storage =
            lwf::linuxplatform::BuildDaemonRestartArgv(exe_path);
        if (argv_storage.empty()) {
            lwf::Log::Error("restart failed: could not resolve /proc/self/exe");
            return 1;
        }
        std::vector<char*> exec_argv;
        exec_argv.reserve(argv_storage.size() + 1);
        for (const std::string& arg : argv_storage) {
            exec_argv.push_back(const_cast<char*>(arg.c_str()));
        }
        exec_argv.push_back(nullptr);
        // Release the single-instance lock only after all daemon resources
        // have stopped and immediately before execv replaces this image.
        instance.reset();
        lwf::Log::Info("restarting standalone daemon via execv: " + exe_path);
        ::execv(exe_path.c_str(), exec_argv.data());
        lwf::Log::Error(std::string("restart execv failed for ") + exe_path + ": " +
                        std::strerror(errno));
        return 1;
    }
    return 0;
}

int RunInteractive() {
    const std::string data_dir = GetDataDir();
    lwf::Log::Init(data_dir + "/logs");
    ConfigManager config(ConfigPath(data_dir));
    ApplyTranscriptLogSettings(config);

#ifdef LWF_HAVE_CURSES
    if (::isatty(STDIN_FILENO)) {
        // W08-5: isatty alone is not a terminal-capability check.
        // TERM=dumb makes initscr() start a degenerate no-addressing UI
        // and an unset/unknown TERM dies inside ncurses' own error path
        // with no app guidance. Refuse those TERMs with an actionable
        // message instead (same honesty as the no-tty branch below).
        const char* term = std::getenv("TERM");
        const std::string term_value = term != nullptr ? term : "";
        const bool term_unusable =
            term == nullptr || term_value == "dumb" || term_value.rfind("unknown", 0) == 0;
        if (term_unusable) {
            std::cerr << "no usable terminal for the settings TUI: TERM="
                      << (term != nullptr ? term_value : std::string("(unset)"))
                      << " - ncurses cannot run on it\n"
                      << "run from a real terminal, or force a capable one: "
                         "TERM=xterm-256color local-wisper-flow\n"
                      << "without the TUI: local-wisper-flow status (one-screen "
                         "summary), or edit "
                      << ConfigPath(data_dir) << " directly" << std::endl;
            return 2;
        }
        // Issue #54: the stats path feeds the TUI status overlay's
        // "STT engine" row (the daemon's persisted last-engine record).
        TuiApp app(config, data_dir + "/logs/lwf.log", data_dir + "/stats.json");
        app.SetRestartFn([]() -> std::pair<bool, std::string> {
            const lwf::linuxplatform::RestartResult res =
                lwf::linuxplatform::RequestDaemonRestartLive();
            return {res.ok, res.detail};
        });
        return app.Run();
    }
    PrintBanner(config);
    std::cout << "(no terminal: run with --daemon for the background service)" << std::endl;
    return 0;
#else
    PrintBanner(config);
    std::cout << "(built without ncurses: edit " << ConfigPath(data_dir)
              << " directly; install libncurses-dev and rebuild for the TUI)"
              << std::endl;
    return 0;
#endif
}

}  // namespace

int main(int argc, char** argv) {
    // P1-9 (audit M5): everything the daemon creates under the user's data
    // dir - history with transcripts, logs, config, crash reports - is
    // private. umask(077) makes every created file 0600 and dir 0700 no
    // matter what umask the launcher (autostart, systemd --user, a shell)
    // brought; the writers additionally chmod explicitly so pre-existing
    // files from a more permissive run are tightened too. First statement:
    // before any data-dir or file creation in any mode.
    ::umask(077);
    try {
        // P2 command surface (spec 3.2): subcommands first; the legacy
        // flags (--daemon/--smoke/--version/--help/--trigger) follow.
        if (argc >= 2) {
            const std::string first = argv[1];
            if (first == "doctor") {
                const std::vector<std::string> args(argv + 2, argv + argc);
                const lwf::cli::DoctorArgs parsed = lwf::cli::ParseDoctorArgs(args);
                if (!parsed.error.empty()) {
                    std::cerr << parsed.error << std::endl;
                    return 2;
                }
                return lwf::cli::DoctorMain(parsed);
            }
            if (first == "status") {
                return lwf::cli::StatusMain();
            }
            if (first == "stt") {
                const std::string action = argc >= 3 ? argv[2] : "";
                if (action == "list") {
                    return lwf::cli::stt::SttListMain();
                }
                if (action == "set") {
                    const std::vector<std::string> args(argv + 3, argv + argc);
                    return lwf::cli::stt::SttSetMain(args);
                }
                if (action == "test") {
                    return lwf::cli::SttTestMain();
                }
                std::cerr << "usage: local-wisper-flow stt list | stt set [--accept-consent] "
                             "PROVIDER | stt test\n"
                             "  list: list speech providers, env var status, and consent\n"
                             "  set:  switch stt_provider (local, gnani, elevenlabs, muse)\n"
                             "  test: check the configured cloud provider (consent, key, "
                             "connectivity)\n";
                return 2;
            }
            if (first == "restart") {
                const lwf::linuxplatform::RestartResult res =
                    lwf::linuxplatform::RequestDaemonRestartLive();
                std::cout << res.detail << std::endl;
                return res.ok ? 0 : 1;
            }
            if (first == "report") {
                // W08-3: delegate to ParseReportArgs - the local loop used
                // to silently drop `--out=FILE` (only the exact token "--out"
                // matched) and stray positionals, so the report went to the
                // default path with exit 0. The helper accepts both spellings,
                // keeps last-wins for repeated --out, and fills .error with a
                // usage line for anything unexpected (R16-3's trailing --out
                // included) - the caller prints it and exits 2.
                const std::vector<std::string> args(argv + 2, argv + argc);
                const lwf::cli::ReportArgs parsed = lwf::cli::ParseReportArgs(args);
                if (!parsed.error.empty()) {
                    std::cerr << parsed.error << std::endl;
                    return 2;
                }
                return lwf::cli::ReportMain(parsed.out_path);
            }
            if (first == "setup") {
                return lwf::cli::setup::SetupMain();
            }
            // Issue #49: one-click VAD / noise-floor calibration - records a
            // silence + a speech segment through the configured mic, writes
            // the suggested vad_threshold and SIGHUPs the daemon so it
            // applies live.
            if (first == "calibrate") {
                return lwf::cli::calibrate::CalibrateMain();
            }
            if (first == "model") {
                // R16-4: a bare `model` used to fall into the flag loop and
                // die as "unknown flag: model"; route it to the usage error.
                const std::string action = argc >= 3 ? argv[2] : "";
                if (action == "list") {
                    return lwf::cli::model::ListMain();
                }
                if (action == "install" && argc >= 3) {
                    // W08-4: delegate to ParseInstallArgs so --yes works in
                    // any position. The old loop scanned argv[4..] while the
                    // NAME was taken positionally at argv[3], so
                    // `model install --yes NAME` arrived as name="--yes" and
                    // died as "unknown model: --yes". Bare `model install`
                    // (argc == 3) now reaches the helper too and prints its
                    // usage instead of the generic one below.
                    const std::vector<std::string> args(argv + 3, argv + argc);
                    const lwf::cli::model::ParsedInstall parsed =
                        lwf::cli::model::ParseInstallArgs(args);
                    if (!parsed.error.empty()) {
                        std::cerr << parsed.error << std::endl;
                        return 2;
                    }
                    return lwf::cli::model::InstallMain(parsed.name, parsed.assume_yes);
                }
                if (action == "remove" && argc >= 4) {
                    return lwf::cli::model::RemoveMain(argv[3]);
                }
                std::cerr << "usage: local-wisper-flow model install [--yes] NAME"
                          << " | model list | model remove NAME" << std::endl;
                return 2;
            }
            if (first == "dictionary" || first == "snippet" || first == "history") {
                // Issue #86: the CLI front for the three text stores - no
                // more hand-editing JSON. The library layer (LibraryCommand)
                // owns arity, output lines and exit codes; the glue only
                // resolves the data-dir paths, prints and propagates. The
                // history construction mirrors the daemon's (compaction
                // parity); the history_enabled flag is NOT consulted - it
                // gates recording in the daemon, not reading here.
                const std::string action = argc >= 3 ? argv[2] : "";
                const std::vector<std::string> args(argv + 3, argv + argc);
                const std::string data_dir = GetDataDir();
                lwf::cli::library::CommandResult result;
                if (first == "dictionary") {
                    result = lwf::cli::library::Dictionary(data_dir + "/dictionary.json",
                                                          action, args);
                } else if (first == "snippet") {
                    result = lwf::cli::library::Snippets(data_dir + "/snippets.json",
                                                        action, args);
                } else {
                    // The daemon's own construction (RunDaemon reads the
                    // same two keys through ConfigPath) so compaction
                    // behavior is identical.
                    ConfigManager config(ConfigPath(data_dir));
                    result = lwf::cli::library::History(
                        data_dir + "/history.jsonl",
                        config.Store().GetInt("history_max_entries"),
                        config.Store().GetInt("history_max_age_days"), action, args);
                }
                for (const std::string& line : result.lines) {
                    std::cout << line << "\n";
                }
                return result.exit_code;
            }
            if (first == "autostart") {
                const std::string action = argc >= 3 ? argv[2] : "status";
                // W08-8/U5: only Kind::Ok exits 0. NotSupported used to
                // exit 0 too, so `autostart enable && ...` saw success for a
                // partially-completed enablement (unit written, systemctl
                // missing) that Autostart's own detail string described as
                // incomplete. The detail still carries the nuance; the exit
                // code now carries the outcome.
                if (action == "enable") {
                    const lwf::cli::autostart::Result r = lwf::cli::autostart::Enable("");
                    std::cout << r.detail << std::endl;
                    return r.kind == lwf::cli::autostart::Kind::Ok ? 0 : 1;
                }
                if (action == "disable") {
                    const lwf::cli::autostart::Result r = lwf::cli::autostart::Disable();
                    std::cout << r.detail << std::endl;
                    return r.kind == lwf::cli::autostart::Kind::Ok ? 0 : 1;
                }
                if (action == "status") {
                    const lwf::cli::autostart::Result r = lwf::cli::autostart::Status();
                    std::cout << r.detail << std::endl;
                    return r.kind == lwf::cli::autostart::Kind::Ok ? 0 : 1;
                }
                std::cerr << "usage: local-wisper-flow autostart enable|disable|status"
                          << std::endl;
                return 2;
            }
        }
        bool daemon = false;
        bool smoke = false;
        for (int i = 1; i < argc; ++i) {
            const std::string flag = argv[i];
            if (flag == "--daemon") {
                daemon = true;
            } else if (flag == "--smoke") {
                smoke = true;
            } else if (flag == "--sleep") {
                const lwf::cli::trigger::ClientResult result =
                    lwf::cli::trigger::Send(lwf::cli::trigger::Command::Sleep, 5000);
                std::cout << result.response << std::endl;
                return result.ok ? 0 : 1;
            } else if (flag == "--quit") {
                const lwf::cli::trigger::ClientResult result =
                    lwf::cli::trigger::Send(lwf::cli::trigger::Command::Quit, 5000);
                if (result.ok) {
                    std::cout << result.response << std::endl;
                    return 0;
                }
                const int pid = lwf::linuxplatform::ReadDaemonPid();
                if (pid > 0 && ::kill(pid, SIGTERM) == 0) {
                    std::cout << "ok: daemon stopped (SIGTERM)" << std::endl;
                    return 0;
                }
                std::cerr << (result.response.empty() ? "no running daemon found"
                                                      : result.response)
                          << std::endl;
                return 1;
            } else if (flag == "--trigger") {
                // P2-7 (FR-05 fallback 3): send a command to the running
                // daemon over its $XDG_RUNTIME_DIR socket.
                if (i + 1 >= argc) {
                    // R16-4: a valueless --trigger used to fall through to
                    // the unknown-flag message; name the real problem.
                    std::cerr << "usage: local-wisper-flow --trigger "
                                 "toggle|cancel|paste-last|retry|learn-hotkey|restart|sleep|quit"
                              << std::endl;
                    return 2;
                }
                const auto command = lwf::cli::trigger::ParseCommand(argv[i + 1]);
                ++i;
                if (!command.has_value()) {
                    std::cerr << "usage: local-wisper-flow --trigger "
                                 "toggle|cancel|paste-last|retry|learn-hotkey|restart|sleep|quit"
                              << std::endl;
                    return 2;
                }
                const lwf::cli::trigger::ClientResult result =
                    lwf::cli::trigger::Send(*command, 5000);
                std::cout << result.response << std::endl;
                return result.ok ? 0 : 1;
            } else if (flag == "--help" || flag == "-h") {
                std::cout
                    << "Local WisperFlow (Linux)\n"
                    << "  (no flags)   interactive settings TUI (ncurses)\n"
                    << "  --daemon     background service: hotkey -> dictate -> inject\n"
                    << "  --smoke      print the build banner and exit 0\n"
                    << "  --version    print the version\n"
                    << "  --sleep      unload all models in the running daemon (hotkey wakes them)\n  --quit       shut down the running daemon completely\n  --trigger toggle|cancel|paste-last|retry|learn-hotkey|restart|sleep|quit\n"
                    << "               send a command to the running daemon (FR-05 fallback\n"
                    << "               - retry recovers the last failed dictation, #53;\n"
                    << "               learn-hotkey starts X11 learn mode: press the new\n"
                    << "               chord within 10 s, it is saved as hotkey_ptt, #81)\n"
                    << "  setup        guided first run (session, key, model, mic, autostart)\n"
                    << "  calibrate    one-click VAD + noise-floor calibration (writes\n"
                    << "               vad_threshold, applies live via SIGHUP)\n"
                    << "  doctor [--e2e]\n"
                    << "               check setup + behavioral probes (optional guided E2E dictation)\n"
                    << "  status       one-screen summary: daemon, backend, today's counters\n"
                    << "  stt list | set [--accept-consent] PROVIDER | test\n"
                    << "               list, switch, or test speech providers (local, gnani,\n"
                    << "               elevenlabs, muse)\n"
                    << "  restart      restart the running daemon (systemd or standalone)\n"
                    << "  report [--out FILE]\n"
                    << "               redacted local report for a maintainer\n"
                    << "  model install [--yes] NAME | list | remove NAME\n"
                    << "               speech model management (pinned URLs, sha256-verified)\n"
                    << "  autostart enable|disable|status\n"
                    << "               systemd --user unit for the daemon";
                std::cout << std::endl;
                return 0;
            } else if (flag == "--version") {
                std::cout << lwf::AppVersion() << std::endl;
                return 0;
            } else {
                std::cerr << "unknown flag: " << flag << " (try --help)" << std::endl;
                return 2;
            }
        }
        if (daemon) {
            return RunDaemon();
        }
        if (smoke) {
            ConfigManager config(ConfigPath(GetDataDir()));
            PrintBanner(config);
            return 0;
        }
        return RunInteractive();
    } catch (const std::exception& e) {
        lwf::Log::Error(std::string("fatal: ") + e.what());
        std::cerr << "Fatal: " << e.what() << std::endl;
        return 1;
    }
}

#endif
