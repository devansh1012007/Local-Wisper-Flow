#pragma once

// Desktop notifications for the Linux port (plan 2026-11-21, change C06).
//
// Wraps the `notify-send` utility from libnotify-bin through the shell-free
// subprocess runner: no compile-time libnotify dependency, no extra link
// surface, and the daemon still builds on minimal servers (where toasts just
// degrade to log lines). Bodies carry status only — never transcripts.
//
// P1-13 (audit M8, spec 3.6): the runner is owned by a dedicated worker
// thread. Notify()/NotifyError()/NotifyStartCue() enqueue and return
// immediately, so a slow or stuck notify-send (5 s runner timeout) can never
// stall the engine thread, the main loop or the injection path. The worker
// also applies the spec's collapse rules: at most one start cue per 2 s
// (extras are dropped), and identical repeated errors within 60 s collapse
// into a single toast carrying a "(xN)" count. The constructor-injected
// runner stays the test seam.

#include "core/ErrorCode.h"
#include "os/LinuxProcess.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class LinuxNotifier {
public:
    explicit LinuxNotifier(lwf::process::Runner runner = lwf::process::RealRunner());
    ~LinuxNotifier();  // stops the worker: joined, never detached

    LinuxNotifier(const LinuxNotifier&) = delete;
    LinuxNotifier& operator=(const LinuxNotifier&) = delete;

    enum class Urgency { Low, Normal, Critical };

    // Queues a toast and returns immediately. True when queued or
    // deliberately silenced; false only when notify-send is missing (logged
    // once). The worker logs late failures itself.
    bool Notify(const std::string& title, const std::string& body, int timeout_ms,
                Urgency urgency = Urgency::Normal);

    // Start cue ("Listening", spec 3.6): at most one per 2 s - cues inside
    // the window are dropped, not queued. Returns like Notify().
    bool NotifyStartCue(const std::string& title, const std::string& body, int timeout_ms,
                        Urgency urgency = Urgency::Low);

    // Engine-surface error reporting: user message + redacted detail line.
    // Identical errors repeating within 60 s of each other collapse into a
    // single toast whose body carries the repeat count ("(xN)"); the count
    // fires once the burst goes quiet (short debounce), so a lone error is
    // only delayed by that debounce.
    void NotifyError(ErrorCode code, const std::string& detail);

    // Silences every toast (config key daemon_toasts); logs still happen.
    void SetEnabled(bool enabled) { enabled_.store(enabled); }
    bool Enabled() const { return enabled_.load(); }

    // True when notify-send exists on PATH (probed once, cached).
    bool Available();

    // Test/diagnostic seam: waits until every queued item has been handed to
    // the runner and settled (no in-flight call, no pending error
    // aggregate). Destruction joins the worker regardless.
    bool WaitUntilIdleFor(int timeout_ms);

private:
    struct Item {
        std::string title;
        std::string body;
        int timeout_ms = 4000;
        Urgency urgency = Urgency::Normal;
        bool is_error = false;
    };

    bool Enqueue(Item item);  // shared availability/enabled gate
    void RunWorker();
    // Delivers one toast: builds the argv, runs the runner with the queue
    // lock RELEASED (a slow notify-send must not block enqueueing callers),
    // and logs failures. repeat_count > 1 appends " (xN)" to the body.
    void Deliver(std::unique_lock<std::mutex>& lock, const Item& item, int repeat_count);

    lwf::process::Runner runner_;
    std::atomic<bool> enabled_{true};
    std::atomic<int> available_{-1};  // -1 unknown, 0 no, 1 yes
    std::atomic<bool> missing_logged_{false};
    std::atomic<bool> busy_{false};  // a runner call is in flight

    mutable std::mutex mutex_;
    std::condition_variable worker_cv_;  // wakes the worker
    std::condition_variable idle_cv_;    // wakes WaitUntilIdleFor
    std::deque<Item> queue_;
    std::chrono::steady_clock::time_point last_start_cue_{};
    bool have_last_cue_ = false;

    // Error collapse state (guarded by mutex_, driven by the worker):
    // identical errors keep joining while each arrives within
    // kErrorRepeatWindow of the previous one; the aggregate fires after
    // kErrorDebounceMs of quiet.
    struct ErrorAggregate {
        std::string key;  // title + "\n" + body of the first occurrence
        Item item;
        int count = 0;
        std::chrono::steady_clock::time_point last_arrival{};
    };
    static constexpr std::size_t kMaxPendingErrors = 8;
    std::vector<ErrorAggregate> pending_errors_;

    std::atomic<bool> stop_{false};
    std::thread worker_;
};
