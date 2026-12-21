#pragma once

#include "core/ErrorCode.h"
#include "core/ILlmProvider.h"

#include <functional>
#include <optional>
#include <string>

class ISelectionCapture {
public:
    virtual ~ISelectionCapture() = default;
    virtual std::optional<std::string> CaptureSelection() = 0;
    virtual void RestoreClipboard() = 0;
};

class CommandModeController {
public:
    struct Result {
        bool ok = false;
        ErrorCode code = ErrorCode::Unknown;
        std::string error;
        std::string edited_text;
    };

    CommandModeController(ISelectionCapture& capture, ILlmProvider* llm,
                          class ITextInjector& injector);

    bool BeginSelection();
    // `cancelled` (optional) is polled after the LLM returns, before the
    // edit is injected: a cancel posted while the LLM was editing (Escape /
    // --trigger cancel, RV-FB N2 2026-12-21) must not apply the edit. The
    // engine passes its cancel-requested state; direct callers (tests) omit
    // it and get the previous behavior.
    Result Run(const std::string& instruction, int timeout_ms,
               const std::function<bool()>& cancelled = {});
    void CancelPending();

private:
    ISelectionCapture& capture_;
    ILlmProvider* llm_;
    ITextInjector& injector_;
    std::optional<std::string> pending_selection_;
};
