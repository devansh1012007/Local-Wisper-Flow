#include "Fakes.h"

#include "core/DictationCleanup.h"

#include <doctest/doctest.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace lwf_test;

class QuestionAnswerLlm final : public ILlmProvider {
public:
    std::string Process(const std::string&, const std::string&) override {
        return "The capital of France is Paris";
    }
};

class PreambleLlm final : public ILlmProvider {
public:
    std::string Process(const std::string&, const std::string&) override {
        return "Sure, here is the cleaned text: " + std::string("hello world today");
    }
};

class HallucinatingLlm final : public ILlmProvider {
public:
    std::string Process(const std::string&, const std::string&) override {
        return std::string(500, 'x');
    }
};

class SlowCancellableLlm final : public ILlmProvider {
public:
    std::atomic<bool> cancel_requested{false};
    std::atomic<bool> cancel_observed{false};
    std::atomic<long long> cancel_set_at{0};
    std::atomic<long long> returned_at{0};

    std::string Process(const std::string&, const std::string&) override {
        const auto start = std::chrono::steady_clock::now();
        while (std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now() - start)
                   .count() < 500) {
            if (cancel_requested.load()) {
                cancel_observed.store(true);
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        returned_at.store(std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now().time_since_epoch())
                              .count());
        return "late answer";
    }

    void RequestCancel() override {
        cancel_set_at.store(std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now().time_since_epoch())
                                .count());
        cancel_requested.store(true);
    }
};

struct Fixture {
    std::unique_ptr<ILlmProvider> llm;
    DictationCleanup cleanup;

    explicit Fixture(ILlmProvider* provider) : llm(provider), cleanup(provider) {}
};

// Issue #87: a model whose first call stays busy until the test releases it
// and ignores RequestCancel (a model stuck before its abort check), so the
// utterance it serves keeps the worker busy while later utterances queue up
// behind it - the W03-6 overlap the per-utterance context is designed for.
// Records the prompt of every call in call order.
class StuckFirstCallLlm final : public ILlmProvider {
public:
    std::string Process(const std::string& text, const std::string& prompt) override {
        bool first = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            first = prompts_.empty();
            prompts_.push_back(prompt);
            worker_ = std::this_thread::get_id();
            entered_ = true;
        }
        entered_cv_.notify_all();
        if (first) {
            std::unique_lock<std::mutex> lock(mutex_);
            // A bounded latch, not a timing assumption: the call returns as
            // soon as the test releases it, however slow the machine; the
            // bound only turns a deadlock into a failing assertion instead
            // of a hang.
            released_cv_.wait_for(lock, std::chrono::seconds(10), [this] { return released_; });
        }
        return text;
    }

    // Deliberately does not unstick the first call.
    void RequestCancel() override { ++cancels_; }

    bool WaitUntilEntered() {
        std::unique_lock<std::mutex> lock(mutex_);
        return entered_cv_.wait_for(lock, std::chrono::seconds(10), [this] { return entered_; });
    }

    void Release() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            released_ = true;
        }
        released_cv_.notify_all();
    }

    std::vector<std::string> Prompts() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return prompts_;
    }

    std::thread::id WorkerThread() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return worker_;
    }

private:
    mutable std::mutex mutex_;
    std::condition_variable entered_cv_;
    std::condition_variable released_cv_;
    std::vector<std::string> prompts_;
    std::thread::id worker_;
    bool entered_ = false;
    bool released_ = false;
    std::atomic<int> cancels_{0};
};

}

TEST_CASE("question in dictation passes through when llm answers it") {
    QuestionAnswerLlm llm;
    DictationCleanup cleanup(&llm);
    const std::string cleaned = cleanup.Process("what is the capital of France");
    CHECK(cleaned == "The capital of France is Paris");
}

TEST_CASE("preamble style answers are rejected") {
    PreambleLlm llm;
    DictationCleanup cleanup(&llm);
    const std::string raw = "this is a longer dictated sentence about trivia";
    const std::string cleaned = cleanup.Process(raw);
    CHECK(cleaned == raw);
    CHECK(cleanup.GuardRejections() == 1);
}

TEST_CASE("long hallucinations are rejected") {
    HallucinatingLlm llm;
    DictationCleanup cleanup(&llm);
    const std::string raw = "a short dictated line of words";
    CHECK(cleanup.Process(raw) == raw);
    CHECK(cleanup.GuardRejections() == 1);
}

TEST_CASE("low word overlap with raw is rejected") {
    ScriptedLlm llm;
    llm.reply = "completely unrelated different words appear here now";
    DictationCleanup cleanup(&llm);
    const std::string raw = "please remember the meeting tomorrow morning";
    CHECK(cleanup.Process(raw) == raw);
    CHECK(cleanup.GuardRejections() == 1);
}

TEST_CASE("wrapping quotes are stripped once") {
    ScriptedLlm llm;
    llm.reply = "\"hello world today then\"";
    DictationCleanup cleanup(&llm);
    CHECK(cleanup.Process("hello world today then") == "hello world today then");
}

TEST_CASE("hindi and spanish text round trips unchanged") {
    ScriptedLlm llm;
    const std::string hindi = "\xE0\xA4\xAF\xE0\xA4\xB9 \xE0\xA4\x8F\xE0\xA4\x95 \xE0\xA4\xAA\xE0\xA4\xB0\xE0\xA5\x80\xE0\xA4\x95\xE0\xA5\x8D\xE0\xA4\xB7\xE0\xA4\xBE \xE0\xA4\xB5\xE0\xA4\xBE\xE0\xA4\x95\xE0\xA5\x8D\xE0\xA4\xAF \xE0\xA4\xB9\xE0\xA5\x88 \xE0\xA4\x86\xE0\xA4\x9C";
    const std::string spanish = "Esta es una frase de prueba para el dictado";
    llm.reply = spanish;
    DictationCleanup cleanup(&llm);
    CHECK(cleanup.Process(spanish) == spanish);
    llm.reply = hindi;
    CHECK(cleanup.Process(hindi) == hindi);
}

TEST_CASE("short text skips the llm entirely") {
    ScriptedLlm llm;
    DictationCleanup cleanup(&llm);
    CHECK(cleanup.Process("hi there now") == "hi there now");
    CHECK(llm.call_count == 0);
}

TEST_CASE("cleanup timeout falls back to raw and cancels cooperatively") {
    SlowCancellableLlm llm;
    DictationCleanup cleanup(&llm);
    cleanup.SetTimeoutMs(60);
    const std::string raw = "a dictated sentence that will time out during cleanup";
    const auto start = std::chrono::steady_clock::now();
    const std::string result = cleanup.Process(raw);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - start)
                             .count();
    CHECK(result == raw);
    // R21-3: absolute sub-second latency budgets flaked on loaded CI
    // runners and under TSan, where the worker thread can be descheduled
    // far past the 60 ms timeout before it observes the cancel flag. Keep
    // the semantic invariants (cancel requested and observed, provider
    // returned, latency non-negative) and use CI-safe upper bounds.
    CHECK(elapsed < 2000);
    REQUIRE(llm.cancel_set_at.load() != 0);
    CHECK(llm.returned_at.load() != 0);
    const long long cancel_latency = llm.returned_at.load() - llm.cancel_set_at.load();
    CHECK(cancel_latency >= 0);
    CHECK(cancel_latency < 2000);
    CHECK(llm.cancel_observed.load());
}

TEST_CASE("disabled cleanup returns raw") {
    ScriptedLlm llm;
    llm.reply = "changed words";
    DictationCleanup cleanup(&llm);
    cleanup.SetEnabled(false);
    CHECK(cleanup.Process("this sentence has enough words") == "this sentence has enough words");
    CHECK(llm.call_count == 0);
}

TEST_CASE("llm exception falls back to raw") {
    ScriptedLlm llm;
    llm.fail = true;
    DictationCleanup cleanup(&llm);
    const std::string raw = "this sentence has enough words to be cleaned";
    CHECK(cleanup.Process(raw) == raw);
}

// Issue #87: the per-utterance context source lets the platform layer adapt
// one dictation's cleanup to the application it is dictated into (an
// AppProfile) without touching the startup-only SetPromptAddendum knob,
// which the engine thread must not write while a worker task reads it.
TEST_CASE("per-utterance context adds its addendum before the dictated text") {
    ScriptedLlm llm;
    llm.reply = "one two three four five";
    DictationCleanup cleanup(&llm);
    int consultations = 0;
    cleanup.SetContextSource([&consultations] {
        ++consultations;
        CleanupContext context;
        context.prompt_addendum = "Keep the tone casual.";
        return context;
    });
    CHECK(cleanup.Process("one two three four five") == "one two three four five");
    CHECK(consultations == 1);
    // The addendum rides after the base instructions, separated by one
    // newline, and the dictated text still follows as the payload.
    CHECK(llm.last_prompt.find("corrected text.\nKeep the tone casual.\n\nText: one two three four five") !=
          std::string::npos);
}

TEST_CASE("per-utterance context can skip the model for that utterance") {
    ScriptedLlm llm;
    llm.reply = "rewritten by the model";
    DictationCleanup cleanup(&llm);
    cleanup.SetContextSource([] {
        CleanupContext context;
        context.use_llm = false;
        return context;
    });
    const std::string raw = "this sentence has enough words to be cleaned";
    CHECK(cleanup.Process(raw) == raw);
    CHECK(llm.call_count == 0);
}

TEST_CASE("per-utterance context sits after the startup addendum and is consulted once per utterance") {
    ScriptedLlm llm;
    llm.reply = "one two three four five";
    DictationCleanup cleanup(&llm);
    cleanup.SetPromptAddendum("startup addendum");
    int consultations = 0;
    cleanup.SetContextSource([&consultations] {
        ++consultations;
        CleanupContext context;
        context.prompt_addendum = "utterance addendum";
        return context;
    });
    (void)cleanup.Process("one two three four five");
    (void)cleanup.Process("one two three four five");
    CHECK(consultations == 2);
    CHECK(llm.last_prompt.find("corrected text.\nstartup addendum\nutterance addendum\n\nText: ") !=
          std::string::npos);
}

TEST_CASE("short text never consults the per-utterance context") {
    ScriptedLlm llm;
    DictationCleanup cleanup(&llm);
    int consultations = 0;
    cleanup.SetContextSource([&consultations] {
        ++consultations;
        return CleanupContext{};
    });
    CHECK(cleanup.Process("too short") == "too short");
    CHECK(consultations == 0);
    CHECK(llm.call_count == 0);
}

// Issue #87: the properties the per-utterance context source rests on. It is
// consulted exactly once per utterance, on the thread calling Process (the
// engine thread in the daemon), and the answer is captured by value for that
// utterance's task. An edit that moved the read into the packaged task would
// run the source on the WorkerQueue thread when the task executes - for a
// task queued behind a stuck one, after a later utterance changed the
// context - and would take the X11 window read off the engine thread, which
// os/ActiveWindow.cpp and os/X11ErrorTrap.h assume never happens.
TEST_CASE("per-utterance context is consulted on the calling thread and captured by value per utterance (issue #87)") {
    StuckFirstCallLlm llm;
    DictationCleanup cleanup(&llm);

    // The source records every consultation and answers with the current
    // addendum; the test changes that between utterances, under the same
    // lock the source reads it with.
    std::mutex source_mutex;
    std::condition_variable source_cv;
    int consultations = 0;
    std::vector<std::thread::id> consultation_threads;
    std::string current_addendum = "alpha";
    cleanup.SetContextSource([&] {
        CleanupContext context;
        {
            std::lock_guard<std::mutex> lock(source_mutex);
            ++consultations;
            consultation_threads.push_back(std::this_thread::get_id());
            context.prompt_addendum = current_addendum;
        }
        source_cv.notify_all();
        return context;
    });
    const auto wait_for_consultations = [&](int count) {
        std::unique_lock<std::mutex> lock(source_mutex);
        return source_cv.wait_for(lock, std::chrono::seconds(10),
                                  [&] { return consultations >= count; });
    };

    // Each helper thread stands in for the engine thread making one Process
    // call. They overlap only so the test need not wait out the stuck task's
    // timeout escape; concurrent callers share nothing but atomics and
    // members written before the calls.
    struct Utterance {
        std::thread thread;
        std::thread::id caller;
        std::string result;
    };
    const char* texts[3] = {"one two three four five", "six seven eight nine ten",
                            "eleven twelve thirteen fourteen"};
    Utterance utterances[3];
    const auto speak = [&](Utterance& utterance, const char* text) {
        utterance.thread = std::thread([&utterance, text, &cleanup] {
            utterance.caller = std::this_thread::get_id();
            utterance.result = cleanup.Process(text);
        });
    };

    // Utterance 1 keeps the worker busy; utterance 2 is consulted (and its
    // task queued) before the addendum changes; utterance 3 after.
    speak(utterances[0], texts[0]);
    const bool first_consulted = wait_for_consultations(1);
    const bool first_entered = llm.WaitUntilEntered();
    speak(utterances[1], texts[1]);
    const bool second_consulted = wait_for_consultations(2);
    {
        std::lock_guard<std::mutex> lock(source_mutex);
        current_addendum = "gamma";
    }
    speak(utterances[2], texts[2]);
    const bool third_consulted = wait_for_consultations(3);
    llm.Release();
    for (Utterance& utterance : utterances) {
        utterance.thread.join();
    }

    CHECK(first_consulted);
    CHECK(first_entered);
    CHECK(second_consulted);
    CHECK(third_consulted);
    CHECK(utterances[0].result == texts[0]);
    CHECK(utterances[1].result == texts[1]);
    CHECK(utterances[2].result == texts[2]);

    // Each task carried the addendum captured when ITS utterance consulted
    // the source: the second task ran only after the release, when the
    // addendum had already changed, and still saw the first one.
    const std::vector<std::string> prompts = llm.Prompts();
    REQUIRE(prompts.size() == 3);
    const auto carries = [](const std::string& prompt, const char* addendum, const char* text) {
        return prompt.find(std::string("\n") + addendum + "\n\nText: " + text) != std::string::npos;
    };
    CHECK(carries(prompts[0], "alpha", texts[0]));
    CHECK(carries(prompts[1], "alpha", texts[1]));
    CHECK(carries(prompts[2], "gamma", texts[2]));
    CHECK_FALSE(carries(prompts[1], "gamma", texts[1]));
    CHECK_FALSE(carries(prompts[2], "alpha", texts[2]));

    // Consulted once per utterance, on the calling thread - never on the
    // worker thread that runs the tasks. Thread ids are compared through
    // hash tags: libstdc++ 14 cannot stream std::thread::id in this context,
    // and a tag is all a failing assertion needs to show which calls
    // coincided.
    int consultation_count = 0;
    std::vector<std::thread::id> consulted_on;
    {
        std::lock_guard<std::mutex> lock(source_mutex);
        consultation_count = consultations;
        consulted_on = consultation_threads;
    }
    CHECK(consultation_count == 3);
    REQUIRE(consulted_on.size() == 3);
    const auto tag = [](std::thread::id id) { return std::hash<std::thread::id>{}(id); };
    CHECK(tag(consulted_on[0]) == tag(utterances[0].caller));
    CHECK(tag(consulted_on[1]) == tag(utterances[1].caller));
    CHECK(tag(consulted_on[2]) == tag(utterances[2].caller));
    const std::size_t worker = tag(llm.WorkerThread());
    CHECK(tag(consulted_on[0]) != worker);
    CHECK(tag(consulted_on[1]) != worker);
    CHECK(tag(consulted_on[2]) != worker);
}
