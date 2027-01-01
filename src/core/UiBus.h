#pragma once

#include "core/EventQueue.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <string>

enum class UiCommandType {
    SetEnabled,
    OpenSettings,
    OpenHistory,
    OpenLogsFolder,
    ToggleAutostart,
    StartLearnHotkey,
    ApplySettings,
    Sleep,
    Wake,
    Quit,
};

struct UiCommand {
    UiCommandType type;
    std::string payload;
};

struct StatusSnapshotValue {
    int state = 0;
    float audio_level = 0.0f;
    int error_code = 0;
    int error_counter = 0;
    std::int64_t error_timestamp = 0;
    int mode = 0;
    bool enabled = false;
    char error_message[128] = {};
    // Issue #54: the last engine used (the router's redacted record, e.g.
    // "engine: cloud (gnani)" / "engine: local (fell back: provider=gnani
    // error=timeout)"). Fixed-size like error_message so the seqlock
    // snapshot stays atomic-friendly; valid=false until the first routing
    // decision (a cancelled dictation never sets it).
    bool engine_valid = false;
    char engine_line[128] = {};
};

class StatusSnapshot {
public:
    // INVARIANT: one writer at a time. Publish derives the next sequence from
    // a relaxed load of seq_, so two overlapping Publish calls would pick the
    // same base sequence and interleave their data stores. The single
    // production publisher is the main thread of the Windows GUI, from its
    // event loop (src/main.cpp, through UiBus::PublishStatus); the Linux
    // daemon has no publisher and the engine thread never publishes. Read
    // may be called concurrently with Publish from any number of threads.
    void Publish(const StatusSnapshotValue& value);
    StatusSnapshotValue Read() const;

private:
    std::atomic<std::uint32_t> seq_{0};
    std::atomic<int> state_{0};
    std::atomic<float> audio_level_{0.0f};
    std::atomic<int> error_code_{0};
    std::atomic<int> error_counter_{0};
    std::atomic<std::int64_t> error_timestamp_{0};
    std::atomic<int> mode_{0};
    std::atomic<bool> enabled_{false};
    std::atomic<bool> message_valid_{false};
    // Issue #200: the two status lines are per-byte relaxed atomics, not
    // plain char arrays. Every field of the snapshot is then an atomic
    // object, so the seqlock's fence argument (StatusSnapshot::Publish in
    // UiBus.cpp) covers them too: that rule needs an atomic read of an
    // atomic write, and as plain bytes the reader's copy raced with the
    // next publication's copy ([intro.races]). The plain char arrays of
    // StatusSnapshotValue are copied in and out at this boundary.
    std::array<std::atomic<char>, 128> error_message_{};
    // Issue #54: the engine-status line mirror of error_message_'s pattern.
    std::atomic<bool> engine_valid_{false};
    std::array<std::atomic<char>, 128> engine_line_{};
};

class UiBus {
public:
    void PostCommand(UiCommandType type, std::string payload = {});
    bool PollCommand(UiCommand& out);
    void CloseCommands();

    // Single-writer contract: see StatusSnapshot::Publish.
    void PublishStatus(const StatusSnapshotValue& value);
    StatusSnapshotValue ReadStatus() const;

private:
    EventQueue<UiCommand> commands_;
    StatusSnapshot snapshot_;
};
