#pragma once

#include <memory>
#include <string>

class DictationCleanup;
class SpokenCommandProcessor;
class PersonalDictionary;
class SnippetStore;

class TextPipeline {
public:
    explicit TextPipeline(DictationCleanup& cleanup);

    void SetSpokenCommands(SpokenCommandProcessor* processor);
    // Raw-pointer overloads preserve the startup API for owners whose
    // lifetime exceeds the pipeline. Reload code uses the shared_ptr overloads
    // so a dictation already in flight retains its immutable old snapshot.
    void SetDictionary(PersonalDictionary* dictionary);
    void SetDictionary(std::shared_ptr<PersonalDictionary> dictionary);
    void SetSnippets(SnippetStore* snippets);
    void SetSnippets(std::shared_ptr<SnippetStore> snippets);

    static std::string NormalizeWhitespace(const std::string& text);
    static std::string NormalizeLines(const std::string& text);

    // W02-2/W03-3: dictionary_fuzzy plumbing. The engine passes
    // EngineSettings.dictionary_fuzzy through the two-argument form on every
    // dictation; the single-argument form keeps the previous default
    // (fuzzy on) so existing callers are unchanged.
    std::string Process(const std::string& raw, bool dictionary_fuzzy);
    std::string Process(const std::string& raw);

private:
    DictationCleanup& cleanup_;
    SpokenCommandProcessor* spoken_ = nullptr;
    std::shared_ptr<PersonalDictionary> dictionary_;
    std::shared_ptr<SnippetStore> snippets_;
};
