#pragma once

#include <memory>
#include <mutex>
#include <string>
#include <vector>

class SnippetStore {
public:
    struct Entry {
        std::string trigger;
        std::string expansion;
    };

    bool Load(const std::string& path);
    void SetEntries(std::vector<Entry> entries);
    void SetMode(std::string mode);

    const std::vector<Entry>& Entries() const;
    const std::vector<std::string>& Warnings() const;
    bool Loaded() const;

    std::string Expand(const std::string& text) const;

    static std::string Normalize(const std::string& text);

private:
    // P1-5 (audit M2, UP-N10): SetMode runs on the main thread (SIGHUP
    // reload) while the engine thread's TextPipeline calls Expand.
    // entries_/warnings_/loaded_ are written only during startup, before
    // the engine thread exists. mode_ IS mutated at runtime, so it is
    // copy-on-write: writers swap a shared_ptr<const std::string> under
    // mode_mutex_, readers snapshot the pointer and never touch a string
    // another thread may be moving (the old std::string move-assign was a
    // torn-read hazard).
    std::vector<Entry> entries_;
    std::vector<std::string> warnings_;
    std::shared_ptr<const std::string> mode_ =
        std::make_shared<const std::string>("whole");
    mutable std::mutex mode_mutex_;
    bool loaded_ = false;
};
