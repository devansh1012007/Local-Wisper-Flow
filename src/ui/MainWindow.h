#pragma once

#include "core/DictationFSM.h"
#include "stt/cloud/ProviderLanguages.h"

#include <functional>
#include <future>
#include <array>
#include <map>
#include <memory>
#include <string>
#include <vector>

struct GLFWwindow;
struct ImGuiContext;

// #26 (mic recovery): the full window only renders the audio level, so it
// takes the interface - a degraded startup (no microphone) hands it the
// null-capture placeholder instead of a MiniaudioCapture.
class IAudioCapture;
class MicPreview;
class MiniaudioCapture;
class SettingsStore;
class UiBus;

// KINK-10 wiring (2026-12-28): the six ported studio pages (History,
// Insights, Dictionary, Snippets, Transforms, Profiles) are owned here
// and injected by main.cpp via the Set*Page() setters - the pre-2026-12-21
// injection shape, so the pages' store dependencies stay constructed in
// main.cpp next to the engine wiring that owns them. The three namespace
// blocks mirror the pages' headers (pages/insights/transforms).
namespace lwf::ui::pages {
class DictionaryPage;
class HistoryPage;
class ProfilesPage;
class SnippetsPage;
}  // namespace lwf::ui::pages
namespace lwf::ui::insights {
class InsightsPage;
}  // namespace lwf::ui::insights
namespace lwf::ui {
class TransformsPage;
}  // namespace lwf::ui

// The Full window: rail navigation plus pages (Home, History, Insights,
// Dictionary, Snippets, Transforms, Profiles, Speech, Cloud, Cleanup,
// Privacy, About, and the first-run Welcome). Owns its GLFW window and its
// Dear ImGui context (one context per OS window, docs/UI_AUDIT.md section 1).
//
// Closing the window hides it - the tray owns Quit. Settings changes apply
// live: every edit is written, saved and followed by an ApplySettings command
// on the UiBus; pages that need a restart show a banner. Visual spec:
// docs/design/mockup.html sections 3 and 5.
class MainWindow {
public:
    MainWindow(const DictationFSM& fsm, const IAudioCapture& audio,
               SettingsStore& settings, UiBus& bus);
    ~MainWindow();

    MainWindow(const MainWindow&) = delete;
    MainWindow& operator=(const MainWindow&) = delete;

    bool Init();
    void RunOnce(float delta_seconds);
    // Explicit teardown; also runs from the destructor. Destroys this
    // window's ImGui context, so call it before glfwTerminate.
    void Shutdown() noexcept;

    void SetVisible(bool visible);
    bool IsVisible() const;
    // True exactly once after the user closed the window via the title bar.
    bool TakeCloseRequest();

    // Fed from the main loop.
    void SetLastTranscript(const std::string& text);
    void SetDetectedHotkey(const std::string& chord);

    bool FirstRunNeeded() const;

    // KINK-10 wiring: page ownership is injected after construction (the
    // stores live in main.cpp; see the namespace comment above). An
    // uninjected page renders its honest "Not available yet." stub.
    void SetDictionaryPage(std::unique_ptr<lwf::ui::pages::DictionaryPage> page);
    void SetHistoryPage(std::unique_ptr<lwf::ui::pages::HistoryPage> page);
    void SetInsightsPage(std::unique_ptr<lwf::ui::insights::InsightsPage> page);
    void SetProfilesPage(std::unique_ptr<lwf::ui::pages::ProfilesPage> page);
    void SetSnippetsPage(std::unique_ptr<lwf::ui::pages::SnippetsPage> page);
    void SetTransformsPage(std::unique_ptr<lwf::ui::TransformsPage> page);

    // Provider-aware language discovery callback (queries active cloud STT
    // provider API on a background thread; local Whisper returns default).
    using LanguageFetchFn = std::function<lwf::stt::ProviderLanguageList(const std::string& provider)>;
    void SetLanguageFetchFn(LanguageFetchFn fn);

    // Sleep/unload models callback + state query (0=Awake, 1=Sleeping, 2=Waking).
    void SetSleepCallbacks(std::function<void()> on_sleep,
                           std::function<int()> state_provider);

    // Path to secrets.env for GUI API key management (PAR-01).
    void SetSecretsPath(std::string path);

    // Navigation seams: the tray's OpenHistory command (previously the
    // logs-folder stand-in) and HistoryPage's "retention" link.
    void OpenHistoryPage();
    void OpenPrivacyPage();

private:
    // GLFW trampoline: stores the new monitor scale; it is applied on the
    // next RunOnce with this window's ImGui context current.
    static void OnContentScale(GLFWwindow* window, float scale_x, float scale_y);

    void RenderPages(float scale);

    void DrawRail(float scale);
    void DrawPageChrome(const char* title, const char* subtitle, float scale);
    void DrawHomePage(float scale);
    void DrawHistoryPage(float scale);
    void DrawInsightsPage(float scale);
    void DrawDictionaryPage(float scale);
    void DrawSnippetsPage(float scale);
    void DrawTransformsPage(float scale);
    void DrawProfilesPage(float scale);
    void DrawSpeechPage(float scale);
    void DrawCloudPage(float scale);
    void DrawCleanupPage(float scale);
    void DrawPrivacyPage(float scale);
    void DrawAboutPage(float scale);
    void DrawWelcomePage(float scale);

    void BeginCard(const char* id, float width, float scale);
    void EndCard(float scale);
    bool ToggleRow(const char* label, bool value, const char* helper, float scale);
    void ApplyAndSave();
    void ShowSaved();
    void DrawRestartBanner(float scale);
    void DrawHotkeyChips(const std::string& chord, float scale);

    enum class Page {
        Welcome,
        Home,
        History,
        Insights,
        Dictionary,
        Snippets,
        Transforms,
        Profiles,
        Speech,
        Cloud,
        Cleanup,
        Privacy,
        About
    };

    const DictationFSM& fsm_;
    const IAudioCapture& audio_;
    SettingsStore& settings_;
    UiBus& bus_;

    // KINK-10 wiring: the injected pages (null until main.cpp sets them;
    // the Draw*Page wrappers render the honest stub in that state).
    std::unique_ptr<lwf::ui::pages::DictionaryPage> dictionary_page_;
    std::unique_ptr<lwf::ui::pages::HistoryPage> history_page_;
    std::unique_ptr<lwf::ui::insights::InsightsPage> insights_page_;
    std::unique_ptr<lwf::ui::pages::ProfilesPage> profiles_page_;
    std::unique_ptr<lwf::ui::pages::SnippetsPage> snippets_page_;
    std::unique_ptr<lwf::ui::TransformsPage> transforms_page_;

    GLFWwindow* window_ = nullptr;
    ImGuiContext* imgui_context_ = nullptr;
    bool shutdown_done_ = false;
    bool close_requested_ = false;

    Page page_ = Page::Home;
    int welcome_step_ = 1;
    // Issue #29: preview capture driving the welcome step-1 meter; null
    // whenever the step is not visible (started on entry, stopped on
    // leave/teardown - MicPreview's destructor stops it).
    std::unique_ptr<MicPreview> mic_preview_;
    // Issue #29 review: one-shot latch set when the preview capture's
    // construction/Start failed on this step entry, so the attempt is not
    // retried every frame (device enumeration + init at frame rate, log
    // spam). Re-armed when the step is left, so a re-entry attempts once.
    bool mic_preview_failed_ = false;
    bool restart_needed_ = false;
    float saved_until_ = -1.0f;
    double dpi_scale_ = 1.0;
    float pending_dpi_scale_ = 0.0f;  // deferred content-scale callback value

    std::string last_transcript_;
    std::string detected_hotkey_;
    std::string validation_error_;
    char model_path_buffer_[512] = {};
    // W05-10: true once the user has edited the model-path input (and the
    // edit has not been saved yet) - stops the buffer snapping back to the
    // stored path while a cleared/retyped field is in progress; cleared
    // again after a successful save so external changes land again.
    bool model_path_dirty_ = false;
    // Issue #107: lazy-cached capture device names for the Speech page mic
    // picker (enumerated once on first visit or when Refresh list is clicked).
    std::vector<std::string> capture_devices_;
    bool capture_devices_loaded_ = false;

    void EnsureProviderLanguagesLoaded(const std::string& provider, bool force_refresh);
    LanguageFetchFn language_fetch_fn_;
    std::string lang_loaded_provider_;
    lwf::stt::ProviderLanguageList lang_list_;
    bool lang_loading_ = false;
    std::future<lwf::stt::ProviderLanguageList> lang_future_;
    bool lang_custom_mode_ = false;
    char lang_custom_buf_[128] = {};
    std::function<void()> on_sleep_;
    std::function<int()> sleep_state_fn_;
    std::string secrets_path_;
    std::map<std::string, std::array<char, 256>> api_key_inputs_;
    std::string api_key_status_;
};
