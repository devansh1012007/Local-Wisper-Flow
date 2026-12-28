#include "core/TextPipeline.h"
#include "core/DictationCleanup.h"
#include "core/PersonalDictionary.h"
#include "core/SnippetStore.h"
#include "core/SpokenCommandProcessor.h"

#include <cctype>

TextPipeline::TextPipeline(DictationCleanup& cleanup) : cleanup_(cleanup) {}

void TextPipeline::SetSpokenCommands(SpokenCommandProcessor* processor) {
    spoken_ = processor;
}

void TextPipeline::SetDictionary(PersonalDictionary* dictionary) {
    if (dictionary == nullptr) {
        SetDictionary(std::shared_ptr<PersonalDictionary>{});
        return;
    }
    SetDictionary(std::shared_ptr<PersonalDictionary>(
        dictionary, [](PersonalDictionary*) {}));
}

void TextPipeline::SetDictionary(std::shared_ptr<PersonalDictionary> dictionary) {
    std::atomic_store(&dictionary_, std::move(dictionary));
}

void TextPipeline::SetSnippets(SnippetStore* snippets) {
    if (snippets == nullptr) {
        SetSnippets(std::shared_ptr<SnippetStore>{});
        return;
    }
    SetSnippets(std::shared_ptr<SnippetStore>(snippets, [](SnippetStore*) {}));
}

void TextPipeline::SetSnippets(std::shared_ptr<SnippetStore> snippets) {
    std::atomic_store(&snippets_, std::move(snippets));
}

std::string TextPipeline::NormalizeWhitespace(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    bool pending_space = false;
    for (const char c : text) {
        if (std::isspace(static_cast<unsigned char>(c)) != 0) {
            if (!out.empty()) {
                pending_space = true;
            }
            continue;
        }
        if (pending_space) {
            out.push_back(' ');
            pending_space = false;
        }
        out.push_back(c);
    }
    return out;
}

std::string TextPipeline::NormalizeLines(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    bool pending_space = false;
    for (const char c : text) {
        if (c == '\n') {
            while (!out.empty() && out.back() == ' ') {
                out.pop_back();
            }
            out.push_back('\n');
            pending_space = false;
            continue;
        }
        if (std::isspace(static_cast<unsigned char>(c)) != 0) {
            if (!out.empty() && out.back() != '\n') {
                pending_space = true;
            }
            continue;
        }
        if (pending_space) {
            out.push_back(' ');
            pending_space = false;
        }
        out.push_back(c);
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out;
}

std::string TextPipeline::Process(const std::string& raw) {
    // W02-2/W03-3: default preserves the pre-plumbing behavior (the only
    // Enforce call site used to hardcode fuzzy = true).
    return Process(raw, true);
}

std::string TextPipeline::Process(const std::string& raw, bool dictionary_fuzzy) {
    // Acquire one stable snapshot per utterance. SIGHUP reload swaps the
    // shared_ptr atomically; an in-flight dictation may finish on the previous
    // dictionary/snippet set, but it can never race a mutation of that set.
    const std::shared_ptr<PersonalDictionary> dictionary =
        std::atomic_load(&dictionary_);
    const std::shared_ptr<SnippetStore> snippets =
        std::atomic_load(&snippets_);
    const std::string normalized = NormalizeWhitespace(raw);

    std::string sentineled = normalized;
    if (spoken_ != nullptr) {
        sentineled = spoken_->ToSentinels(normalized);
        if (!sentineled.empty()) {
            cleanup_.SetPreserveSentinels(
                SpokenCommandProcessor::CountSentinels(sentineled) > 0);
        }
    }

    std::string cleaned = cleanup_.Process(sentineled);

    if (spoken_ != nullptr) {
        const std::size_t expected = SpokenCommandProcessor::CountSentinels(sentineled);
        if (expected > 0 && SpokenCommandProcessor::CountSentinels(cleaned) != expected) {
            cleaned = sentineled;
        }
        cleaned = spoken_->ExpandSentinels(cleaned);
    }

    if (dictionary != nullptr && dictionary->Loaded()) {
        // W02-2/W03-3: the dictionary_fuzzy setting finally reaches Enforce
        // instead of the hardcoded true (the schema row existed but had no
        // consumer). Off = exact replacements/words only, no edit-distance
        // rewrites of distance-1 words.
        cleaned = dictionary->Enforce(cleaned, dictionary_fuzzy);
    }

    if (snippets != nullptr && snippets->Loaded()) {
        cleaned = snippets->Expand(cleaned);
    }

    return NormalizeLines(cleaned);
}
