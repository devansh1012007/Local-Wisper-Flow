#pragma once

#include "core/CommandModeController.h"
#include "core/ITextInjector.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

// One clipboard format's raw bytes as captured for a later restore. Declared
// at header scope so WindowsSelectionCapture can hold a full multi-format
// snapshot (W05-04); the clipboard format id is kept as std::uint32_t so this
// header does not need windows.h (UINT is unsigned int on every supported
// toolchain).
struct SavedClipboardFormat {
    std::uint32_t format = 0;
    std::vector<std::uint8_t> data;
};

class WindowsTextInjector : public ITextInjector {
public:
    WindowsTextInjector() = default;

    void InjectText(const std::string& text) override;

    void SetPasteChordProvider(std::function<std::string()> provider);
    void SetInjectDelayMs(int delay_ms);

private:
    void InjectViaClipboard(const std::string& text, const std::string& paste_chord);
    bool InjectViaTyping(const std::string& text);
    void PasteChord(const std::string& paste_chord);
    bool ForegroundIsElevated() const;

    std::function<std::string()> paste_chord_provider_;
    int inject_delay_ms_ = 0;
};

class WindowsSelectionCapture : public ISelectionCapture {
public:
    std::optional<std::string> CaptureSelection() override;
    void RestoreClipboard() override;

private:
    std::string saved_clipboard_;
    bool clipboard_saved_ = false;
    // W05-04: snapshot of every restorable format on the clipboard at
    // capture time, so the Ctrl+C overwrite cannot destroy non-text content
    // (images, file lists). Empty when the clipboard was empty or held only
    // formats that cannot be byte-copied (those abort the capture instead).
    std::vector<SavedClipboardFormat> saved_formats_;
};
