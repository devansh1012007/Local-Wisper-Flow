#include "ui/MainWindow.h"

#include "audio/CaptureDevices.h"
#include "audio/MicPreview.h"
#include "audio/MiniaudioCapture.h"
#include "core/AppVersion.h"
#include "core/CloudKeyterms.h"
#include "core/IAudioCapture.h"
#include "core/Languages.h"
#include "core/Onboarding.h"
#include "core/SettingsStore.h"
#include "core/SettingsUiModel.h"
#include "core/UiBus.h"
#include "os/DataDir.h"
#include "os/LinuxCleanupPrompts.h"
#include "os/LinuxSecrets.h"
#include "os/FileDialogs.h"
#include "ui/pages/DictionaryPage.h"
#include "ui/pages/HistoryPage.h"
#include "ui/pages/InsightsPage.h"
#include "ui/pages/ProfilesPage.h"
#include "ui/pages/SnippetsPage.h"
#include "ui/pages/TransformsPage.h"
#include "ui/theme/ThemePalette.h"
#include "ui/theme/ThemeStyle.h"
#include "ui/widgets/Widgets.h"

// windows.h must precede <GL/gl.h> and <shellapi.h> (both rely on its
// types). The guards mirror the WIN32 files in src/os (see src/os/AppPaths.cpp);
// NOMINMAX is also defined project-wide on WIN32 by CMakeLists.txt.
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <GLFW/glfw3.h>
#include <imgui.h>
#include <backends/imgui_impl_glfw.h>
#include <backends/imgui_impl_opengl3.h>

#include <GL/gl.h>

#ifdef _WIN32
#include <shellapi.h>
#endif

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace metrics = lwf::ui::metrics;
using lwf::ui::Color;
using lwf::ui::Pack;

// Issue #29: the onboarding preview capture runs at the engine's capture
// geometry (kSampleRate = 16000, mono in main.cpp) so the meter shows the
// signal the way the engine will record it.
constexpr std::uint32_t kPreviewSampleRate = 16000;

std::vector<std::string> SplitChord(const std::string& chord) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    for (;;) {
        const std::size_t plus = chord.find('+', start);
        if (plus == std::string::npos) {
            parts.push_back(chord.substr(start));
            break;
        }
        parts.push_back(chord.substr(start, plus - start));
        start = plus + 1;
    }
    std::vector<std::string> cleaned;
    for (std::string part : parts) {
        const std::size_t first = part.find_first_not_of(" \t");
        const std::size_t last = part.find_last_not_of(" \t");
        if (first != std::string::npos) {
            cleaned.push_back(part.substr(first, last - first + 1));
        }
    }
    return cleaned;
}

bool ContainsCaseInsensitive(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) {
        return true;
    }
    auto lower = [](unsigned char c) { return static_cast<char>(std::tolower(c)); };
    std::string h;
    h.reserve(haystack.size());
    for (char c : haystack) {
        h.push_back(lower(static_cast<unsigned char>(c)));
    }
    std::string n;
    n.reserve(needle.size());
    for (char c : needle) {
        n.push_back(lower(static_cast<unsigned char>(c)));
    }
    return h.find(n) != std::string::npos;
}

std::string FormatFileSize(std::uintmax_t bytes) {
    char buf[64] = {};
    if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.2f GB",
                      static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
    } else if (bytes >= 1024ULL * 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.1f MB",
                      static_cast<double>(bytes) / (1024.0 * 1024.0));
    } else if (bytes >= 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(bytes) / 1024.0);
    } else {
        std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
    }
    return std::string(buf);
}

void DrawSectionTitle(const char* text) {
    ImGui::PushFont(nullptr, metrics::font_card_title_px);
    ImGui::TextUnformatted(text);
    ImGui::PopFont();
}

}  // namespace

MainWindow::MainWindow(const DictationFSM& fsm, const IAudioCapture& audio,
                       SettingsStore& settings, UiBus& bus)
    : fsm_(fsm), audio_(audio), settings_(settings), bus_(bus) {}

MainWindow::~MainWindow() {
    Shutdown();
}

// KINK-10 wiring: injected page ownership (the pages' stores live in
// main.cpp; an uninjected page draws its stub - see Draw*Page below).
void MainWindow::SetDictionaryPage(std::unique_ptr<lwf::ui::pages::DictionaryPage> page) {
    dictionary_page_ = std::move(page);
}

void MainWindow::SetHistoryPage(std::unique_ptr<lwf::ui::pages::HistoryPage> page) {
    history_page_ = std::move(page);
}

void MainWindow::SetInsightsPage(std::unique_ptr<lwf::ui::insights::InsightsPage> page) {
    insights_page_ = std::move(page);
}

void MainWindow::SetProfilesPage(std::unique_ptr<lwf::ui::pages::ProfilesPage> page) {
    profiles_page_ = std::move(page);
}

void MainWindow::SetSnippetsPage(std::unique_ptr<lwf::ui::pages::SnippetsPage> page) {
    snippets_page_ = std::move(page);
}

void MainWindow::SetTransformsPage(std::unique_ptr<lwf::ui::TransformsPage> page) {
    transforms_page_ = std::move(page);
}

// Navigation seams: a page link or the tray command needs to land on a
// specific page, so route it through the same state changes a rail click makes.
void MainWindow::OpenHistoryPage() {
    speech_validation_error_.clear();
    cleanup_validation_error_.clear();
    page_ = Page::History;
    SetVisible(true);
}

void MainWindow::OpenPrivacyPage() {
    speech_validation_error_.clear();
    cleanup_validation_error_.clear();
    page_ = Page::Privacy;
    SetVisible(true);
}

void MainWindow::RefreshTheme() {
    const std::string setting = settings_.GetString("theme");
    const lwf::ui::Palette& resolved =
        lwf::ui::ResolvePalette(setting, lwf::ui::IsSystemLightTheme());
    current_palette_ = &resolved;
    applied_theme_setting_ = setting;
    if (imgui_context_ != nullptr) {
        ImGui::SetCurrentContext(imgui_context_);
        lwf::ui::ApplyImGuiStyle(*current_palette_, static_cast<float>(dpi_scale_));
    }
}

bool MainWindow::Init() {
    if (!glfwInit()) {
        return false;
    }

    float scale_x = 1.0f;
    float scale_y = 1.0f;
    GLFWmonitor* const primary = glfwGetPrimaryMonitor();
    if (primary != nullptr) {
        glfwGetMonitorContentScale(primary, &scale_x, &scale_y);
    }
    dpi_scale_ = scale_x > 0.0f ? scale_x : 1.0;

    // Work area first, so the created window never exceeds the screen: an
    // oversized window gets clamped by the OS and the layout shrinks with it.
    int area_x = 0;
    int area_y = 0;
    int area_w = 1280;
    int area_h = 720;
    if (primary != nullptr) {
        glfwGetMonitorWorkarea(primary, &area_x, &area_y, &area_w, &area_h);
    }
    const int want_w = static_cast<int>(metrics::full_default_w * dpi_scale_);
    const int want_h = static_cast<int>(metrics::full_default_h * dpi_scale_);

    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    window_ = glfwCreateWindow(std::min(want_w, area_w), std::min(want_h, area_h),
                               "Local WisperFlow", nullptr, nullptr);
    if (window_ == nullptr) {
        return false;
    }
    glfwSetWindowSizeLimits(window_, static_cast<int>(metrics::full_min_w * dpi_scale_),
                            static_cast<int>(metrics::full_min_h * dpi_scale_), GLFW_DONT_CARE,
                            GLFW_DONT_CARE);

    // Center on the primary work area so the first open feels deliberate.
    int win_w = 0;
    int win_h = 0;
    glfwGetWindowSize(window_, &win_w, &win_h);
    glfwSetWindowPos(window_, area_x + (area_w - win_w) / 2, area_y + (area_h - win_h) / 2);

    // Follow monitor scale changes live (docking, display settings).
    glfwSetWindowUserPointer(window_, this);
    glfwSetWindowContentScaleCallback(window_, &MainWindow::OnContentScale);

    glfwMakeContextCurrent(window_);
    glfwSwapInterval(1);

    ImGui::CreateContext();
    imgui_context_ = ImGui::GetCurrentContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigWindowsMoveFromTitleBarOnly = true;
    // GUI-16: full keyboard navigation (Tab/Shift+Tab, Arrow keys, Enter/Space).
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    // GUI-15: crisp native TrueType font (Segoe UI -> Arial -> bitmap fallback).
    lwf::ui::LoadUiFont(io, metrics::font_body_px);

    ImGui_ImplGlfw_InitForOpenGL(window_, true);
    if (!ImGui_ImplOpenGL3_Init("#version 130")) {
        Shutdown();
        return false;
    }
    RefreshTheme();

    if (FirstRunNeeded()) {
        page_ = Page::Welcome;
        welcome_step_ = 1;
    }
    return true;
}

void MainWindow::Shutdown() noexcept {
    if (shutdown_done_) {
        return;
    }
    shutdown_done_ = true;
    if (lang_future_.valid()) {
        try {
            lang_future_.wait();
        } catch (...) {
            lang_loading_ = false;
        }
    }
    lang_loading_ = false;
    if (cloud_test_future_.valid()) {
        try {
            cloud_test_future_.wait();
        } catch (...) {
            cloud_testing_ = false;
        }
    }
    cloud_testing_ = false;
    speech_mic_test_active_ = false;
    mic_preview_.reset();
    if (imgui_context_ != nullptr) {
        ImGui::SetCurrentContext(imgui_context_);
        ImGui_ImplOpenGL3_Shutdown();
        ImGui_ImplGlfw_Shutdown();
        ImGui::DestroyContext(imgui_context_);
        imgui_context_ = nullptr;
    }
    if (window_ != nullptr) {
        glfwDestroyWindow(window_);
        window_ = nullptr;
    }
}

void MainWindow::SetVisible(bool visible) {
    if (window_ == nullptr) {
        return;
    }
    if (visible) {
        glfwShowWindow(window_);
    } else {
        mic_preview_.reset();
        mic_preview_failed_ = false;
        speech_mic_test_active_ = false;
        if (glfwGetWindowAttrib(window_, GLFW_VISIBLE)) {
            glfwHideWindow(window_);
        }
    }
}

bool MainWindow::IsVisible() const {
    return window_ != nullptr && glfwGetWindowAttrib(window_, GLFW_VISIBLE) != 0;
}

bool MainWindow::TakeCloseRequest() {
    const bool result = close_requested_;
    close_requested_ = false;
    return result;
}

void MainWindow::SetLastTranscript(const std::string& text) {
    last_transcript_ = text;
}

void MainWindow::SetDetectedHotkey(const std::string& chord) {
    detected_hotkey_ = chord;
}

void MainWindow::SetLanguageFetchFn(LanguageFetchFn fn) {
    language_fetch_fn_ = std::move(fn);
    lang_loaded_provider_.clear();
}

void MainWindow::SetSleepCallbacks(std::function<void()> on_sleep,
                                   std::function<int()> state_provider) {
    on_sleep_ = std::move(on_sleep);
    sleep_state_fn_ = std::move(state_provider);
}

void MainWindow::SetSecretsPath(std::string path) {
    secrets_path_ = std::move(path);
}

void MainWindow::SetDataDir(std::string data_dir) {
    data_dir_ = std::move(data_dir);
    prompts_loaded_ = false;
}

void MainWindow::EnsureProviderLanguagesLoaded(const std::string& provider, bool force_refresh) {
    if (lang_loading_ && lang_future_.valid()) {
        if (lang_future_.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
            try {
                lang_list_ = lang_future_.get();
            } catch (...) {
                lang_list_ = lwf::stt::FetchProviderLanguages(provider, "", nullptr);
            }
            lang_loading_ = false;
        }
    }
    const std::string norm = lwf::stt::NormalizeProviderName(provider);
    if (!lang_loading_ && (force_refresh || lang_loaded_provider_ != norm)) {
        lang_loaded_provider_ = norm;
        lang_custom_mode_ = false;
        if (norm == "local" || !language_fetch_fn_) {
            lang_list_ = lwf::stt::FetchProviderLanguages(norm, "", nullptr);
        } else {
            lang_loading_ = true;
            auto fn = language_fetch_fn_;
            lang_future_ = std::async(std::launch::async, [fn, norm]() {
                return fn(norm);
            });
        }
    }
}

bool MainWindow::FirstRunNeeded() const {
    return settings_.GetBool("first_run") || settings_.GetString("whisper_model_path").empty();
}

void MainWindow::OnContentScale(GLFWwindow* window, float scale_x, float) {
    if (MainWindow* self = static_cast<MainWindow*>(glfwGetWindowUserPointer(window))) {
        if (scale_x > 0.0f) {
            self->pending_dpi_scale_ = scale_x;
        }
    }
}

MainWindow::StatusDisplay MainWindow::ResolveStatus() const {
    const lwf::ui::Palette& pal = *current_palette_;
    const int sleep_state = sleep_state_fn_ ? sleep_state_fn_() : 0;
    const State fsm_state = fsm_.CurrentState();
    const bool enabled = settings_.GetBool("dictation_enabled");
    const std::string hotkey = settings_.GetString("hotkey_ptt");

    StatusDisplay out;
    out.color = pal.ok;
    if (sleep_state == 2) {
        out.word = "Waking up...";
        out.detail = "Reloading speech models into memory.";
        out.rail_hint = "Loading models...";
        out.color = pal.warn;
    } else if (sleep_state == 1) {
        out.word = "Sleeping";
        out.detail = "Models unloaded; press your hotkey to wake.";
        out.rail_hint = "Models unloaded; hotkey wakes.";
        out.color = pal.muted;
    } else if (!enabled) {
        out.word = "Paused";
        out.detail = "Dictation is off.";
        out.color = pal.muted;
    } else if (fsm_state == State::CAPTURING) {
        out.word = "Listening";
        out.detail = "Speak, then release.";
        out.color = pal.accent;
    } else if (fsm_state == State::TRANSCRIBING || fsm_state == State::POSTPROCESSING ||
               fsm_state == State::EMITTING) {
        out.word = "Thinking";
        out.detail = "Turning speech into text.";
        out.color = pal.text;
    } else if (hotkey.empty()) {
        out.word = "Ready";
        out.detail = "Set a hotkey to start.";
        out.color = pal.ok;
    } else {
        out.word = "Ready";
        out.detail = "Hold the hotkey to dictate.";
        out.color = pal.ok;
    }
    return out;
}

void MainWindow::HandleKeyboardShortcuts() {
    const ImGuiIO& io = ImGui::GetIO();
    if (!io.KeyCtrl || io.WantTextInput) {
        return;
    }
    static constexpr std::pair<ImGuiKey, Page> kShortcuts[] = {
        {ImGuiKey_1, Page::Home},
        {ImGuiKey_2, Page::History},
        {ImGuiKey_3, Page::Insights},
        {ImGuiKey_4, Page::Dictionary},
        {ImGuiKey_5, Page::Snippets},
        {ImGuiKey_6, Page::Transforms},
        {ImGuiKey_7, Page::Profiles},
        {ImGuiKey_8, Page::Speech},
        {ImGuiKey_9, Page::Cloud},
    };
    for (const auto& [key, target] : kShortcuts) {
        if (ImGui::IsKeyPressed(key, false)) {
            if (page_ != target) {
                speech_validation_error_.clear();
                cleanup_validation_error_.clear();
                page_ = target;
            }
            break;
        }
    }
}

void MainWindow::DrawAppearanceSelector(const char* combo_id) {
    struct ThemeOpt {
        const char* value;
        const char* label;
    };
    static constexpr ThemeOpt kThemes[] = {
        {"dark", "Dark"},
        {"light", "Light"},
        {"system", "System (follow Windows)"},
    };
    const std::string cur = settings_.GetString("theme");
    const char* preview = "Dark";
    for (const auto& t : kThemes) {
        if (cur == t.value) {
            preview = t.label;
            break;
        }
    }
    ImGui::TextUnformatted("Appearance");
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::BeginCombo(combo_id, preview)) {
        for (const auto& t : kThemes) {
            const bool selected = (cur == t.value) || (cur.empty() && std::string(t.value) == "dark");
            if (ImGui::Selectable(t.label, selected)) {
                settings_.SetString("theme", t.value);
                RefreshTheme();
                ApplyAndSave();
            }
            if (selected) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }
}

void MainWindow::DrawQuitConfirmModal() {
    if (quit_confirm_open_) {
        ImGui::OpenPopup("Quit Local WisperFlow?");
        quit_confirm_open_ = false;
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Quit Local WisperFlow?", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextWrapped(
            "Quitting stops background dictation and removes the system tray icon.");
        ImGui::Spacing();
        ImGui::Checkbox("Don't ask again this session", &quit_confirm_skip_session_);
        ImGui::Spacing();
        if (ImGui::Button("Quit", ImVec2(100.0f * static_cast<float>(dpi_scale_), 0.0f))) {
            ImGui::CloseCurrentPopup();
            bus_.PostCommand(UiCommandType::Quit);
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(100.0f * static_cast<float>(dpi_scale_), 0.0f))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

void MainWindow::RunOnce(float) {
    if (window_ == nullptr || imgui_context_ == nullptr) {
        return;
    }

    // Closing hides; the tray owns Quit.
    if (glfwWindowShouldClose(window_)) {
        glfwSetWindowShouldClose(window_, 0);
        mic_preview_.reset();
        mic_preview_failed_ = false;
        speech_mic_test_active_ = false;
        glfwHideWindow(window_);
        close_requested_ = true;
    }
    if (!glfwGetWindowAttrib(window_, GLFW_VISIBLE)) {
        return;
    }

    ImGui::SetCurrentContext(imgui_context_);
    glfwMakeContextCurrent(window_);

    // A monitor scale change lands here, where this window's ImGui context
    // is current. The style (and, through FontScaleMain, the dynamic font)
    // re-apply so text and controls keep filling the window instead of
    // rendering at the old scale.
    if (pending_dpi_scale_ > 0.0f) {
        dpi_scale_ = pending_dpi_scale_;
        pending_dpi_scale_ = 0.0f;
        lwf::ui::ApplyImGuiStyle(*current_palette_, static_cast<float>(dpi_scale_));
    } else if (settings_.GetString("theme") != applied_theme_setting_) {
        RefreshTheme();
    }

    int fb_width = 0;
    int fb_height = 0;
    glfwGetFramebufferSize(window_, &fb_width, &fb_height);
    glViewport(0, 0, fb_width, fb_height);
    const ImVec4 clear = Color(current_palette_->bg);
    glClearColor(clear.x, clear.y, clear.z, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();

    HandleKeyboardShortcuts();

    const float scale = static_cast<float>(dpi_scale_);

    // Host window fills the client area; rail and page are children.
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::Begin("##full", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();

    DrawRail(scale);

    const float rail_w = metrics::rail_width * scale;
    const ImVec2 content_pos(rail_w, 0.0f);
    const ImVec2 content_size(ImGui::GetIO().DisplaySize.x - rail_w,
                              ImGui::GetIO().DisplaySize.y);
    ImGui::SetCursorScreenPos(content_pos);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(metrics::space_xl * scale, metrics::space_xl * scale));
    ImGui::BeginChild("##content", content_size, ImGuiChildFlags_None);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();

    RenderPages(scale);

    ImGui::EndChild();

    // "Saved" flashes top-right of the content area after a live change.
    if (saved_until_ > 0.0f && ImGui::GetTime() < saved_until_) {
        ImDrawList& draw = *ImGui::GetWindowDrawList();
        const ImVec2 text_size = ImGui::CalcTextSize("Saved");
        const float right = content_pos.x + content_size.x - metrics::space_m * scale;
        draw.AddText(ImVec2(right - text_size.x, content_pos.y + 10.0f * scale),
                     Pack(current_palette_->muted), "Saved");
    }

    DrawQuitConfirmModal();

    ImGui::End();

    ImGui::Render();
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    glfwSwapBuffers(window_);
}

void MainWindow::RenderPages(float scale) {
    // Issue #29 & GUI-07: keep MicPreview alive only while Welcome step 1
    // or an active Speech-page mic test is visible.
    const bool keep_mic_preview =
        (page_ == Page::Welcome && welcome_step_ == 1) ||
        (page_ == Page::Speech && speech_mic_test_active_);
    if (!keep_mic_preview) {
        mic_preview_.reset();
        mic_preview_failed_ = false;
        if (page_ != Page::Speech) {
            speech_mic_test_active_ = false;
        }
    }
    switch (page_) {
        case Page::Welcome:
            DrawWelcomePage(scale);
            break;
        case Page::Home:
            DrawHomePage(scale);
            break;
        case Page::History:
            DrawHistoryPage(scale);
            break;
        case Page::Insights:
            DrawInsightsPage(scale);
            break;
        case Page::Dictionary:
            DrawDictionaryPage(scale);
            break;
        case Page::Snippets:
            DrawSnippetsPage(scale);
            break;
        case Page::Transforms:
            DrawTransformsPage(scale);
            break;
        case Page::Profiles:
            DrawProfilesPage(scale);
            break;
        case Page::Speech:
            DrawSpeechPage(scale);
            break;
        case Page::Cloud:
            DrawCloudPage(scale);
            break;
        case Page::Cleanup:
            DrawCleanupPage(scale);
            break;
        case Page::Privacy:
            DrawPrivacyPage(scale);
            break;
        case Page::About:
            DrawAboutPage(scale);
            break;
    }
}

void MainWindow::DrawRail(float scale) {
    const lwf::ui::Palette& pal = *current_palette_;
    const ImVec2 size(metrics::rail_width * scale, ImGui::GetIO().DisplaySize.y);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, Color(pal.surface));
    ImGui::BeginChild("##rail", size, ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleColor();
    {
        const ImVec2 rail_pos = ImGui::GetWindowPos();
        const float rail_right = rail_pos.x + size.x;
        ImDrawList& draw = *ImGui::GetWindowDrawList();
        draw.AddLine(ImVec2(rail_right - 1.0f, rail_pos.y),
                     ImVec2(rail_right - 1.0f, rail_pos.y + size.y), Pack(pal.border));

        ImGui::PushFont(nullptr, 18.0f);
        ImGui::TextUnformatted("Local WisperFlow");
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0.0f, metrics::space_s * scale));

        struct NavItem {
            const char* id;
            const char* label;
            Page page;
        };
        const NavItem items[] = {
            {"##nav_home", "Home", Page::Home},
            {"##nav_history", "History", Page::History},
            {"##nav_insights", "Insights", Page::Insights},
            {"##nav_dictionary", "Dictionary", Page::Dictionary},
            {"##nav_snippets", "Snippets", Page::Snippets},
            {"##nav_transforms", "Transforms", Page::Transforms},
            {"##nav_profiles", "Profiles", Page::Profiles},
            {"##nav_speech", "Speech", Page::Speech},
            {"##nav_cloud", "Cloud", Page::Cloud},
            {"##nav_cleanup", "Cleanup", Page::Cleanup},
            {"##nav_privacy", "Privacy", Page::Privacy},
            {"##nav_about", "About", Page::About},
        };

        // GUI-03: Reserve fixed space at the bottom for status + Hide/Sleep/Quit
        // and put all 12 nav items in a scrollable child so short windows never clip.
        const float line = ImGui::GetTextLineHeightWithSpacing();
        const float footer_h = 3.0f * line + 54.0f * scale;
        const float nav_h = std::max(80.0f * scale, ImGui::GetContentRegionAvail().y - footer_h);
        ImGui::BeginChild("##rail_nav", ImVec2(0.0f, nav_h), ImGuiChildFlags_None);
        {
            ImDrawList& nav_draw = *ImGui::GetWindowDrawList();
            const float item_h = 34.0f * scale;
            const float font_h = ImGui::GetFontSize();
            for (const NavItem& item : items) {
                const ImVec2 p = ImGui::GetCursorScreenPos();
                const float w = ImGui::GetContentRegionAvail().x;
                const bool activated =
                    ImGui::InvisibleButton(item.id, ImVec2(w, item_h), ImGuiButtonFlags_EnableNav);
                if (activated) {
                    if (page_ != item.page) {
                        speech_validation_error_.clear();
                        cleanup_validation_error_.clear();
                    }
                    page_ = item.page;
                }
                const bool active = page_ == item.page;
                const bool hovered = ImGui::IsItemHovered();
                const bool focused = ImGui::IsItemFocused();
                if (focused) {
                    nav_draw.AddRect(p, ImVec2(p.x + w, p.y + item_h), Pack(pal.focus),
                                     metrics::radius_control * scale, 0, 2.0f * scale);
                }
                const std::uint32_t color =
                    active ? pal.accent : (hovered ? pal.text : pal.muted);
                if (active) {
                    nav_draw.AddRectFilled(
                        ImVec2(p.x, p.y + (item_h - 20.0f * scale) * 0.5f),
                        ImVec2(p.x + 3.0f * scale, p.y + (item_h + 20.0f * scale) * 0.5f),
                        Pack(pal.accent), 2.0f * scale);
                }
                nav_draw.AddText(ImVec2(p.x + 16.0f * scale, p.y + (item_h - font_h) * 0.5f),
                                 Pack(color), item.label);
            }
        }
        ImGui::EndChild();

        ImGui::Separator();
        const StatusDisplay status = ResolveStatus();
        const int sleep_state = sleep_state_fn_ ? sleep_state_fn_() : 0;
        const ImVec2 status_pos = ImGui::GetCursorScreenPos();
        draw.AddCircleFilled(ImVec2(status_pos.x + 4.0f * scale, status_pos.y + line * 0.5f),
                             4.0f * scale, Pack(status.color));
        ImGui::Dummy(ImVec2(14.0f * scale, 0.0f));
        ImGui::SameLine();
        ImGui::TextUnformatted(status.word);
        ImGui::TextDisabled("%s", status.rail_hint);

        ImGui::Spacing();
        if (ImGui::Button("Hide")) {
            SetVisible(false);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("Hide window to the system tray (dictation keeps running).");
        }
        if (on_sleep_) {
            ImGui::SameLine(0.0f, metrics::space_xs * scale);
            ImGui::BeginDisabled(sleep_state != 0);
            if (ImGui::Button("Sleep")) {
                on_sleep_();
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort |
                                     ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip("Unload speech models from RAM/VRAM until your next hotkey.");
            }
        }
        ImGui::SameLine(0.0f, metrics::space_xs * scale);
        if (ImGui::Button("Quit")) {
            if (quit_confirm_skip_session_) {
                bus_.PostCommand(UiCommandType::Quit);
            } else {
                quit_confirm_open_ = true;
            }
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("Exit Local WisperFlow completely.");
        }
    }
    ImGui::EndChild();
}

void MainWindow::DrawPageChrome(const char* title, const char* subtitle, float scale) {
    ImGui::PushFont(nullptr, metrics::font_page_title_px);
    ImGui::TextUnformatted(title);
    ImGui::PopFont();
    ImGui::TextDisabled("%s", subtitle);
    ImGui::Dummy(ImVec2(0.0f, metrics::space_s * scale));
}

void MainWindow::BeginCard(const char* id, float width, float scale) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, Color(current_palette_->surface));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, metrics::radius_card * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(metrics::space_m * scale, metrics::space_m * scale));
    ImGui::BeginChild(id, ImVec2(width, 0.0f),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
}

void MainWindow::EndCard(float scale) {
    ImGui::EndChild();
    ImGui::Dummy(ImVec2(0.0f, metrics::space_m * scale));
}

bool MainWindow::ToggleRow(const char* label, bool value, const char* helper, float scale) {
    const float start_x = ImGui::GetCursorPosX();
    const float start_y = ImGui::GetCursorPosY();
    const float line = ImGui::GetTextLineHeightWithSpacing();
    const float row_h = (helper != nullptr && helper[0] != '\0') ? 2.0f * line : line;
    const float switch_w = 52.0f * scale;
    const float switch_h = 32.0f * scale;
    const float avail = ImGui::GetContentRegionAvail().x;

    // Switch on the right, vertically centered in the row (GUI-16: uses shared
    // keyboard-navigable ToggleSwitch widget with focus ring).
    ImGui::SetCursorPos(ImVec2(start_x + avail - switch_w, start_y + (row_h - switch_h) * 0.5f));
    const bool toggled = lwf::ui::widgets::ToggleSwitch(label, value, scale, *current_palette_);

    // Label (and helper) on the left.
    const float text_h = row_h - 2.0f * scale;
    ImGui::SetCursorPos(ImVec2(start_x, start_y + (row_h - text_h) * 0.5f));
    ImGui::TextUnformatted(label);
    if (helper != nullptr && helper[0] != '\0') {
        ImGui::TextDisabled("%s", helper);
    }

    ImGui::SetCursorPos(ImVec2(start_x, start_y + row_h + metrics::space_xs * scale));
    return toggled;
}

void MainWindow::ApplyAndSave() {
    settings_.Save();
    bus_.PostCommand(UiCommandType::ApplySettings);
    ShowSaved();
}

void MainWindow::ShowSaved() {
    saved_until_ = static_cast<float>(ImGui::GetTime()) + metrics::saved_dwell;
}

void MainWindow::DrawRestartBanner(float scale) {
    if (!restart_needed_) {
        return;
    }
    ImGui::TextColored(Color(current_palette_->warn), "Applies after restart.");
    ImGui::Dummy(ImVec2(0.0f, metrics::space_xs * scale));
}

void MainWindow::DrawHotkeyChips(const std::string& chord, float scale) {
    if (chord.empty()) {
        ImGui::TextDisabled("No hotkey set yet.");
        return;
    }
    const lwf::ui::Palette& pal = *current_palette_;
    const std::vector<std::string> parts = SplitChord(chord);
    ImDrawList& draw = *ImGui::GetWindowDrawList();
    const float chip_h = 36.0f * scale;
    const float pad_x = 14.0f * scale;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    float x = origin.x;
    const float y = origin.y;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const ImVec2 text_size = ImGui::CalcTextSize(parts[i].c_str());
        const float chip_w = text_size.x + 2.0f * pad_x;
        draw.AddRectFilled(ImVec2(x, y), ImVec2(x + chip_w, y + chip_h),
                           Pack(pal.text, 0.05f), metrics::radius_control * scale);
        draw.AddRect(ImVec2(x, y), ImVec2(x + chip_w, y + chip_h), Pack(pal.border),
                     metrics::radius_control * scale, 0, 1.0f * scale);
        draw.AddText(ImVec2(x + pad_x, y + (chip_h - text_size.y) * 0.5f),
                     Pack(pal.text), parts[i].c_str());
        x += chip_w;
        if (i + 1 < parts.size()) {
            draw.AddText(ImVec2(x + 5.0f * scale, y + (chip_h - text_size.y) * 0.5f),
                         Pack(pal.muted), "+");
            x += 18.0f * scale;
        }
    }
    ImGui::Dummy(ImVec2(x - origin.x, chip_h));
}

void MainWindow::DrawHomePage(float scale) {
    DrawPageChrome("Home", "Dictation starts with one hotkey.", scale);

    const float width = std::min(ImGui::GetContentRegionAvail().x, metrics::content_max * scale);

    BeginCard("##card_now", width, scale);
    {
        DrawSectionTitle("Right now");
        const StatusDisplay status = ResolveStatus();
        const ImVec2 word_pos = ImGui::GetCursorScreenPos();
        const float line = ImGui::GetTextLineHeight();
        ImDrawList& draw = *ImGui::GetWindowDrawList();
        draw.AddCircleFilled(ImVec2(word_pos.x + 4.0f * scale, word_pos.y + line * 0.5f),
                             4.0f * scale, Pack(status.color));
        ImGui::Dummy(ImVec2(14.0f * scale, 0.0f));
        ImGui::SameLine();
        ImGui::TextUnformatted(status.word);
        ImGui::SameLine();
        ImGui::TextDisabled("%s", status.detail);
    }
    EndCard(scale);

    BeginCard("##card_hotkey", width, scale);
    {
        DrawSectionTitle("Hotkey");
        DrawHotkeyChips(settings_.GetString("hotkey_ptt"), scale);
        ImGui::TextDisabled("Hold to speak, release to type.");
        if (ImGui::Button("Learn a new chord...")) {
            bus_.PostCommand(UiCommandType::StartLearnHotkey);
        }
    }
    EndCard(scale);

    BeginCard("##card_trust", width, scale);
    {
        DrawSectionTitle("Trust");
        const std::string provider =
            lwf::stt::NormalizeProviderName(settings_.GetString("stt_provider"));
        const bool consent = settings_.GetBool("stt_consent_accepted");
        const bool dict_off = settings_.GetBool(kSttCloudDictionaryOffKey);
        if (provider != "local" && consent) {
            const std::string name = lwf::stt::ProviderDisplayName(provider);
            ImGui::TextWrapped("Speech is sent to %s for transcription (falls back to local "
                               "Whisper if offline).",
                               name.c_str());
            if (dict_off) {
                ImGui::TextDisabled("Personal dictionary hints are excluded (audio only).");
            } else {
                ImGui::TextDisabled(
                    "Personal dictionary terms are sent as hints; toggle off on the Cloud page.");
            }
        } else if (provider != "local" && !consent) {
            ImGui::TextUnformatted("Everything runs on this computer right now.");
            ImGui::TextDisabled("Cloud provider is selected, but cloud consent is off.");
        } else {
            ImGui::TextUnformatted("Everything runs on this computer.");
            ImGui::TextDisabled("Cloud speech is off.");
        }
    }
    EndCard(scale);

    BeginCard("##card_quick", width, scale);
    {
        DrawSectionTitle("Quick settings");
        bool dictation = settings_.GetBool("dictation_enabled");
        if (ToggleRow("Dictation", dictation, nullptr, scale)) {
            settings_.SetBool("dictation_enabled", !dictation);
            bus_.PostCommand(UiCommandType::SetEnabled, !dictation ? "1" : "0");
            ApplyAndSave();
        }
        bool cleanup = settings_.GetBool("cleanup_enabled");
        if (ToggleRow("Clean up text", cleanup, "Polish dictation with the local model", scale)) {
            settings_.SetBool("cleanup_enabled", !cleanup);
            ApplyAndSave();
        }
        bool hands_free = settings_.GetBool("double_tap_handsfree");
        if (ToggleRow("Hands-free", hands_free, "Double-tap to talk without holding", scale)) {
            settings_.SetBool("double_tap_handsfree", !hands_free);
            ApplyAndSave();
        }
        ImGui::Separator();
        DrawAppearanceSelector("##home_theme");
    }
    EndCard(scale);

    BeginCard("##card_last", width, scale);
    {
        DrawSectionTitle("Last dictation");
        if (last_transcript_.empty()) {
            ImGui::TextDisabled("Nothing yet.");
        } else {
            ImGui::TextWrapped("%s", last_transcript_.c_str());
            if (ImGui::Button("Copy")) {
                ImGui::SetClipboardText(last_transcript_.c_str());
            }
        }
    }
    EndCard(scale);
}

// KINK-10 wiring: pass the active theme palette (*current_palette_) to every
// injected studio page so Light/Dark/System switching applies uniformly.
void MainWindow::DrawHistoryPage(float scale) {
    if (history_page_) {
        history_page_->Draw(scale, *current_palette_);
        return;
    }
    DrawPageChrome("History", "What you dictated, kept on this computer.", scale);
    ImGui::TextDisabled("Not available yet.");
}

void MainWindow::DrawInsightsPage(float scale) {
    if (insights_page_) {
        insights_page_->Draw(scale, *current_palette_);
        return;
    }
    DrawPageChrome("Insights", "Your dictation at a glance.", scale);
    ImGui::TextDisabled("Not available yet.");
}

void MainWindow::DrawDictionaryPage(float scale) {
    if (dictionary_page_) {
        dictionary_page_->Draw(scale, *current_palette_);
        return;
    }
    DrawPageChrome("Dictionary", "Words the app corrects.", scale);
    ImGui::TextDisabled("Not available yet.");
}

void MainWindow::DrawSnippetsPage(float scale) {
    if (snippets_page_) {
        snippets_page_->Draw(scale, *current_palette_);
        return;
    }
    DrawPageChrome("Snippets", "Shortcuts that expand as you dictate.", scale);
    ImGui::TextDisabled("Not available yet.");
}

void MainWindow::DrawTransformsPage(float scale) {
    if (transforms_page_) {
        transforms_page_->Draw(scale, *current_palette_);
        return;
    }
    DrawPageChrome("Transforms", "One-shot text rewrites, run on demand.", scale);
    ImGui::TextDisabled("Not available yet.");
}

void MainWindow::DrawProfilesPage(float scale) {
    if (profiles_page_) {
        profiles_page_->Draw(scale, *current_palette_);
        return;
    }
    DrawPageChrome("Profiles", "How the app behaves per application.", scale);
    ImGui::TextDisabled("Not available yet.");
}

void MainWindow::DrawSpeechPage(float scale) {
    DrawPageChrome("Speech", "The speech model and how it listens.", scale);
    DrawRestartBanner(scale);

    const float width = std::min(ImGui::GetContentRegionAvail().x, metrics::content_max * scale);

    BeginCard("##card_model", width, scale);
    {
        DrawSectionTitle("Model");

        if (!model_path_dirty_) {
            const std::string current = settings_.GetString("whisper_model_path");
            std::snprintf(model_path_buffer_, sizeof(model_path_buffer_), "%s", current.c_str());
        }
        const float browse_w = 88.0f * scale;
        const float input_w =
            std::max(140.0f * scale, ImGui::GetContentRegionAvail().x - browse_w - metrics::space_s * scale);
        ImGui::SetNextItemWidth(input_w);
        ImGui::InputText("##model_path", model_path_buffer_, sizeof(model_path_buffer_));
        if (ImGui::IsItemEdited()) {
            model_path_dirty_ = true;
        }
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            speech_validation_error_ = SettingsUiModel::ValidateModelPath(model_path_buffer_);
            if (speech_validation_error_.empty()) {
                settings_.SetString("whisper_model_path", model_path_buffer_);
                restart_needed_ = true;
                ApplyAndSave();
                model_path_dirty_ = false;
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Browse...", ImVec2(browse_w, 0.0f))) {
            std::string initial_dir;
            if (model_path_buffer_[0] != '\0') {
                std::error_code ec;
                const std::filesystem::path p(model_path_buffer_);
                if (p.has_parent_path() && std::filesystem::exists(p.parent_path(), ec) && !ec) {
                    initial_dir = p.parent_path().string();
                }
            }
            if (auto chosen = lwf::ui::FileDialogs::PickModelFile(initial_dir)) {
                std::snprintf(model_path_buffer_, sizeof(model_path_buffer_), "%s", chosen->c_str());
                speech_validation_error_ = SettingsUiModel::ValidateModelPath(model_path_buffer_);
                if (speech_validation_error_.empty()) {
                    settings_.SetString("whisper_model_path", model_path_buffer_);
                    restart_needed_ = true;
                    ApplyAndSave();
                    model_path_dirty_ = false;
                }
            }
        }

        // GUI-06: live file existence & size verification badge.
        if (model_path_buffer_[0] != '\0') {
            std::error_code ec;
            const std::filesystem::path p(model_path_buffer_);
            const bool exists = std::filesystem::is_regular_file(p, ec) && !ec;
            if (exists) {
                const auto sz = std::filesystem::file_size(p, ec);
                const std::string badge =
                    ec ? "Model file found" : ("Model file found (" + FormatFileSize(sz) + ")");
                ImGui::TextColored(Color(current_palette_->ok), "%s", badge.c_str());
            } else {
                ImGui::TextColored(Color(current_palette_->warn),
                                   "File not found at this path yet.");
            }
        }
        if (!speech_validation_error_.empty()) {
            ImGui::TextColored(Color(current_palette_->err), "%s",
                               speech_validation_error_.c_str());
        }
        ImGui::TextDisabled("Restart is needed after changing the model path.");
    }
    EndCard(scale);

    BeginCard("##card_mic_device", width, scale);
    {
        DrawSectionTitle("Microphone");

        if (!capture_devices_loaded_) {
            capture_devices_ = lwf::audio::EnumerateCaptureDevices();
            capture_devices_loaded_ = true;
        }
        const std::string current = settings_.GetString("mic_device");
        const int selected_index =
            SettingsUiModel::MatchMicDeviceIndex(capture_devices_, current);
        const char* preview =
            selected_index == 0 ? "System default"
                                : capture_devices_[static_cast<std::size_t>(selected_index - 1)].c_str();

        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::BeginCombo("##mic_pick", preview)) {
            if (ImGui::Selectable("System default", selected_index == 0)) {
                if (!current.empty()) {
                    settings_.SetString("mic_device", "");
                    restart_needed_ = true;
                    mic_preview_.reset();
                    mic_preview_failed_ = false;
                    ApplyAndSave();
                }
            }
            for (std::size_t i = 0; i < capture_devices_.size(); ++i) {
                ImGui::PushID(static_cast<int>(i));
                const bool is_selected = static_cast<int>(i) + 1 == selected_index;
                if (ImGui::Selectable(capture_devices_[i].c_str(), is_selected)) {
                    if (current != capture_devices_[i]) {
                        settings_.SetString("mic_device", capture_devices_[i]);
                        restart_needed_ = true;
                        mic_preview_.reset();
                        mic_preview_failed_ = false;
                        ApplyAndSave();
                    }
                }
                if (is_selected) {
                    ImGui::SetItemDefaultFocus();
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        if (ImGui::Button("Refresh list")) {
            capture_devices_ = lwf::audio::EnumerateCaptureDevices();
        }
        // GUI-07: live microphone level test reusing MicPreview.
        ImGui::SameLine();
        if (ImGui::Button(speech_mic_test_active_ ? "Stop test" : "Test microphone")) {
            speech_mic_test_active_ = !speech_mic_test_active_;
            if (!speech_mic_test_active_) {
                mic_preview_.reset();
                mic_preview_failed_ = false;
            }
        }
        if (speech_mic_test_active_) {
            if (mic_preview_ == nullptr && !mic_preview_failed_) {
                try {
                    mic_preview_ = std::make_unique<MicPreview>(
                        std::make_unique<MiniaudioCapture>(kPreviewSampleRate, 1, current),
                        current);
                    mic_preview_->Start();
                } catch (const std::exception&) {
                    mic_preview_.reset();
                    mic_preview_failed_ = true;
                }
            }
            if (mic_preview_failed_) {
                ImGui::TextColored(Color(current_palette_->err),
                                   "Could not open microphone for preview.");
            } else {
                const float level = mic_preview_ != nullptr ? mic_preview_->Level() : 0.0f;
                ImGui::ProgressBar(level, ImVec2(-FLT_MIN, 0.0f));
                ImGui::TextDisabled("Speak into your microphone; level bar reacts live.");
            }
        }
        if (capture_devices_.empty()) {
            ImGui::TextDisabled("No capture devices found. Using system default.");
        } else if (!current.empty() && selected_index == 0) {
            ImGui::TextDisabled("Saved device is not connected. Falling back to system default.");
        } else {
            ImGui::TextDisabled("Restart is needed after changing the microphone.");
        }
    }
    EndCard(scale);

    BeginCard("##card_lang", width, scale);
    {
        const std::string provider =
            lwf::stt::NormalizeProviderName(settings_.GetString("stt_provider"));
        const std::string lang_key = lwf::stt::LanguageSettingsKeyForProvider(provider);
        EnsureProviderLanguagesLoaded(provider, false);

        const std::string heading =
            "Language (" + lwf::stt::ProviderDisplayName(provider) + ")";
        DrawSectionTitle(heading.c_str());

        if (provider != "local") {
            ImGui::SameLine();
            ImGui::BeginDisabled(lang_loading_);
            if (ImGui::SmallButton("Refresh")) {
                EnsureProviderLanguagesLoaded(provider, true);
            }
            ImGui::EndDisabled();
        }

        const std::string current = settings_.GetString(lang_key);
        bool in_options = false;
        std::string preview = current;
        for (const auto& opt : lang_list_.options) {
            if (opt.code == current) {
                in_options = true;
                preview = (opt.label == opt.code) ? opt.code
                                                  : (opt.label + " (" + opt.code + ")");
                break;
            }
        }
        const bool is_custom = !current.empty() && !in_options;
        if (is_custom) {
            preview = "Custom (" + current + ")";
        } else if (preview.empty()) {
            preview = (provider == "gnani") ? "indic-auto" : "auto";
        }

        if (lang_loading_) {
            const std::string loading_msg =
                "Fetching supported languages from " +
                lwf::stt::ProviderDisplayName(provider) + "...";
            ImGui::TextDisabled("%s", loading_msg.c_str());
        } else {
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::BeginCombo("##language", preview.c_str())) {
                // GUI-05: inline filter box for large language lists.
                ImGui::SetNextItemWidth(-1.0f);
                ImGui::InputTextWithHint("##lang_filter", "Filter languages...", lang_filter_buf_,
                                         sizeof(lang_filter_buf_));
                ImGui::Separator();
                const std::string filter_str(lang_filter_buf_);
                int shown = 0;
                for (const auto& opt : lang_list_.options) {
                    const std::string item_label =
                        (opt.label == opt.code) ? opt.code
                                                : (opt.label + " (" + opt.code + ")");
                    if (!ContainsCaseInsensitive(item_label, filter_str) &&
                        !ContainsCaseInsensitive(opt.code, filter_str)) {
                        continue;
                    }
                    ++shown;
                    ImGui::PushID(opt.code.c_str());
                    const bool selected = !lang_custom_mode_ && current == opt.code;
                    if (ImGui::Selectable(item_label.c_str(), selected)) {
                        settings_.SetString(lang_key, opt.code);
                        lang_custom_mode_ = false;
                        lang_filter_buf_[0] = '\0';
                        restart_needed_ = true;
                        ApplyAndSave();
                    }
                    ImGui::PopID();
                }
                if (shown == 0) {
                    ImGui::TextDisabled("No matching languages.");
                }
                ImGui::Separator();
                if (ImGui::Selectable("Custom language / code...",
                                      lang_custom_mode_ || is_custom)) {
                    lang_custom_mode_ = true;
                    std::strncpy(lang_custom_buf_, current.c_str(), sizeof(lang_custom_buf_) - 1);
                    lang_custom_buf_[sizeof(lang_custom_buf_) - 1] = '\0';
                }
                ImGui::EndCombo();
            }
        }

        if (lang_custom_mode_ || is_custom) {
            if (lang_custom_buf_[0] == '\0' && !current.empty()) {
                std::strncpy(lang_custom_buf_, current.c_str(), sizeof(lang_custom_buf_) - 1);
                lang_custom_buf_[sizeof(lang_custom_buf_) - 1] = '\0';
            }
            ImGui::SetNextItemWidth(std::max(160.0f, width * 0.55f));
            const bool enter_pressed = ImGui::InputTextWithHint(
                "##custom_language", "Custom code (e.g. en, hi-IN, auto)",
                lang_custom_buf_, sizeof(lang_custom_buf_),
                ImGuiInputTextFlags_EnterReturnsTrue);
            ImGui::SameLine();
            if (ImGui::Button("Apply##custom_language") || enter_pressed) {
                std::string value(lang_custom_buf_);
                std::size_t start = 0;
                while (start < value.size() &&
                       std::isspace(static_cast<unsigned char>(value[start]))) {
                    ++start;
                }
                std::size_t end = value.size();
                while (end > start &&
                       std::isspace(static_cast<unsigned char>(value[end - 1]))) {
                    --end;
                }
                value = value.substr(start, end - start);
                if (!value.empty()) {
                    settings_.SetString(lang_key, value);
                    restart_needed_ = true;
                    ApplyAndSave();
                }
            }
        }

        if (!lang_list_.status_note.empty()) {
            ImGui::TextDisabled("%s", lang_list_.status_note.c_str());
        }
    }
    EndCard(scale);

    BeginCard("##card_listen", width, scale);
    {
        DrawSectionTitle("Listening");
        bool boost = settings_.GetBool("quiet_speech_boost");
        if (ToggleRow("Boost quiet speech", boost, "Lifts a soft voice without clipping", scale)) {
            settings_.SetBool("quiet_speech_boost", !boost);
            ApplyAndSave();
        }
    }
    EndCard(scale);
}

void MainWindow::DrawCloudPage(float scale) {
    DrawPageChrome("Cloud", "Where your speech is transcribed.", scale);
    DrawRestartBanner(scale);

    // Poll async connection test completion if active.
    const std::string active_provider_now =
        lwf::stt::NormalizeProviderName(settings_.GetString("stt_provider"));
    if (cloud_testing_ && cloud_test_future_.valid()) {
        if (cloud_test_future_.wait_for(std::chrono::milliseconds(0)) ==
            std::future_status::ready) {
            try {
                const auto result = cloud_test_future_.get();
                if (cloud_test_provider_ == active_provider_now) {
                    if (result.fetched_from_api) {
                        cloud_test_ok_ = true;
                        cloud_test_status_ =
                            "Connected to " + lwf::stt::ProviderDisplayName(cloud_test_provider_) +
                            " (" + std::to_string(result.options.size()) + " languages available).";
                    } else {
                        cloud_test_ok_ = false;
                        cloud_test_status_ =
                            result.status_note.empty()
                                ? "Could not verify live connection (check API key and network)."
                                : result.status_note;
                    }
                }
            } catch (const std::exception& e) {
                if (cloud_test_provider_ == active_provider_now) {
                    cloud_test_ok_ = false;
                    cloud_test_status_ = std::string("Connection test failed: ") + e.what();
                }
            } catch (...) {
                if (cloud_test_provider_ == active_provider_now) {
                    cloud_test_ok_ = false;
                    cloud_test_status_ = "Connection test failed.";
                }
            }
            cloud_testing_ = false;
        }
    }

    const float width = std::min(ImGui::GetContentRegionAvail().x, metrics::content_max * scale);
    const std::string provider =
        lwf::stt::NormalizeProviderName(settings_.GetString("stt_provider"));

    BeginCard("##card_cloud_provider", width, scale);
    {
        DrawSectionTitle("Provider");

        static const char* kProviderItems[] = {"local", "gnani", "elevenlabs", "muse"};
        int provider_index = provider == "gnani" ? 1
                             : provider == "elevenlabs" ? 2
                             : provider == "muse" ? 3 : 0;
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::BeginCombo("##stt_provider", kProviderItems[provider_index])) {
            for (int item = 0; item < 4; ++item) {
                if (ImGui::Selectable(kProviderItems[item], item == provider_index)) {
                    settings_.SetString("stt_provider", kProviderItems[item]);
                    cloud_test_status_.clear();
                    if (std::string(kProviderItems[item]) != "local") {
                        restart_needed_ = true;
                    }
                    ApplyAndSave();
                }
            }
            ImGui::EndCombo();
        }

        // GUI-08: expected env var badge + async Test connection button.
        if (provider != "local") {
            const std::string env_var = lwf::stt::ApiKeyEnvForProvider(provider);
            const std::string resolved_key =
                env_var.empty() ? std::string()
                                : lwf::secrets::ResolveSecret(env_var, secrets_path_);
            if (!env_var.empty()) {
                if (!resolved_key.empty()) {
                    ImGui::TextColored(Color(current_palette_->ok),
                                       "API key detected (%s).", env_var.c_str());
                } else {
                    ImGui::TextColored(Color(current_palette_->warn),
                                       "Expected API key: %s (not configured yet).",
                                       env_var.c_str());
                }
            }
            ImGui::BeginDisabled(cloud_testing_ || !language_fetch_fn_);
            if (ImGui::Button(cloud_testing_ ? "Testing..." : "Test connection")) {
                cloud_testing_ = true;
                cloud_test_provider_ = provider;
                cloud_test_status_.clear();
                auto fn = language_fetch_fn_;
                cloud_test_future_ = std::async(std::launch::async, [fn, provider]() {
                    return fn(provider);
                });
            }
            ImGui::EndDisabled();
            if (!cloud_test_status_.empty()) {
                ImGui::SameLine();
                ImGui::TextColored(Color(cloud_test_ok_ ? current_palette_->ok
                                                        : current_palette_->err),
                                   "%s", cloud_test_status_.c_str());
            }
        }

        ImGui::TextWrapped("Local Whisper keeps every recording on this machine. A cloud "
                           "provider sends recordings, and the terms in your personal "
                           "dictionary as transcription hints unless you exclude them below, "
                           "to that provider's servers.");
        ImGui::TextDisabled(
            "Switching to local takes effect on the next utterance; a different "
            "cloud provider applies after a restart.");
    }
    EndCard(scale);

    BeginCard("##card_cloud_consent", width, scale);
    {
        DrawSectionTitle("Consent & privacy");

        bool consent = settings_.GetBool("stt_consent_accepted");
        if (ToggleRow("I understand; enable cloud transcription", consent, nullptr, scale)) {
            settings_.SetBool("stt_consent_accepted", !consent);
            if (!consent) {
                restart_needed_ = true;
            }
            ApplyAndSave();
        }
        // PAR-03: expose stt_cloud_dictionary_off directly in the GUI.
        bool dict_off = settings_.GetBool(kSttCloudDictionaryOffKey);
        if (ToggleRow("Do not send personal dictionary to cloud", dict_off,
                      "Send audio only without dictionary transcription hints (applies after restart)",
                      scale)) {
            settings_.SetBool(kSttCloudDictionaryOffKey, !dict_off);
            restart_needed_ = true;
            ApplyAndSave();
        }
        if (consent && provider != "local") {
            ImGui::TextColored(Color(current_palette_->warn),
                               "Cloud is active only while the provider API key is set below "
                               "or in the environment.");
            ImGui::TextWrapped("API keys are stored in secrets.env (or read from environment "
                               "variables) and are never written to config.json, logs, or "
                               "history. Dictionary contents are never written to logs. If a "
                               "cloud request fails, that utterance falls back to local Whisper.");
        }
    }
    EndCard(scale);

    BeginCard("##card_cloud_api_keys", width, scale);
    {
        DrawSectionTitle("API keys");
        ImGui::TextWrapped(
            "Keys saved here are stored in secrets.env (never in config.json or logs). "
            "Environment variables take precedence if set. Restart after changing a key.");
        if (!api_key_status_.empty()) {
            ImGui::TextColored(Color(current_palette_->accent), "%s", api_key_status_.c_str());
        }
        ImGui::Spacing();

        for (const auto& spec : lwf::secrets::KnownApiKeys()) {
            ImGui::PushID(spec.env_name.c_str());
            const char* env_raw = std::getenv(spec.env_name.c_str());
            const bool from_env = env_raw != nullptr && env_raw[0] != '\0';
            const std::string resolved =
                lwf::secrets::ResolveSecret(spec.env_name, secrets_path_);
            const std::string masked = lwf::secrets::MaskSecret(resolved);
            std::string status_line = spec.label + " (" + spec.env_name + "): " + masked;
            if (from_env) {
                status_line += " [env]";
            }
            ImGui::TextUnformatted(status_line.c_str());

            auto& buf = api_key_inputs_[spec.env_name];
            const float btn_w = 64.0f * scale;
            const float input_w =
                std::max(140.0f * scale,
                         ImGui::GetContentRegionAvail().x - (btn_w * 2.0f + 16.0f * scale));
            ImGui::SetNextItemWidth(input_w);
            ImGui::InputTextWithHint("##key_input", "Paste API key...", buf.data(), buf.size(),
                                     ImGuiInputTextFlags_Password);
            ImGui::SameLine();
            const bool has_input = buf[0] != '\0';
            ImGui::BeginDisabled(!has_input || secrets_path_.empty());
            if (ImGui::Button("Save", ImVec2(btn_w, 0.0f))) {
                if (lwf::secrets::SaveSecret(spec.env_name, std::string(buf.data()),
                                             secrets_path_)) {
                    buf.fill('\0');
                    restart_needed_ = true;
                    api_key_status_ = "Saved " + spec.env_name + " (restart to apply).";
                } else {
                    api_key_status_ = "Failed to save " + spec.env_name + ".";
                }
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            const bool has_stored =
                !secrets_path_.empty() &&
                !lwf::secrets::ReadStoredSecret(spec.env_name, secrets_path_).empty();
            ImGui::BeginDisabled(!has_stored);
            if (ImGui::Button("Clear", ImVec2(btn_w, 0.0f))) {
                if (lwf::secrets::SaveSecret(spec.env_name, "", secrets_path_)) {
                    buf.fill('\0');
                    restart_needed_ = true;
                    api_key_status_ = "Cleared " + spec.env_name + " from secrets.env.";
                } else {
                    api_key_status_ = "Failed to clear " + spec.env_name + ".";
                }
            }
            ImGui::EndDisabled();
            ImGui::Spacing();
            ImGui::PopID();
        }
    }
    EndCard(scale);
}

void MainWindow::DrawCleanupPage(float scale) {
    DrawPageChrome("Cleanup", "How dictation text is polished before it is typed.", scale);

    const float width = std::min(ImGui::GetContentRegionAvail().x, metrics::content_max * scale);

    BeginCard("##card_cleanup", width, scale);
    {
        DrawSectionTitle("Cleanup");

        bool enabled = settings_.GetBool("cleanup_enabled");
        if (ToggleRow("Enable cleanup", enabled, nullptr, scale)) {
            settings_.SetBool("cleanup_enabled", !enabled);
            ApplyAndSave();
        }
        ImGui::Separator();

        // GUI-10: external labels + BeginDisabled(!enabled) + Reset to defaults.
        ImGui::BeginDisabled(!enabled);
        ImGui::TextUnformatted("Minimum words to clean up");
        int min_words = settings_.GetInt("cleanup_min_words");
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderInt("##min_words", &min_words, 1, 100, "%d words")) {
            cleanup_validation_error_ =
                SettingsUiModel::ValidateInt("cleanup_min_words", min_words, 1, 100);
            if (cleanup_validation_error_.empty()) {
                settings_.SetInt("cleanup_min_words", min_words);
                ApplyAndSave();
            }
        }
        ImGui::TextUnformatted("Cleanup timeout");
        int timeout = settings_.GetInt("cleanup_timeout_ms");
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderInt("##timeout", &timeout, 200, 30000, "%d ms")) {
            settings_.SetInt("cleanup_timeout_ms", timeout);
            ApplyAndSave();
        }
        ImGui::EndDisabled();

        bool aggressive = settings_.GetBool("spoken_commands_aggressive");
        if (ToggleRow("Aggressive spoken commands", aggressive,
                      "Rewrite commands even inside longer sentences", scale)) {
            settings_.SetBool("spoken_commands_aggressive", !aggressive);
            ApplyAndSave();
        }
        if (ImGui::Button("Reset to defaults")) {
            settings_.SetInt("cleanup_min_words", 5);
            settings_.SetInt("cleanup_timeout_ms", 5000);
            settings_.SetBool("spoken_commands_aggressive", false);
            cleanup_validation_error_.clear();
            ApplyAndSave();
        }
        if (!cleanup_validation_error_.empty()) {
            ImGui::TextColored(Color(current_palette_->err), "%s",
                               cleanup_validation_error_.c_str());
        }
    }
    EndCard(scale);

    // PAR-02: Cleanup prompt mode selector + custom prompts (shared with Linux).
    if (!data_dir_.empty()) {
        if (!prompts_loaded_) {
            prompt_store_ = lwf::prompts::LoadPrompts(data_dir_);
            prompts_loaded_ = true;
        }
        BeginCard("##card_cleanup_prompt", width, scale);
        {
            DrawSectionTitle("Cleanup prompt mode");
            const auto all_prompts = lwf::prompts::AllPrompts(prompt_store_);
            const std::string active_name = lwf::prompts::ActivePromptName(prompt_store_);

            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::BeginCombo("##cleanup_prompt_mode", active_name.c_str())) {
                for (const auto& entry : all_prompts) {
                    ImGui::PushID(entry.id.c_str());
                    const bool selected = (entry.id == prompt_store_.active_id);
                    const std::string label =
                        entry.built_in ? (entry.name + " (built-in)") : entry.name;
                    if (ImGui::Selectable(label.c_str(), selected)) {
                        std::string err;
                        if (lwf::prompts::SetActivePrompt(prompt_store_, entry.id, err) &&
                            lwf::prompts::SavePrompts(data_dir_, prompt_store_, err)) {
                            prompt_status_ = "Active prompt set to " + entry.name + ".";
                            ApplyAndSave();
                        } else {
                            prompt_status_ = err.empty() ? "Failed to save prompt." : err;
                        }
                    }
                    if (selected) {
                        ImGui::SetItemDefaultFocus();
                    }
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }

            const std::string active_text = lwf::prompts::ActivePromptText(prompt_store_);
            if (active_text.empty()) {
                ImGui::TextDisabled("Using the built-in default cleanup instructions.");
            } else {
                ImGui::TextWrapped("%s", active_text.c_str());
            }

            // Allow deleting the currently selected custom prompt.
            bool active_is_custom = false;
            for (const auto& c : prompt_store_.custom) {
                if (c.id == prompt_store_.active_id) {
                    active_is_custom = true;
                    break;
                }
            }
            if (active_is_custom) {
                if (ImGui::SmallButton("Delete active custom prompt")) {
                    std::string err;
                    if (lwf::prompts::DeleteCustomPrompt(prompt_store_, prompt_store_.active_id,
                                                         err) &&
                        lwf::prompts::SavePrompts(data_dir_, prompt_store_, err)) {
                        prompt_status_ = "Deleted custom prompt.";
                        ApplyAndSave();
                    } else {
                        prompt_status_ = err.empty() ? "Failed to delete prompt." : err;
                    }
                }
            }

            ImGui::Separator();
            ImGui::TextUnformatted("Add custom prompt");
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputTextWithHint("##new_prompt_name", "Name (e.g. Concise email)",
                                     new_prompt_name_, sizeof(new_prompt_name_));
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputTextMultiline("##new_prompt_text", new_prompt_text_,
                                      sizeof(new_prompt_text_), ImVec2(-1.0f, 64.0f * scale));
            if (ImGui::Button("Add & activate prompt")) {
                std::string err;
                const std::string added_id = lwf::prompts::AddCustomPrompt(
                    prompt_store_, std::string(new_prompt_name_), std::string(new_prompt_text_),
                    err);
                if (!added_id.empty() &&
                    lwf::prompts::SavePrompts(data_dir_, prompt_store_, err)) {
                    new_prompt_name_[0] = '\0';
                    new_prompt_text_[0] = '\0';
                    prompt_status_ = "Added and activated custom prompt.";
                    ApplyAndSave();
                } else {
                    prompt_status_ = err.empty() ? "Could not add custom prompt." : err;
                }
            }
            if (!prompt_status_.empty()) {
                ImGui::TextColored(Color(current_palette_->accent), "%s", prompt_status_.c_str());
            }
        }
        EndCard(scale);
    }
}

void MainWindow::DrawPrivacyPage(float scale) {
    DrawPageChrome("Privacy", "What stays on this computer, and what gets written down.", scale);

    const float width = std::min(ImGui::GetContentRegionAvail().x, metrics::content_max * scale);
    const std::string provider =
        lwf::stt::NormalizeProviderName(settings_.GetString("stt_provider"));
    const bool consent = settings_.GetBool("stt_consent_accepted");

    BeginCard("##card_privacy", width, scale);
    {
        DrawSectionTitle("Privacy");

        bool history_on = settings_.GetBool("history_enabled");
        if (ToggleRow("Keep dictation history", history_on,
                      "Store recent dictations locally in history.jsonl", scale)) {
            settings_.SetBool("history_enabled", !history_on);
            ApplyAndSave();
        }
        bool debug_transcripts = settings_.GetBool("debug_log_transcripts");
        if (ToggleRow("Log transcript text", debug_transcripts,
                      "Writes dictated text to the local log file", scale)) {
            settings_.SetBool("debug_log_transcripts", !debug_transcripts);
            ApplyAndSave();
        }
        if (settings_.GetBool("debug_log_transcripts")) {
            ImGui::TextColored(Color(current_palette_->err),
                               "WARNING: dictated text will be written to the local log.");
        }
        ImGui::Separator();
        // GUI-13: accurate conditional wording when cloud STT is enabled.
        if (provider != "local" && consent) {
            const std::string name = lwf::stt::ProviderDisplayName(provider);
            ImGui::TextWrapped("No telemetry. Cloud transcription is currently enabled for %s; "
                               "recordings are sent to %s when dictating.",
                               name.c_str(), name.c_str());
        } else {
            ImGui::TextWrapped("No telemetry. Everything stays on this computer unless you opt "
                               "in to a cloud speech provider or download models.");
        }
        if (!data_dir_.empty()) {
            ImGui::Spacing();
            if (ImGui::Button("Open data folder")) {
                lwf::ui::FileDialogs::OpenPathInOS(data_dir_);
            }
            ImGui::SameLine();
            if (ImGui::Button("Open logs folder")) {
                lwf::ui::FileDialogs::OpenPathInOS(
                    (std::filesystem::path(data_dir_) / "logs").string());
            }
        }
    }
    EndCard(scale);

    BeginCard("##card_appearance", width, scale);
    {
        DrawSectionTitle("Appearance");
        DrawAppearanceSelector("##privacy_theme");
    }
    EndCard(scale);
}

void MainWindow::DrawAboutPage(float scale) {
    DrawPageChrome("About", "The short version.", scale);

    const float width = std::min(ImGui::GetContentRegionAvail().x, metrics::content_max * scale);
    const std::string provider =
        lwf::stt::NormalizeProviderName(settings_.GetString("stt_provider"));
    const bool consent = settings_.GetBool("stt_consent_accepted");

    BeginCard("##card_about", width, scale);
    {
        ImGui::Text("Local WisperFlow %s", lwf::AppVersion());
        ImGui::Separator();
        if (provider != "local" && consent) {
            ImGui::TextWrapped("Local-first voice dictation with optional cloud STT (%s active), "
                               "optional local LLM cleanup, and clipboard injection.",
                               lwf::stt::ProviderDisplayName(provider).c_str());
        } else {
            ImGui::TextWrapped("Local-first voice dictation. Local Whisper STT, optional local "
                               "LLM cleanup, and clipboard injection. All processing stays on "
                               "this machine.");
        }
        ImGui::Spacing();
        if (ImGui::Button("Copy version & diagnostics")) {
            std::ostringstream diag;
            diag << "Local WisperFlow " << lwf::AppVersion() << "\n"
                 << "STT provider: " << provider
                 << (consent ? " (cloud consent: on)" : " (cloud consent: off)") << "\n"
                 << "Theme: " << settings_.GetString("theme") << "\n"
                 << "Cleanup enabled: " << (settings_.GetBool("cleanup_enabled") ? "yes" : "no")
                 << "\n"
                 << "History enabled: " << (settings_.GetBool("history_enabled") ? "yes" : "no")
                 << "\n";
            ImGui::SetClipboardText(diag.str().c_str());
            diag_copied_until_ = static_cast<float>(ImGui::GetTime()) + 2.5f;
        }
        if (diag_copied_until_ > 0.0f && ImGui::GetTime() < diag_copied_until_) {
            ImGui::SameLine();
            ImGui::TextColored(Color(current_palette_->ok), "Copied to clipboard.");
        }
    }
    EndCard(scale);
}

void MainWindow::DrawWelcomePage(float scale) {
    // GUI-04: accurate 4-step copy, step indicator, Back buttons, and Step 3 Browse.
    DrawPageChrome("Welcome", "Four quick steps and you are dictating.", scale);

    const float width = std::min(ImGui::GetContentRegionAvail().x, metrics::content_max * scale);

    BeginCard("##card_welcome", width, scale);
    {
        static constexpr const char* kSteps[] = {"1 Mic", "2 Hotkey", "3 Model", "4 Try"};
        for (int i = 0; i < 4; ++i) {
            if (i > 0) {
                ImGui::SameLine();
                ImGui::TextDisabled(">");
                ImGui::SameLine();
            }
            const bool current_step = (welcome_step_ == i + 1);
            const bool done_step = (welcome_step_ > i + 1);
            const std::uint32_t step_col =
                current_step ? current_palette_->accent
                             : (done_step ? current_palette_->ok : current_palette_->muted);
            ImGui::TextColored(Color(step_col), "%s", kSteps[i]);
        }
        ImGui::Separator();
        ImGui::Spacing();

        if (welcome_step_ == 1) {
            ImGui::TextWrapped("Step 1 of 4 - microphone test.");
            ImGui::TextWrapped("Speak now; the bar should move.");
            if (mic_preview_ == nullptr && !mic_preview_failed_) {
                try {
                    const std::string mic_device = settings_.GetString("mic_device");
                    mic_preview_ = std::make_unique<MicPreview>(
                        std::make_unique<MiniaudioCapture>(kPreviewSampleRate, 1, mic_device),
                        mic_device);
                    mic_preview_->Start();
                } catch (const std::exception&) {
                    mic_preview_.reset();
                    mic_preview_failed_ = true;
                }
            }
            const float level =
                mic_preview_ != nullptr ? mic_preview_->Level() : audio_.AudioLevel();
            ImGui::ProgressBar(level, ImVec2(-FLT_MIN, 0.0f));
            if (level > 0.05f) {
                if (ImGui::Button("Microphone works")) {
                    welcome_step_ = 2;
                    bus_.PostCommand(UiCommandType::StartLearnHotkey);
                }
                ImGui::SameLine();
            }
            if (ImGui::Button("Skip")) {
                welcome_step_ = 2;
                bus_.PostCommand(UiCommandType::StartLearnHotkey);
            }
            ImGui::SameLine();
            if (ImGui::Button("Open microphone settings")) {
#ifdef _WIN32
                ShellExecuteA(nullptr, "open", "ms-settings:privacy-microphone", nullptr, nullptr,
                              SW_SHOWNORMAL);
#endif
            }
        } else if (welcome_step_ == 2) {
            ImGui::TextWrapped("Step 2 of 4 - press your push-to-talk chord now.");
            if (detected_hotkey_.empty()) {
                ImGui::TextDisabled("Waiting for a chord...");
            } else {
                ImGui::Text("Detected: %s", detected_hotkey_.c_str());
                if (ImGui::Button("That is my hotkey")) {
                    settings_.SetString("hotkey_ptt", detected_hotkey_);
                    settings_.Save();
                    welcome_step_ = 3;
                }
                ImGui::SameLine();
            }
            if (ImGui::Button("Back")) {
                welcome_step_ = 1;
            }
            ImGui::SameLine();
            if (ImGui::Button("Skip for now")) {
                welcome_step_ = 3;
            }
            ImGui::TextDisabled("You can also learn a chord later from the Home page.");
        } else if (welcome_step_ == 3) {
            ImGui::TextWrapped("Step 3 of 4 - speech model.");
            const std::string cur_model = settings_.GetString("whisper_model_path");
            if (!cur_model.empty()) {
                ImGui::TextColored(Color(current_palette_->ok), "Selected model: %s",
                                   cur_model.c_str());
            } else {
                ImGui::TextDisabled(
                    "Pick an existing Whisper .bin/.gguf model file, or download one from "
                    "the catalog below.");
            }
            if (ImGui::Button("Browse for model file...")) {
                if (auto chosen = lwf::ui::FileDialogs::PickModelFile()) {
                    speech_validation_error_ = SettingsUiModel::ValidateModelPath(*chosen);
                    if (speech_validation_error_.empty()) {
                        settings_.SetString("whisper_model_path", *chosen);
                        restart_needed_ = true;
                        ApplyAndSave();
                    }
                }
            }
            if (!speech_validation_error_.empty()) {
                ImGui::TextColored(Color(current_palette_->err), "%s",
                                   speech_validation_error_.c_str());
            }
            ImGui::Spacing();
            const std::string path = GetExeDir() + "/models.json";
            const Onboarding::ModelCatalog catalog = Onboarding::ParseModelsJson(path);
            for (const std::string& warning : catalog.warnings) {
                ImGui::TextDisabled("%s", warning.c_str());
            }
            for (const auto& model : catalog.whisper) {
                ImGui::BulletText("%s (%.0f MB)", model.name.c_str(),
                                  static_cast<double>(model.size_bytes) / 1048576.0);
                if (model.sha256.empty()) {
                    ImGui::SameLine();
                    ImGui::TextColored(Color(current_palette_->warn), "unverified file");
                }
            }
            for (const auto& model : catalog.llm) {
                ImGui::BulletText("%s (%.0f MB)", model.name.c_str(),
                                  static_cast<double>(model.size_bytes) / 1048576.0);
                if (model.sha256.empty()) {
                    ImGui::SameLine();
                    ImGui::TextColored(Color(current_palette_->warn), "unverified file");
                }
            }
            ImGui::TextWrapped("Files are verified against the listed SHA-256 checksums.");
            if (ImGui::Button("Back")) {
                welcome_step_ = 2;
            }
            ImGui::SameLine();
            if (ImGui::Button(cur_model.empty() ? "Skip (I have models)" : "Continue")) {
                welcome_step_ = 4;
            }
        } else {
            ImGui::TextWrapped("Step 4 of 4 - try it.");
            ImGui::TextWrapped("Hold the hotkey and read a sentence aloud.");
            if (ImGui::Button("Back")) {
                welcome_step_ = 3;
            }
            ImGui::SameLine();
            if (ImGui::Button("Finish")) {
                settings_.SetBool("first_run", false);
                settings_.Save();
                welcome_step_ = 0;
                page_ = Page::Home;
            }
        }
    }
    EndCard(scale);
}
