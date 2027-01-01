#pragma once

// ImGui-side helpers for the token system. ThemePalette.h stays free of
// Dear ImGui so the tokens can be unit tested; this header converts tokens
// to packed colors and ImVec4 for drawing code.

#include "ui/theme/ThemePalette.h"

#include "imgui.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>

namespace lwf::ui {

// 0xRRGGBB token to a packed ImGui color with alpha (default 1.0).
inline ImU32 Pack(std::uint32_t rgb, float alpha = 1.0f) {
    const int r = static_cast<int>((rgb >> 16) & 0xFF);
    const int g = static_cast<int>((rgb >> 8) & 0xFF);
    const int b = static_cast<int>(rgb & 0xFF);
    const int a = static_cast<int>(std::clamp(alpha, 0.0f, 1.0f) * 255.0f + 0.5f);
    return IM_COL32(r, g, b, a);
}

// 0xRRGGBB token to an ImVec4 color with alpha (default 1.0).
inline ImVec4 Color(std::uint32_t rgb, float alpha = 1.0f) {
    const float r = static_cast<float>((rgb >> 16) & 0xFF) / 255.0f;
    const float g = static_cast<float>((rgb >> 8) & 0xFF) / 255.0f;
    const float b = static_cast<float>(rgb & 0xFF) / 255.0f;
    return ImVec4(r, g, b, std::clamp(alpha, 0.0f, 1.0f));
}

// GUI-15: Load a crisp native TrueType system UI font (Segoe UI on Windows,
// falling back to Arial, then Dear ImGui's built-in bitmap font) so headings
// and body copy stay sharp across DPI scales with PushFont(nullptr, size_px).
inline void LoadUiFont(ImGuiIO& io, float size_px) {
#ifdef _WIN32
    static constexpr const char* kFontCandidates[] = {
        "C:\\Windows\\Fonts\\segoeui.ttf",
        "C:\\Windows\\Fonts\\arial.ttf",
    };
    for (const char* candidate : kFontCandidates) {
        std::error_code ec;
        if (std::filesystem::exists(candidate, ec) && !ec) {
            ImFontConfig cfg;
            cfg.OversampleH = 2;
            cfg.OversampleV = 1;
            if (io.Fonts->AddFontFromFileTTF(candidate, size_px, &cfg) != nullptr) {
                return;
            }
        }
    }
#endif
    ImFontConfig fallback;
    fallback.SizePixels = size_px;
    io.Fonts->AddFontDefaultBitmap(&fallback);
}

}  // namespace lwf::ui
