#include <doctest/doctest.h>

#include "core/SttRouter.h"
#include "core/SettingsStore.h"
#include "test_env.h"

#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

namespace {

class LocalFake final : public IInferenceProvider {
public:
    std::string Transcribe(const std::vector<float>&) override {
        ++transcribe_calls;
        return "local";
    }

    std::string TranscribeWithPrompt(const std::vector<float>&, const std::string& prompt) override {
        ++prompt_calls;
        last_prompt = prompt;
        return "local:" + prompt;
    }

    std::string ProcessText(const std::string& text, const std::string&) override {
        ++process_calls;
        return "processed:" + text;
    }

    int transcribe_calls = 0;
    int prompt_calls = 0;
    int process_calls = 0;
    std::string last_prompt;
};

class CloudFake final : public ISttProvider {
public:
    SttTranscription Transcribe(const std::vector<float>&, const SttCancelCheck& check) override {
        ++calls;
        last_cancel_check = check;
        if (script) {
            return script();
        }
        SttTranscription result;
        result.success = true;
        result.text = "cloud";
        return result;
    }

    int calls = 0;
    SttCancelCheck last_cancel_check;
    std::function<SttTranscription()> script;
};

// The mutable routing inputs the router reads live per utterance (issue
// #20): a test mutates this state between utterances the same way the
// settings UI / the daemon's SIGHUP reload write the SettingsStore the
// production sources read.
struct LiveRouting {
    std::string provider = "gnani";
    bool consent = true;
    std::string key = "key-1";
};

SttRoutingConfig Routing(LiveRouting& live, const std::string& constructed_provider) {
    SttRoutingConfig config;
    config.cloud_provider_name = constructed_provider;
    config.provider_source = [&live] { return live.provider; };
    config.consent_source = [&live] { return live.consent; };
    config.api_key_source = [&live] { return live.key; };
    return config;
}

struct RouterHarness {
    // Raw observers; the router owns the instances. `live` is declared
    // before `router` so the sources capture fully-initialized state.
    LocalFake* local;
    CloudFake* cloud;
    LiveRouting live;
    SttRouter router;

    RouterHarness(std::string provider, bool consent, std::string key)
        : local(new LocalFake()), cloud(new CloudFake()),
          live{std::move(provider), consent, std::move(key)},
          router(std::unique_ptr<IInferenceProvider>(local),
                 std::unique_ptr<ISttProvider>(cloud), Routing(live, live.provider)) {}
};

}  // namespace

TEST_CASE("router sends the utterance to the cloud provider when the gate allows it") {
    RouterHarness h("gnani", true, "key-1");
    CHECK(h.router.Transcribe(std::vector<float>(1600, 0.1f)) == "cloud");
    CHECK(h.cloud->calls == 1);
    CHECK(h.local->transcribe_calls == 0);
}

TEST_CASE("router falls back to local without consent or key or a known provider") {
    for (const auto& [provider, consent, key] :
         std::vector<std::tuple<std::string, bool, std::string>>{
             {"gnani", false, "key-1"}, {"gnani", true, ""}, {"not-a-provider", true, "key-1"}}) {
        RouterHarness h(provider, consent, key);
        CHECK(h.router.Transcribe({}) == "local");
        CHECK(h.cloud->calls == 0);
        CHECK(h.local->transcribe_calls == 1);
    }
}

TEST_CASE("router treats provider=local as local even with a configured cloud stack") {
    RouterHarness h("local", true, "key-1");
    CHECK(h.router.Transcribe({}) == "local");
    CHECK(h.cloud->calls == 0);
}

TEST_CASE("router falls back to local after a cloud failure") {
    RouterHarness h("gnani", true, "key-1");
    h.cloud->script = [] {
        SttTranscription failure;
        failure.success = false;
        failure.error = SttErrorCategory::Auth;
        return failure;
    };
    CHECK(h.router.Transcribe(std::vector<float>(1600, 0.1f)) == "local");
    CHECK(h.cloud->calls == 1);
    CHECK(h.local->transcribe_calls == 1);
}

TEST_CASE("router falls back to local when the cloud clip budget is exhausted") {
    // Issue #36: the budget failure is a FAILURE category like auth or
    // timeout - the router re-transcribes the full audio on local Whisper
    // instead of accepting truncated cloud text. Deliberately distinct from
    // the empty-transcript success rule, which never falls back.
    RouterHarness h("gnani", true, "key-1");
    h.cloud->script = [] {
        SttTranscription failure;
        failure.success = false;
        failure.error = SttErrorCategory::ClipBudgetExceeded;
        return failure;
    };
    CHECK(h.router.Transcribe(std::vector<float>(1600, 0.1f)) == "local");
    CHECK(h.cloud->calls == 1);
    CHECK(h.local->transcribe_calls == 1);
}

TEST_CASE("router returns an empty transcript for a cancelled cloud utterance") {
    RouterHarness h("gnani", true, "key-1");
    h.cloud->script = [] {
        SttTranscription cancelled;
        cancelled.cancelled = true;
        cancelled.error = SttErrorCategory::Cancelled;
        return cancelled;
    };
    CHECK(h.router.Transcribe(std::vector<float>(1600, 0.1f)).empty());
    CHECK(h.local->transcribe_calls == 0);
}

TEST_CASE("router forwards RequestCancel to the cloud cancel check") {
    RouterHarness h("gnani", true, "key-1");
    (void)h.router.Transcribe(std::vector<float>(1600, 0.1f));
    REQUIRE(h.cloud->last_cancel_check != nullptr);
    CHECK_FALSE(h.cloud->last_cancel_check());
    // RequestCancel fires the same check the in-flight cloud call polls.
    h.router.RequestCancel();
    CHECK(h.cloud->last_cancel_check());
}

TEST_CASE("cleanup always stays on the local stack") {
    RouterHarness h("gnani", true, "key-1");
    CHECK(h.router.ProcessText("hello", "") == "processed:hello");
    CHECK(h.cloud->calls == 0);
    CHECK(h.local->process_calls == 1);
}

TEST_CASE("the streaming prompt reaches local whisper on the local path") {
    RouterHarness h("local", false, "");
    CHECK(h.router.TranscribeWithPrompt(std::vector<float>(1600, 0.1f), "ctx") == "local:ctx");
    CHECK(h.local->last_prompt == "ctx");
    CHECK(h.cloud->calls == 0);
}

// ---------------------------------------------------------------------------
// Issue #20: consent and provider are read LIVE, per utterance. Each test
// mutates the routing state after the router was constructed - the shape of
// the settings UI writing the store while the app keeps running - and
// expects the next utterance to follow the new value. Red on the old
// startup-snapshot config; green with live sources.
// ---------------------------------------------------------------------------

TEST_CASE("consent revoked between utterances routes the next utterance local") {
    RouterHarness h("gnani", true, "key-1");
    CHECK(h.router.Transcribe(std::vector<float>(1600, 0.1f)) == "cloud");
    // The user revokes cloud consent while the app keeps running; the
    // router reads consent live, so the next utterance stays on this machine.
    h.live.consent = false;
    h.router.OnUtteranceBegin();
    CHECK(h.router.Transcribe(std::vector<float>(1600, 0.1f)) == "local");
    CHECK(h.cloud->calls == 1);
    CHECK(h.local->transcribe_calls == 1);
}

TEST_CASE("consent revoked mid-utterance routes the rest of that utterance local") {
    RouterHarness h("gnani", true, "key-1");
    CHECK(h.router.Transcribe(std::vector<float>(1600, 0.1f)) == "cloud");
    // Revocation applies immediately: even the remaining segments of the
    // SAME utterance must not upload.
    h.live.consent = false;
    CHECK(h.router.TranscribeWithPrompt(std::vector<float>(1600, 0.1f), "ctx") == "local:ctx");
    CHECK(h.cloud->calls == 1);
    CHECK(h.local->prompt_calls == 1);
}

TEST_CASE("provider switched to local between utterances routes local") {
    RouterHarness h("gnani", true, "key-1");
    CHECK(h.router.Transcribe(std::vector<float>(1600, 0.1f)) == "cloud");
    // The user switches stt_provider to local while the app keeps running.
    h.live.provider = "local";
    h.router.OnUtteranceBegin();
    CHECK(h.router.Transcribe(std::vector<float>(1600, 0.1f)) == "local");
    CHECK(h.cloud->calls == 1);
    CHECK(h.local->transcribe_calls == 1);
}

TEST_CASE("provider switched to a different cloud vendor routes local until restart") {
    RouterHarness h("gnani", true, "key-1");
    CHECK(h.router.Transcribe(std::vector<float>(1600, 0.1f)) == "cloud");
    // The cloud instance was built for gnani at startup and cannot be
    // swapped mid-run; routing under elevenlabs' name would upload to gnani,
    // so the router stays local until restart instead.
    h.live.provider = "elevenlabs";
    h.router.OnUtteranceBegin();
    CHECK(h.router.Transcribe(std::vector<float>(1600, 0.1f)) == "local");
    CHECK(h.cloud->calls == 1);
    CHECK(h.local->transcribe_calls == 1);
}

TEST_CASE("provider switched back to the startup vendor routes cloud again without restart") {
    RouterHarness h("gnani", true, "key-1");
    CHECK(h.router.Transcribe(std::vector<float>(1600, 0.1f)) == "cloud");
    // A detour through local and back: the cloud instance still implements
    // gnani (the name it was constructed for), so the router may use it again
    // the moment the live provider selects it - no restart involved.
    h.live.provider = "local";
    h.router.OnUtteranceBegin();
    CHECK(h.router.Transcribe(std::vector<float>(1600, 0.1f)) == "local");
    h.live.provider = "gnani";
    h.router.OnUtteranceBegin();
    CHECK(h.router.Transcribe(std::vector<float>(1600, 0.1f)) == "cloud");
    CHECK(h.cloud->calls == 2);
    CHECK(h.local->transcribe_calls == 1);
}

TEST_CASE("api key removed between utterances routes the next utterance local") {
    RouterHarness h("gnani", true, "key-1");
    CHECK(h.router.Transcribe(std::vector<float>(1600, 0.1f)) == "cloud");
    // The key source is live too (it always was): the key leaving the
    // environment drops the gate at the next utterance.
    h.live.key = "";
    h.router.OnUtteranceBegin();
    CHECK(h.router.Transcribe(std::vector<float>(1600, 0.1f)) == "local");
    CHECK(h.cloud->calls == 1);
    // And a key coming back re-arms the cloud for the utterance after it.
    h.live.key = "key-2";
    h.router.OnUtteranceBegin();
    CHECK(h.router.Transcribe(std::vector<float>(1600, 0.1f)) == "cloud");
    CHECK(h.cloud->calls == 2);
}

TEST_CASE("consent re-granted after a revocation routes cloud again") {
    RouterHarness h("gnani", true, "key-1");
    CHECK(h.router.Transcribe(std::vector<float>(1600, 0.1f)) == "cloud");
    h.live.consent = false;
    h.router.OnUtteranceBegin();
    CHECK(h.router.Transcribe(std::vector<float>(1600, 0.1f)) == "local");
    // Consent comes back; the next utterance may use the cloud again.
    h.live.consent = true;
    h.router.OnUtteranceBegin();
    CHECK(h.router.Transcribe(std::vector<float>(1600, 0.1f)) == "cloud");
    CHECK(h.cloud->calls == 2);
}

TEST_CASE("the per-utterance latch still resets with live routing sources") {
    RouterHarness h("gnani", true, "key-1");
    h.cloud->script = [] {
        SttTranscription failure;
        failure.success = false;
        failure.error = SttErrorCategory::Auth;
        return failure;
    };
    h.router.OnUtteranceBegin();
    CHECK(h.router.Transcribe(std::vector<float>(1600, 0.1f)) == "local");
    // Same utterance after the failure: local, cloud not retried.
    CHECK(h.router.Transcribe(std::vector<float>(1600, 0.1f)) == "local");
    CHECK(h.cloud->calls == 1);
    // New utterance: the latch is cleared, cloud is attempted again and now
    // succeeds.
    h.cloud->script = [] {
        SttTranscription success;
        success.success = true;
        success.text = "cloud";
        return success;
    };
    h.router.OnUtteranceBegin();
    CHECK(h.router.Transcribe(std::vector<float>(1600, 0.1f)) == "cloud");
    CHECK(h.cloud->calls == 2);
}

TEST_CASE("a router without routing sources never uploads") {
    // Fail-safe default: no provider/consent sources means local - audio
    // never leaves the machine without an explicit live provider selection.
    LocalFake* local = new LocalFake();
    CloudFake* cloud = new CloudFake();
    SttRouter router(std::unique_ptr<IInferenceProvider>(local),
                     std::unique_ptr<ISttProvider>(cloud), SttRoutingConfig{});
    CHECK(router.Transcribe(std::vector<float>(1600, 0.1f)) == "local");
    CHECK(cloud->calls == 0);
    CHECK(local->transcribe_calls == 1);
}

TEST_CASE("a router without a cloud stack never uploads regardless of the live sources") {
    // The Linux daemon shape (issue #20 wiring): the sources may report a
    // cloud provider plus consent, but with no cloud instance constructed
    // there is nothing to upload to - every utterance stays local.
    LiveRouting live;
    live.provider = "gnani";
    live.consent = true;
    live.key = "key-1";
    SttRoutingConfig config = Routing(live, "gnani");
    SttRouter router(std::unique_ptr<IInferenceProvider>(new LocalFake()), nullptr,
                     std::move(config));
    CHECK(router.Transcribe(std::vector<float>(1600, 0.1f)) == "local");
    // Consent toggling live on that shape changes nothing either way.
    live.consent = false;
    router.OnUtteranceBegin();
    CHECK(router.Transcribe(std::vector<float>(1600, 0.1f)) == "local");
}

TEST_CASE("store-backed sources follow settings writes without a restart") {
    // The main.cpp wiring shape (issue #20): the routing sources read the
    // same mutex-guarded SettingsStore the settings UI / the daemon's
    // reload write, so a consent revocation or provider switch lands at
    // the next utterance - no restart, no router rebuild.
    const std::string path = lwf_test::TempPath("stt_live_routing.json");
    std::remove(path.c_str());
    SettingsStore store(path);
    store.SetString("stt_provider", "gnani");
    store.SetBool("stt_consent_accepted", true);

    LocalFake* local = new LocalFake();
    CloudFake* cloud = new CloudFake();
    SttRoutingConfig config;
    config.cloud_provider_name = "gnani";
    config.provider_source = [&store] { return store.GetString("stt_provider"); };
    config.consent_source = [&store] { return store.GetBool("stt_consent_accepted"); };
    config.api_key_source = [] { return std::string("key-1"); };
    SttRouter router(std::unique_ptr<IInferenceProvider>(local),
                     std::unique_ptr<ISttProvider>(cloud), std::move(config));
    CHECK(router.Transcribe(std::vector<float>(1600, 0.1f)) == "cloud");
    // The settings UI revokes consent (the write ApplySettings saves).
    store.SetBool("stt_consent_accepted", false);
    router.OnUtteranceBegin();
    CHECK(router.Transcribe(std::vector<float>(1600, 0.1f)) == "local");
    CHECK(cloud->calls == 1);
    // And a provider switch to local lands the same way.
    store.SetString("stt_provider", "local");
    router.OnUtteranceBegin();
    CHECK(router.Transcribe(std::vector<float>(1600, 0.1f)) == "local");
    CHECK(cloud->calls == 1);
    CHECK(local->transcribe_calls == 2);
    std::remove(path.c_str());
}
