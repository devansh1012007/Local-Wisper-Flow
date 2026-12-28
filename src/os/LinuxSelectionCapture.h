#pragma once

#include "core/CommandModeController.h"
#include "os/LinuxProcess.h"

#include <string>

class LinuxSelectionCapture final : public ISelectionCapture {
public:
    explicit LinuxSelectionCapture(lwf::process::Runner runner = lwf::process::RealRunner());

    std::optional<std::string> CaptureSelection() override;

    // This adapter only reads PRIMARY selection; it never changes either
    // PRIMARY or CLIPBOARD, so there is nothing to restore.
    void RestoreClipboard() override {}

private:
    lwf::process::Runner runner_;
};

