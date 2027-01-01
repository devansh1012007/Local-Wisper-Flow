#include "os/LinuxNotifier.h"

#include "core/ErrorCode.h"
#include "core/Log.h"
#include "core/MessageCatalog.h"

#include <utility>

namespace {

// notification spec icon names; a missing icon degrades to the default one.
const char* kIconName = "audio-input-microphone";
const char* kErrorIconName = "dialog-error";

// P1-13 (audit M8, spec 3.6) collapse windows.
constexpr std::chrono::milliseconds kStartCueMinGap{2000};   // <= 1 cue / 2 s
constexpr std::chrono::seconds kErrorRepeatWindow{60};      // same error / 60 s
constexpr std::chrono::milliseconds kErrorDebounce{300};    // burst quiet gap
constexpr int kToolTimeoutMs = 5000;                         // runner wall clock

const char* UrgencyFlag(LinuxNotifier::Urgency urgency) {
    switch (urgency) {
        case LinuxNotifier::Urgency::Low:
            return "low";
        case LinuxNotifier::Urgency::Critical:
            return "critical";
        case LinuxNotifier::Urgency::Normal:
        default:
            return "normal";
    }
}

}  // namespace

LinuxNotifier::LinuxNotifier(lwf::process::Runner runner) : runner_(std::move(runner)) {
    worker_ = std::thread([this] { RunWorker(); });
}

LinuxNotifier::~LinuxNotifier() {
    stop_.store(true);
    worker_cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
    // Queued-but-undelivered toasts are advisory: they are discarded here so
    // shutdown stays bounded; every error was already logged synchronously
    // on the caller side before it ever reached the queue.
}

bool LinuxNotifier::Available() {
    if (available_.load() < 0) {
        available_.store(lwf::process::Exists("notify-send") ? 1 : 0);
    }
    return available_.load() == 1;
}

bool LinuxNotifier::Notify(const std::string& title, const std::string& body, int timeout_ms,
                           Urgency urgency) {
    Item item;
    item.title = title;
    item.body = body;
    item.timeout_ms = timeout_ms > 0 ? timeout_ms : 4000;
    item.urgency = urgency;
    item.is_error = false;
    return Enqueue(std::move(item));
}

bool LinuxNotifier::NotifyStartCue(const std::string& title, const std::string& body,
                                   int timeout_ms, Urgency urgency) {
    if (!enabled_.load()) {
        return true;  // deliberately silenced: not an error
    }
    if (!Available()) {
        if (!missing_logged_.exchange(true)) {
            lwf::Log::Warning("notify-send not found; desktop toasts disabled "
                              "(install libnotify-bin)");
        }
        return false;
    }
    // Spec 3.6: one start cue per dictation, never more than one per 2 s.
    const auto now = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (have_last_cue_ && now - last_start_cue_ < kStartCueMinGap) {
            return true;  // dropped inside the window: not an error
        }
        last_start_cue_ = now;
        have_last_cue_ = true;
        Item item;
        item.title = title;
        item.body = body;
        item.timeout_ms = timeout_ms > 0 ? timeout_ms : 4000;
        item.urgency = urgency;
        item.is_error = false;
        queue_.push_back(std::move(item));
    }
    worker_cv_.notify_one();
    return true;
}

void LinuxNotifier::NotifyError(ErrorCode code, const std::string& detail) {
    // P2-10: the notification body carries the catalog row (message + next
    // step) when one exists, so toasts, `doctor` and `report` show the same
    // text for the same state; engine-internal codes fall back to the plain
    // user message.
    // MessageCatalog maps ErrorCode::ClipboardBusy to E-09 ("Install
    // wl-clipboard (Wayland) or xclip (X11). Next: Command shown"), which is
    // misleading when a clipboard helper IS installed and the failure is due
    // to non-plain-text clipboard data or a read/copy error. Surface that
    // actionable detail directly instead of the install-tool prompt.
    std::string body;
    const bool clipboard_busy_with_specific_detail =
        code == ErrorCode::ClipboardBusy && !detail.empty() &&
        detail.find("install ") == std::string::npos &&
        detail.find("Install ") == std::string::npos;
    if (clipboard_busy_with_specific_detail) {
        body = detail;
    } else {
        body = lwf::catalog::FormatForNotification(code);
        if (!detail.empty() && detail != body) {
            body += ": " + detail;
        }
    }
    Item item;
    item.title = "Dictation error";
    item.body = std::move(body);
    item.timeout_ms = 6000;
    item.urgency = Urgency::Normal;
    item.is_error = true;
    Enqueue(std::move(item));
}

bool LinuxNotifier::Enqueue(Item item) {
    if (!enabled_.load()) {
        return true;  // deliberately silenced: not an error
    }
    if (!Available()) {
        if (!missing_logged_.exchange(true)) {
            lwf::Log::Warning("notify-send not found; desktop toasts disabled "
                              "(install libnotify-bin)");
        }
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.push_back(std::move(item));
    }
    worker_cv_.notify_one();
    return true;
}

bool LinuxNotifier::WaitUntilIdleFor(int timeout_ms) {
    std::unique_lock<std::mutex> lock(mutex_);
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    return idle_cv_.wait_until(lock, deadline, [this] {
        return queue_.empty() && !busy_.load() && pending_errors_.empty();
    });
}

void LinuxNotifier::Deliver(std::unique_lock<std::mutex>& lock, const Item& item,
                            int repeat_count) {
    std::string body = item.body;
    if (repeat_count > 1) {
        body += " (x" + std::to_string(repeat_count) + ")";
    }
    lwf::process::Command command;
    command.executable = "notify-send";
    command.args = {
        "--app-name", "Local WisperFlow",
        "--icon", item.is_error ? kErrorIconName : kIconName,
        "--urgency", UrgencyFlag(item.urgency),
        "--expire-time", std::to_string(item.timeout_ms > 0 ? item.timeout_ms : 4000),
    };
    if (!item.is_error) {
        // TUI-13: replace transient status cues in-place so rapid dictations never stack toasts.
        command.args.push_back("--hint=string:x-canonical-private-synchronous:lwf-status");
    }
    command.args.push_back(item.title);
    command.args.push_back(body);
    busy_.store(true);
    lock.unlock();
    const lwf::process::RunResult result = runner_(command, "", kToolTimeoutMs);
    lock.lock();
    busy_.store(false);
    idle_cv_.notify_all();
    if (!result.launched || result.exit_code != 0) {
        lwf::Log::Warning("notify-send failed: " +
                          (result.error.empty() ? ("exit " + std::to_string(result.exit_code))
                                                : result.error));
    }
}

void LinuxNotifier::RunWorker() {
    std::unique_lock<std::mutex> lock(mutex_);
    while (!stop_.load()) {
        const auto now = std::chrono::steady_clock::now();

        // TUI-14: fire any error aggregate whose debounce window has elapsed.
        std::size_t ready_idx = pending_errors_.size();
        for (std::size_t i = 0; i < pending_errors_.size(); ++i) {
            if (now - pending_errors_[i].last_arrival >= kErrorDebounce) {
                ready_idx = i;
                break;
            }
        }
        if (ready_idx < pending_errors_.size()) {
            ErrorAggregate fire = std::move(pending_errors_[ready_idx]);
            pending_errors_.erase(pending_errors_.begin() + static_cast<std::ptrdiff_t>(ready_idx));
            Deliver(lock, fire.item, fire.count);
            continue;
        }

        if (!queue_.empty()) {
            Item item = std::move(queue_.front());
            queue_.pop_front();
            if (!item.is_error) {
                Deliver(lock, item, 1);
                continue;
            }
            // TUI-14: fold into matching pending error aggregate (bounded 8-entry LRU),
            // so distinct error classes never flush/drop each other mid-burst.
            const std::string key = item.title + "\n" + item.body;
            std::size_t match_idx = pending_errors_.size();
            for (std::size_t i = 0; i < pending_errors_.size(); ++i) {
                if (pending_errors_[i].key == key &&
                    now - pending_errors_[i].last_arrival < kErrorRepeatWindow) {
                    match_idx = i;
                    break;
                }
            }
            if (match_idx < pending_errors_.size()) {
                ErrorAggregate hit = std::move(pending_errors_[match_idx]);
                pending_errors_.erase(pending_errors_.begin() +
                                      static_cast<std::ptrdiff_t>(match_idx));
                ++hit.count;
                hit.last_arrival = std::chrono::steady_clock::now();
                pending_errors_.push_back(std::move(hit));
            } else {
                if (pending_errors_.size() >= kMaxPendingErrors) {
                    // Evict and deliver the oldest pending aggregate before inserting.
                    ErrorAggregate oldest = std::move(pending_errors_.front());
                    pending_errors_.erase(pending_errors_.begin());
                    Deliver(lock, oldest.item, oldest.count);
                }
                ErrorAggregate agg;
                agg.key = key;
                agg.item = std::move(item);
                agg.count = 1;
                agg.last_arrival = std::chrono::steady_clock::now();
                pending_errors_.push_back(std::move(agg));
            }
            continue;
        }

        // Nothing ready: wait for the next item, the earliest debounce deadline, or stop.
        if (!pending_errors_.empty()) {
            auto next_deadline = pending_errors_.front().last_arrival + kErrorDebounce;
            for (std::size_t i = 1; i < pending_errors_.size(); ++i) {
                const auto candidate = pending_errors_[i].last_arrival + kErrorDebounce;
                if (candidate < next_deadline) {
                    next_deadline = candidate;
                }
            }
            worker_cv_.wait_until(lock, next_deadline, [this] {
                return stop_.load() || !queue_.empty();
            });
        } else {
            worker_cv_.wait(lock, [this] { return stop_.load() || !queue_.empty(); });
        }
    }
}
