#include "core/StreamingDictation.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <utility>

namespace {

std::string TrimCopy(const std::string& text) {
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(text[begin]))) {
        ++begin;
    }
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1]))) {
        --end;
    }
    return text.substr(begin, end - begin);
}

bool OpensWithPunctuation(const std::string& text) {
    if (text.empty()) {
        return false;
    }
    const unsigned char first = static_cast<unsigned char>(text[0]);
    switch (first) {
        case ',':
        case '.':
        case '!':
        case '?':
        case ';':
        case ':':
        case ')':
        case ']':
        case '}':
            return true;
        default:
            return false;
    }
}

}

StreamingDictator::StreamingDictator(IInferenceProvider& stt, PartialObserver partial_observer)
    : stt_(stt), partial_observer_(std::move(partial_observer)) {
    // W03-5: discover the optional per-utterance hook once, before the
    // worker thread starts; a provider that does not keep utterance state
    // casts to null and every behavior below stays exactly as before.
    utterance_listener_ = dynamic_cast<IUtteranceListener*>(&stt);
    thread_ = std::thread([this] { Loop(); });
}

StreamingDictator::~StreamingDictator() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopped_ = true;
        canceled_ = true;
        queue_.clear();
    }
    ready_.notify_all();
    stt_.RequestCancel();
    if (thread_.joinable()) {
        thread_.join();
    }
}

void StreamingDictator::Begin() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.clear();
        partial_.clear();
        context_.clear();
        busy_ = false;
        failed_ = false;
        canceled_ = false;
        ++generation_;
        committed_ = 0;
    }
    // W03-5: flag the fresh utterance so the provider can reset its
    // per-utterance routing state (SttRouter's cloud latch). Outside the
    // lock: the listener may take its own locks, and SttRouter's is a plain
    // atomic store that needs none.
    if (utterance_listener_ != nullptr) {
        utterance_listener_->OnUtteranceBegin();
    }
}

void StreamingDictator::CommitSegment(std::vector<float> pcm) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (canceled_ || stopped_) {
            return;
        }
        queue_.push_back(std::move(pcm));
        ++committed_;
    }
    ready_.notify_one();
}

bool StreamingDictator::Finish(const std::vector<float>& tail_pcm, std::string& out_text) {
    {
        std::unique_lock<std::mutex> lock(mutex_);
        // R06-4/R21-1: `busy_` only clears once the in-flight transcription
        // returns, so an unbounded wait here would hold the caller - and the
        // engine's Stop()/destructor behind it - hostage to a hung provider.
        // Loop with a timeout, leave as soon as a cancel/stop is flagged, and
        // prod the provider with RequestCancel() so an abortable backend
        // wakes up promptly. Without a cancel the wait stays open: slow but
        // legitimate work must still drain before the tail is joined.
        for (;;) {
            if (canceled_ || stopped_) {
                lock.unlock();
                stt_.RequestCancel();
                lock.lock();
                return false;
            }
            if (ready_.wait_for(lock, std::chrono::milliseconds(20),
                                [this] { return queue_.empty() && !busy_; })) {
                break;
            }
        }
        if (canceled_ || stopped_ || failed_) {
            return false;
        }
        out_text = partial_;
    }
    if (!tail_pcm.empty()) {
        std::string tail_text;
        try {
            tail_text = stt_.TranscribeWithPrompt(tail_pcm, context_);
        } catch (const std::exception&) {
            return false;
        }
        out_text = JoinTexts(out_text, tail_text);
    }
    return true;
}

void StreamingDictator::Cancel() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.clear();
        canceled_ = true;
    }
    ready_.notify_all();
    stt_.RequestCancel();
}

std::size_t StreamingDictator::CommittedCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return committed_;
}

std::size_t StreamingDictator::PendingCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return queue_.size() + (busy_ ? 1 : 0);
}

std::string StreamingDictator::JoinTexts(const std::string& a, const std::string& b) {
    const std::string left = TrimCopy(a);
    const std::string right = TrimCopy(b);
    if (left.empty()) {
        return right;
    }
    if (right.empty()) {
        return left;
    }
    if (OpensWithPunctuation(right)) {
        return left + right;
    }
    return left + " " + right;
}

std::string StreamingDictator::TruncateContext(const std::string& text, std::size_t max_chars) {
    const std::string trimmed = TrimCopy(text);
    if (trimmed.size() <= max_chars) {
        return trimmed;
    }
    std::string suffix = trimmed.substr(trimmed.size() - max_chars);
    const std::size_t space = suffix.find(' ');
    if (space != std::string::npos) {
        suffix = suffix.substr(space + 1);
    }
    return suffix;
}

void StreamingDictator::Loop() {
    for (;;) {
        std::vector<float> segment;
        std::string prompt;
        std::uint64_t generation = 0;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            ready_.wait(lock, [this] { return !queue_.empty() || stopped_; });
            if (queue_.empty()) {
                if (stopped_) {
                    return;
                }
                continue;
            }
            segment = std::move(queue_.front());
            queue_.pop_front();
            prompt = context_;
            generation = generation_;
            busy_ = true;
        }
        bool ok = false;
        std::string text;
        try {
            text = stt_.TranscribeWithPrompt(segment, prompt);
            ok = true;
        } catch (const std::exception&) {
            ok = false;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            busy_ = false;
            if (!canceled_ && generation == generation_) {
                if (ok) {
                    partial_ = JoinTexts(partial_, text);
                    context_ = TruncateContext(text);
                    // Issue #52 (live partial transcript): notify under the
                    // lock. The held mutex_ serializes this against
                    // Cancel()/Begin(), which is the ordering guarantee the
                    // sink side relies on: once a cancel or a new session
                    // has taken the lock, this branch can never run again
                    // for that generation - so a clear callback is never
                    // followed by a stale partial. Empty results notify
                    // nothing (a blank segment adds nothing to the line).
                    if (partial_observer_ && !partial_.empty()) {
                        partial_observer_(partial_);
                    }
                } else {
                    failed_ = true;
                }
            }
        }
        ready_.notify_all();
    }
}
