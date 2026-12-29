#pragma once

#include "core/CommandModeController.h"
#include "os/LinuxProcess.h"
#include "os/LinuxPlatform.h"

#include <string>

class LinuxSelectionCapture final : public ISelectionCapture {
public:
    explicit LinuxSelectionCapture(lwf::linuxplatform::Session session,
                                   lwf::process::Runner runner = lwf::process::RealRunner());

    std::optional<std::string> CaptureSelection() override;

    // This adapter only reads PRIMARY selection; it never changes either
    // PRIMARY or CLIPBOARD, so there is nothing to restore.
    void RestoreClipboard() override {}

private:
    lwf::linuxplatform::Session session_;
    lwf::process::Runner runner_;
};

