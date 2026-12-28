#pragma once

#include "core/ITextInjector.h"

#include <atomic>
#include <cstddef>
#include <string>
#include <vector>

class ChunkedInjector : public ITextInjector {
public:
    explicit ChunkedInjector(ITextInjector& inner, std::size_t max_chunk_chars = 4000);

    void InjectText(const std::string& text) override;
    InjectionOutcome LastOutcome() const override { return last_outcome_.load(); }

    static std::vector<std::string> Split(const std::string& text, std::size_t max_chunk_chars);

private:
    ITextInjector& inner_;
    std::size_t max_chunk_chars_;
    std::atomic<InjectionOutcome> last_outcome_{InjectionOutcome::Delivered};
};
