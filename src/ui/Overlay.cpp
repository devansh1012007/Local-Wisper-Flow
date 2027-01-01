#include "ui/Overlay.h"

#include "ui/theme/ThemePalette.h"
#include "ui/theme/ThemeStyle.h"

// windows.h must precede <GL/gl.h> (which relies on its types) and
// GLFW/glfw3native.h. The guards mirror the WIN32 files in src/os (see
// src/os/AppPaths.cpp); NOMINMAX is also defined project-wide on WIN32 by
// CMakeLists.txt.
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "imgui.h"
#include "backends/imgui_impl_glfw.h"
#include "backends/imgui_impl_opengl3.h"

// glfwGetWin32Window lives in glfw3native.h, not glfw3.h, and requires
// GLFW_EXPOSE_NATIVE_WIN32 to be defined before it is included.
#ifdef _WIN32
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#endif

#include <GL/gl.h>

#include "os/WindowStyles.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>

namespace {

namespace metrics = lwf::ui::metrics;
using lwf::ui::Pack;

constexpr float kPi = 3.14159265358979323846f;
constexpr int kDragClickThresholdPx = 4;  // below this a press stays a click

float Wave01(float t, float period) {
    return 0.5f + 0.5f * std::sin(2.0f * kPi * t / period);
}

OverlayModel::Rect PrimaryWorkArea() {
    OverlayModel::Rect area;
#ifdef _WIN32
    RECT work{};
    if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0)) {
        area.x = work.left;
        area.y = work.top;
        area.width = work.right - work.left;
        area.height = work.bottom - work.top;
    }
#endif
    if (area.width == 0) {
        area.width = 1920;
        area.height = 1040;
    }
    return area;
}

// W05-09: SPI_GETWORKAREA is the PRIMARY monitor's work area, so clamping
// against it confined the badge to the primary monitor. These helpers
// derive the work area from the monitor that actually contains the badge
// (or, while dragging, the cursor - the drag target) via MonitorFromWindow /
// MonitorFromPoint + GetMonitorInfoW, so the badge can cross onto secondary
// monitors; the primary fallback covers the pre-window Init read and any
// monitor-query failure.
OverlayModel::Rect RectFromMonitor(HMONITOR monitor) {
    OverlayModel::Rect area;
#ifdef _WIN32
    // MONITORINFO (not MONITORINFOW): the W-suffixed alias exists in the
    // MSVC SDK only - mingw-w64 (zig cc, the G3 Windows proxy) defines the
    // un-suffixed name, and GetMonitorInfoW takes LPMONITORINFO on both.
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (monitor != nullptr && GetMonitorInfoW(monitor, &info)) {
        area.x = info.rcWork.left;
        area.y = info.rcWork.top;
        area.width = info.rcWork.right - info.rcWork.left;
        area.height = info.rcWork.bottom - info.rcWork.top;
        return area;
    }
#endif
    return PrimaryWorkArea();
}

OverlayModel::Rect WorkAreaForWindow(GLFWwindow* window) {
#ifdef _WIN32
    if (window != nullptr) {
        return RectFromMonitor(
            MonitorFromWindow(glfwGetWin32Window(window), MONITOR_DEFAULTTONEAREST));
    }
#else
    (void)window;  // no native monitor query off Windows: keep the primary read
#endif
    return PrimaryWorkArea();
}

OverlayModel::Rect WorkAreaForPoint(int x, int y) {
#ifdef _WIN32
    const POINT point{x, y};
    return RectFromMonitor(MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST));
#else
    (void)x;
    (void)y;
    return PrimaryWorkArea();
#endif
}

OverlayModel::Rect WorkAreaForCursor() {
    int cursor_x = 0;
    int cursor_y = 0;
    WindowStyles::CursorScreenPoint(cursor_x, cursor_y);
    return WorkAreaForPoint(cursor_x, cursor_y);
}

}  // namespace

Overlay::~Overlay() {
    Shutdown();
}

bool Overlay::Init() {
    if (!glfwInit()) {
        return false;
    }

    // Monitor DPI drives every pixel metric below.
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    GLFWmonitor* const primary = glfwGetPrimaryMonitor();
    if (primary != nullptr) {
        glfwGetMonitorContentScale(primary, &scale_x, &scale_y);
    }
    dpi_scale_ = scale_x > 0.0f ? static_cast<double>(scale_x) : 1.0;

    work_area_ = PrimaryWorkArea();

    glfwWindowHint(GLFW_DECORATED, GLFW_FALSE);
    glfwWindowHint(GLFW_FLOATING, GLFW_TRUE);
    glfwWindowHint(GLFW_TRANSPARENT_FRAMEBUFFER, GLFW_TRUE);
    glfwWindowHint(GLFW_MOUSE_PASSTHROUGH, GLFW_TRUE);
    glfwWindowHint(GLFW_FOCUSED, GLFW_FALSE);
    glfwWindowHint(GLFW_FOCUS_ON_SHOW, GLFW_FALSE);
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);

    // The window is wider and taller than the dot so the attention hover
    // message fits below it; everything outside the dot stays transparent.
    const int window_w = static_cast<int>(metrics::mini_message_w * scale_x);
    const int window_h =
        static_cast<int>((metrics::mini_dot + metrics::mini_message_h) * scale_y);
    window_ = glfwCreateWindow(window_w, window_h, "lwf-mini", nullptr, nullptr);
    if (window_ == nullptr) {
        return false;
    }

    // This window's own Dear ImGui context. Never share a context between
    // OS windows: the backends keep a single platform handle per context.
    ImGui::CreateContext();
    imgui_context_ = ImGui::GetCurrentContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigWindowsMoveFromTitleBarOnly = true;
    io.IniFilename = nullptr;

    // GUI-15: Load crisp TrueType UI font for the mini badge (falls back to bitmap).
    lwf::ui::LoadUiFont(io, metrics::mini_text_px);

    // Track monitor scale changes so the badge follows DPI moves live.
    glfwSetWindowUserPointer(window_, this);
    glfwSetWindowContentScaleCallback(window_, &Overlay::OnContentScale);

    ApplyWindowGeometry();

    glfwMakeContextCurrent(window_);
    glfwSwapInterval(1);
    ImGui_ImplGlfw_InitForOpenGL(window_, true);
    ImGui_ImplOpenGL3_Init("#version 130");
    lwf::ui::ApplyImGuiStyle(*palette_, static_cast<float>(dpi_scale_));
    style_dirty_ = false;

    // Topmost tool window, never activates, click-through until hovered.
    WindowStyles::ApplyOverlayStyles(glfwGetWin32Window(window_));
    pass_through_ = true;
    return true;
}

void Overlay::Shutdown() {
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

void Overlay::SetState(OverlayModel::PillState state, const std::string& message) {
    if (state_ == state && state != OverlayModel::PillState::Attention) {
        return;  // Re-asserting the same state must not restart the dwell.
    }
    state_ = state;
    message_ = message;
    const OverlayModel::Visual visual = OverlayModel::VisualFor(state, message);
    dwell_remaining_ms_ = static_cast<float>(visual.dwell_after_ms);
}

void Overlay::PushLevel(float level) {
    waveform_.Push(level);
}

void Overlay::SetReduceMotion(bool reduce) {
    reduce_motion_ = reduce;
}

void Overlay::SetPalette(const lwf::ui::Palette& palette) {
    if (palette_ != &palette) {
        palette_ = &palette;
        style_dirty_ = true;
    }
}

void Overlay::SetPartialTranscript(const std::string& text) {
    // Issue #52 (live partial transcript): latest committed streaming text,
    // or empty to clear (the engine's clear callback carries ""). Plain
    // member like message_ - rendered on the next RenderFrame.
    partial_transcript_ = text;
}

void Overlay::SetWorkArea(const OverlayModel::Rect& area, double dpi_scale) {
    work_area_ = area;
    work_area_from_system_ = false;  // explicit area wins over the OS poll
    dpi_scale_ = dpi_scale;
    pending_dpi_scale_ = 0.0f;
    if (window_ != nullptr) {
        ApplyWindowGeometry();
    }
}

void Overlay::SetSavedPosition(int x, int y) {
    if ((x == -1 && y == -1) || x == std::numeric_limits<int>::min() ||
        y == std::numeric_limits<int>::min()) {
        return;  // sentinel: no saved position, keep the default anchor
    }
    has_saved_position_ = true;
    saved_x_ = x;
    saved_y_ = y;
}

void Overlay::SetPositionPersistHandler(std::function<void(int, int)> handler) {
    on_position_persist_ = std::move(handler);
}

void Overlay::OnContentScale(GLFWwindow* window, float scale_x, float) {
    if (Overlay* self = static_cast<Overlay*>(glfwGetWindowUserPointer(window))) {
        if (scale_x > 0.0f) {
            self->pending_dpi_scale_ = scale_x;
        }
    }
}

void Overlay::SetActivateHandler(std::function<void()> handler) {
    on_activate_ = std::move(handler);
}

bool Overlay::Visible() const {
    return state_ != OverlayModel::PillState::Hidden;
}

void Overlay::ApplyWindowGeometry() {
    if (window_ == nullptr) {
        return;
    }
    // Re-read the work area: the area captured at construction can be
    // larger than the screen after a resolution change, which would strand
    // the badge outside the clamp and off-screen.
    if (work_area_from_system_) {
        // W05-09: clamp into the work area of the monitor that matters for
        // the position being applied: the monitor the SAVED position is on
        // (a persisted secondary-monitor position restores there instead
        // of snapping back to the primary), or the monitor the badge itself
        // is on for the default anchor / re-anchors.
        if (has_saved_position_) {
            work_area_ = WorkAreaForPoint(saved_x_, saved_y_);
        } else {
            work_area_ = WorkAreaForWindow(window_);
        }
    }
    const int window_w = static_cast<int>(metrics::mini_message_w * dpi_scale_);
    const int window_h =
        static_cast<int>((metrics::mini_dot + metrics::mini_message_h) * dpi_scale_);
    OverlayModel::Rect position;
    if (has_saved_position_) {
        position =
            OverlayModel::ClampPosition(work_area_, saved_x_, saved_y_, window_w, window_h);
    } else {
        // Design pixels in, scaled once inside PillPosition (the old call
        // passed pre-scaled pixels and scaled them a second time).
        position = OverlayModel::PillPosition(work_area_, metrics::mini_message_w,
                                              metrics::mini_dot + metrics::mini_message_h,
                                              metrics::mini_margin, dpi_scale_);
    }
    glfwSetWindowPos(window_, position.x, position.y);
    glfwSetWindowSize(window_, window_w, window_h);
}

void Overlay::RenderFrame(float delta_seconds) {
    if (window_ == nullptr || imgui_context_ == nullptr) {
        return;
    }

    const OverlayModel::Visual visual = OverlayModel::VisualFor(state_, message_);
    if (!visual.visible) {
        if (glfwGetWindowAttrib(window_, GLFW_VISIBLE)) {
            glfwHideWindow(window_);
        }
        return;
    }
    if (!glfwGetWindowAttrib(window_, GLFW_VISIBLE)) {
        glfwShowWindow(window_);
    }

    if (visual.dwell_after_ms > 0) {
        dwell_remaining_ms_ -= delta_seconds * 1000.0f;
        if (dwell_remaining_ms_ <= 0.0f) {
            SetState(OverlayModel::PillState::Ready, {});
        }
    }

    fade_alpha_ = reduce_motion_
                      ? 1.0f
                      : std::clamp(fade_alpha_ + delta_seconds / metrics::fade_in, 0.0f, 1.0f);
    animation_time_ += delta_seconds;

    ImGui::SetCurrentContext(imgui_context_);
    glfwMakeContextCurrent(window_);

    // A monitor scale change or theme switch lands here, where this window's
    // ImGui context is current: re-apply the style and re-anchor geometry.
    if (pending_dpi_scale_ > 0.0f) {
        dpi_scale_ = pending_dpi_scale_;
        pending_dpi_scale_ = 0.0f;
        lwf::ui::ApplyImGuiStyle(*palette_, static_cast<float>(dpi_scale_));
        style_dirty_ = false;
        ApplyWindowGeometry();
    } else if (style_dirty_) {
        lwf::ui::ApplyImGuiStyle(*palette_, static_cast<float>(dpi_scale_));
        style_dirty_ = false;
    }

    int fb_width = 0;
    int fb_height = 0;
    glfwGetFramebufferSize(window_, &fb_width, &fb_height);
    glViewport(0, 0, fb_width, fb_height);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();

    DrawBadge();

    ImGui::Render();
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    glfwSwapBuffers(window_);
}

void Overlay::DrawBadge() {
    const float scale = static_cast<float>(dpi_scale_);
    const float dot = metrics::mini_dot * scale;
    const lwf::ui::Palette& pal = *palette_;

    // Full-window ImGui host: no visuals of its own, input only.
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::Begin("##mini", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoBackground);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);

    const ImVec2 display = ImGui::GetIO().DisplaySize;
    // The dot sits at the top of the window; the space below it carries the
    // tiny status label and the attention hover message.
    const ImVec2 dot_min((display.x - dot) * 0.5f, 0.0f);
    const ImVec2 dot_max(dot_min.x + dot, dot);
    const ImVec2 center((dot_min.x + dot_max.x) * 0.5f, (dot_min.y + dot_max.y) * 0.5f);
    const float radius = dot * 0.5f;

    // Hit test in window coordinates. The window is click-through unless the
    // cursor is near the dot or a drag is moving it; the OS-level switch
    // happens below.
    int win_x = 0;
    int win_y = 0;
    glfwGetWindowPos(window_, &win_x, &win_y);
    bool near_dot = WindowStyles::IsCursorInsideRect(
        win_x + static_cast<int>(dot_min.x), win_y + static_cast<int>(dot_min.y),
        static_cast<int>(dot), static_cast<int>(dot), static_cast<int>(metrics::mini_hover_inflate * scale));
    // W05-08: while the attention message is showing, the whole window (the
    // dot plus the message box below it) is the hover zone. The message used
    // to vanish as soon as the cursor moved off the dot onto the text it was
    // trying to read, and clicks passed through the message rect.
    const bool attention_hover_zone =
        state_ == OverlayModel::PillState::Attention && !message_.empty();
    if (attention_hover_zone) {
        int win_w = 0;
        int win_h = 0;
        glfwGetWindowSize(window_, &win_w, &win_h);
        near_dot = near_dot || WindowStyles::IsCursorInsideRect(win_x, win_y, win_w, win_h, 0);
    }
    if (dragging_) {
        if (pass_through_) {
            pass_through_ = false;
            WindowStyles::SetOverlayPassThrough(glfwGetWin32Window(window_), false);
        }
    } else if (near_dot != !pass_through_) {
        pass_through_ = !near_dot;
        WindowStyles::SetOverlayPassThrough(glfwGetWin32Window(window_), pass_through_);
    }

    // Input region over the dot. Events only arrive while pass-through is off.
    ImGui::SetCursorScreenPos(dot_min);
    ImGui::InvisibleButton("##dot", ImVec2(dot, dot));
    hovered_ = ImGui::IsItemHovered() || dragging_ ||
               (attention_hover_zone && near_dot);
    UpdateDrag(near_dot);

    ImDrawList& draw = *ImGui::GetWindowDrawList();

    // Badge base: surface at a deliberately low opacity so it never blocks
    // the desktop; it rises while hovered, dragged or busy.
    float badge_alpha = fade_alpha_;
    if ((state_ == OverlayModel::PillState::Ready ||
         state_ == OverlayModel::PillState::Sleeping) &&
        !hovered_) {
        badge_alpha *= metrics::mini_idle_alpha;
    } else {
        badge_alpha *= metrics::mini_active_alpha;
    }
    const float breathe = reduce_motion_ ? 0.75f : 0.6f + 0.4f * Wave01(animation_time_, metrics::ring_breathe);

    draw.AddCircleFilled(center, radius, Pack(pal.surface, pal.surface_alpha * badge_alpha), 0);
    draw.AddCircle(center, radius, Pack(pal.border, badge_alpha), 0, 1.0f * scale);

    switch (state_) {
        case OverlayModel::PillState::Ready:
            DrawMic(draw, center, scale, Pack(pal.text, badge_alpha), false);
            break;
        case OverlayModel::PillState::Sleeping:
            DrawMic(draw, center, scale, Pack(pal.muted, 0.75f * badge_alpha), false);
            break;
        case OverlayModel::PillState::Waking:
            draw.AddCircle(center, radius + 4.0f * scale,
                           Pack(pal.warn, breathe * fade_alpha_), 0, 2.0f * scale);
            DrawMic(draw, center, scale, Pack(pal.warn, fade_alpha_), false);
            break;
        case OverlayModel::PillState::Listening: {
            // Filled brass mic, breathing ring, five level bars.
            draw.AddCircle(center, radius + 6.0f * scale,
                           Pack(pal.accent, breathe * fade_alpha_), 0, 2.0f * scale);
            DrawMic(draw, center, scale, Pack(pal.accent, fade_alpha_), true);
            const std::vector<float> levels = waveform_.Snapshot();
            float avg = 0.0f;
            for (float level : levels) {
                avg += level;
            }
            avg = levels.empty() ? 0.0f : avg / static_cast<float>(levels.size());
            const float bar_w = 2.0f * scale;
            const float bar_gap = 2.5f * scale;
            const float max_h = 10.0f * scale;
            const float base_y = center.y + 7.0f * scale;
            const float group_w = 5.0f * bar_w + 4.0f * bar_gap;
            float x = center.x + 10.0f * scale - group_w * 0.5f;
            for (int i = 0; i < 5; ++i) {
                float level = avg;
                if (!reduce_motion_ && levels.size() >= static_cast<std::size_t>(5)) {
                    level = levels[levels.size() - 5 + static_cast<std::size_t>(i)];
                }
                const float h = std::clamp(2.0f + level * max_h, 2.0f * scale, max_h);
                draw.AddRectFilled(ImVec2(x, base_y - h), ImVec2(x + bar_w, base_y),
                                   Pack(pal.accent, fade_alpha_), bar_w * 0.5f);
                x += bar_w + bar_gap;
            }
            break;
        }
        case OverlayModel::PillState::Thinking: {
            // Three dots fading in sequence, one every 300 ms.
            for (int i = 0; i < 3; ++i) {
                float alpha;
                if (reduce_motion_) {
                    alpha = 0.75f;
                } else {
                    const float phase =
                        std::fmod(animation_time_ - static_cast<float>(i) * metrics::think_dot_offset,
                                  metrics::think_dot_cycle);
                    alpha = phase < 0.0f ? phase + metrics::think_dot_cycle : phase;
                    alpha = 0.25f + 0.75f * (alpha / metrics::think_dot_cycle);
                }
                const ImVec2 p(center.x + (static_cast<float>(i) - 1.0f) * 7.0f * scale, center.y);
                draw.AddCircleFilled(p, 2.2f * scale,
                                     Pack(pal.text, alpha * fade_alpha_), 0);
            }
            break;
        }
        case OverlayModel::PillState::Done: {
            // A check for 600 ms, then back to Ready (dwell handled above).
            const float s = scale;
            draw.AddLine(ImVec2(center.x - 6.0f * s, center.y), ImVec2(center.x - 1.5f * s, center.y + 5.0f * s),
                         Pack(pal.ok, fade_alpha_), 2.0f * s);
            draw.AddLine(ImVec2(center.x - 1.5f * s, center.y + 5.0f * s), ImVec2(center.x + 6.5f * s, center.y - 6.0f * s),
                         Pack(pal.ok, fade_alpha_), 2.0f * s);
            break;
        }
        case OverlayModel::PillState::Paused: {
            // Outline mic with a bar through it; click resumes.
            DrawMic(draw, center, scale, Pack(pal.muted, fade_alpha_), false);
            draw.AddLine(ImVec2(center.x - 8.0f * scale, center.y + 8.0f * scale),
                         ImVec2(center.x + 8.0f * scale, center.y - 8.0f * scale),
                         Pack(pal.muted, fade_alpha_), 1.5f * scale);
            break;
        }
        case OverlayModel::PillState::Attention: {
            draw.AddCircleFilled(center, 5.0f * scale,
                                  Pack(pal.err_fill, fade_alpha_), 0);
            if (hovered_ && !message_.empty()) {
                DrawAttentionMessage(draw, dot_min, scale);
            }
            break;
        }
        case OverlayModel::PillState::Hidden:
            break;
    }

    // Tiny status word under the dot, hidden while the attention message is
    // showing (the message takes the space below the dot instead).
    if (state_ != OverlayModel::PillState::Attention) {
        const char* status_word = "";
        switch (state_) {
            case OverlayModel::PillState::Ready: status_word = "Ready"; break;
            case OverlayModel::PillState::Listening: status_word = "Listening"; break;
            case OverlayModel::PillState::Thinking: status_word = "Thinking"; break;
            case OverlayModel::PillState::Paused: status_word = "Paused"; break;
            case OverlayModel::PillState::Sleeping: status_word = "Sleeping"; break;
            case OverlayModel::PillState::Waking: status_word = "Waking up..."; break;
            default: break;
        }
        if (status_word[0] != '\0') {
            const ImVec2 text_size = ImGui::CalcTextSize(status_word);
            const std::uint32_t word_color =
                (state_ == OverlayModel::PillState::Waking) ? pal.warn : pal.muted;
            draw.AddText(ImVec2(center.x - text_size.x * 0.5f, dot_max.y + 2.0f * scale),
                         Pack(word_color, 0.75f * badge_alpha), status_word);
        }
    }

    // GUI-17 / Issue #52 (live partial transcript): pixel-accurate UTF-8 tail
    // fit against the actual badge window width so proportional glyphs and
    // multi-byte scripts (Indic, CJK, accented Latin) never clip mid-width.
    if (!partial_transcript_.empty() && state_ != OverlayModel::PillState::Attention) {
        const float max_w = std::max(0.0f, display.x - 8.0f * scale);
        const std::string line = OverlayModel::TailFitUtf8(
            partial_transcript_, max_w,
            [](const std::string& s) { return ImGui::CalcTextSize(s.c_str()).x; });
        const ImVec2 text_size = ImGui::CalcTextSize(line.c_str());
        draw.AddText(ImVec2(center.x - text_size.x * 0.5f,
                            dot_max.y + 2.0f * scale + ImGui::GetFontSize() + 1.0f * scale),
                     Pack(pal.text, 0.75f * badge_alpha), line.c_str());
    }

    ImGui::End();
}

void Overlay::UpdateDrag(bool near_dot) {
    // Start: a press our window actually received while the cursor was on the
    // dot (pass-through is already off there). Any press that moves more than
    // a few pixels becomes a drag instead of a click.
    if (!dragging_) {
        if (near_dot && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            dragging_ = true;
            drag_travel_px_ = 0;
            WindowStyles::CursorScreenPoint(drag_cursor_origin_x_, drag_cursor_origin_y_);
            glfwGetWindowPos(window_, &drag_win_origin_x_, &drag_win_origin_y_);
        }
        return;
    }

    // Move: track the physical cursor in screen pixels so the badge keeps up
    // even when the cursor outruns the small window. Clamp against the live
    // work area of the monitor the CURSOR is on (W05-09: not the primary's -
    // the badge follows the drag onto secondary monitors, and the clamp
    // switches as the cursor crosses a monitor boundary), not the one
    // captured at construction: a resolution change between drags must pull
    // the badge back on-screen either way.
    if (work_area_from_system_) {
        work_area_ = WorkAreaForCursor();
    }
    int cursor_x = drag_cursor_origin_x_;
    int cursor_y = drag_cursor_origin_y_;
    WindowStyles::CursorScreenPoint(cursor_x, cursor_y);
    drag_travel_px_ = std::max(drag_travel_px_,
                               std::abs(cursor_x - drag_cursor_origin_x_) +
                                   std::abs(cursor_y - drag_cursor_origin_y_));
    if (drag_travel_px_ > kDragClickThresholdPx) {
        const int window_w = static_cast<int>(metrics::mini_message_w * dpi_scale_);
        const int window_h =
            static_cast<int>((metrics::mini_dot + metrics::mini_message_h) * dpi_scale_);
        const OverlayModel::Rect position = OverlayModel::ClampPosition(
            work_area_, drag_win_origin_x_ + cursor_x - drag_cursor_origin_x_,
            drag_win_origin_y_ + cursor_y - drag_cursor_origin_y_, window_w, window_h);
        glfwSetWindowPos(window_, position.x, position.y);
    }

    // Release: persist a drag, or treat an in-place press on Paused as the
    // resume click. Polled from the OS so the release is never missed when
    // the cursor is outside the window.
    if (!WindowStyles::LeftMouseButtonDown()) {
        if (drag_travel_px_ > kDragClickThresholdPx) {
            if (on_position_persist_) {
                const int window_w = static_cast<int>(metrics::mini_message_w * dpi_scale_);
                const int window_h =
                    static_cast<int>((metrics::mini_dot + metrics::mini_message_h) * dpi_scale_);
                const OverlayModel::Rect position = OverlayModel::ClampPosition(
                    work_area_, drag_win_origin_x_ + cursor_x - drag_cursor_origin_x_,
                    drag_win_origin_y_ + cursor_y - drag_cursor_origin_y_, window_w, window_h);
                on_position_persist_(position.x, position.y);
            }
        } else if (state_ == OverlayModel::PillState::Paused && on_activate_) {
            on_activate_();
        }
        dragging_ = false;
    }
}

void Overlay::DrawMic(ImDrawList& draw, const ImVec2& center, float scale, ImU32 color,
                      bool filled) const {
    // A microphone drawn from primitives: capsule, cradle arc, stem, base.
    const float w = 4.0f * scale;   // half width of the capsule
    const float h = 7.0f * scale;   // half height of the capsule
    const ImVec2 top_left(center.x - w, center.y - h - 1.0f * scale);
    const ImVec2 bottom_right(center.x + w, center.y + h - 1.0f * scale);
    if (filled) {
        draw.AddRectFilled(top_left, bottom_right, color, w, ImDrawFlags_RoundCornersAll);
    } else {
        draw.AddRect(top_left, bottom_right, color, w, ImDrawFlags_RoundCornersAll, 1.5f * scale);
    }
    const ImVec2 arc_center(center.x, center.y - 1.0f * scale);
    const float arc_r = w + 2.5f * scale;
    draw.PathArcTo(arc_center, arc_r, 0.0f, kPi, 0);
    draw.PathStroke(color, 0, 1.5f * scale);
    draw.AddLine(ImVec2(center.x, arc_center.y + arc_r), ImVec2(center.x, center.y + h + 3.0f * scale),
                 color, 1.5f * scale);
    draw.AddLine(ImVec2(center.x - w, center.y + h + 3.0f * scale),
                 ImVec2(center.x + w, center.y + h + 3.0f * scale), color, 1.5f * scale);
}

void Overlay::DrawAttentionMessage(ImDrawList& draw, const ImVec2& dot_min, float scale) {
    // One calm line under the dot, spanning the window width (the dot is
    // centered in it, so the box is window-wide, never clipped).
    const lwf::ui::Palette& pal = *palette_;
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    const float pad = metrics::space_s * scale;
    const float text_w = display.x - 2.0f * pad;
    const ImVec2 text_pos(pad, dot_min.y + metrics::mini_dot * scale + pad);
    const ImVec2 text_size = ImGui::CalcTextSize(message_.c_str(), nullptr, false, text_w);
    const ImVec2 box_min(0.0f, dot_min.y + metrics::mini_dot * scale);
    const ImVec2 box_max(display.x, box_min.y + text_size.y + 2.0f * pad);
    draw.AddRectFilled(box_min, box_max, Pack(pal.surface, 0.97f * fade_alpha_),
                       metrics::radius_control * scale);
    draw.AddRect(box_min, box_max, Pack(pal.border, fade_alpha_),
                 metrics::radius_control * scale, 0, 1.0f * scale);
    draw.AddText(ImGui::GetFont(), ImGui::GetFontSize(), text_pos,
                 Pack(pal.err, fade_alpha_), message_.c_str(), nullptr, text_w);
}
