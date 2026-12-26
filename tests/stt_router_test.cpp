#include <doctest/doctest.h>

#include "Fakes.h"
#include "core/SttRouter.h"
#include "core/SettingsStore.h"
#include "stt/cloud/GnaniContract.h"
#include "stt/cloud/GnaniProvider.h"
#include "test_env.h"

#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

namespace {

using namespace lwf_test;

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

// ---------------------------------------------------------------------------
// Issue #35: a cancel that arrives just before the request must survive.
// TranscribeWithPrompt used to reset cancel_requested_ on entry, so a cancel
// posted between OnUtteranceBegin and the request was erased and the upload
// happened anyway. The fix mirrors LocalWhisperProvider's generation counter
// (R17-2): RequestCancel bumps a generation, the utterance's token is
// snapshotted in OnUtteranceBegin, and a call is cancelled iff the generation
// moved past the token - so a pre-request cancel is honoured, a mid-flight
// cancel still aborts, and the next utterance starts clean.
// ---------------------------------------------------------------------------

TEST_CASE("a cancel posted after utterance begin but before the request stops the upload (#35)") {
    RouterHarness h("gnani", true, "key-1");
    h.router.OnUtteranceBegin();
    // The issue's literal race: the cancel lands between the utterance begin
    // and the transcribe call (the streaming tail / one-shot window).
    h.router.RequestCancel();
    CHECK(h.router.TranscribeWithPrompt(std::vector<float>(1600, 0.1f), "ctx").empty());
    // No upload, and no local re-run: a cancelled dictation is discarded.
    CHECK(h.cloud->calls == 0);
    CHECK(h.local->prompt_calls == 0);
    CHECK(h.local->transcribe_calls == 0);
}

TEST_CASE("a cancel posted before the first request is honoured too (#35)") {
    RouterHarness h("gnani", true, "key-1");
    // No utterance begin yet: the initial token still guards the very first
    // call (the entry reset used to erase this cancel as well).
    h.router.RequestCancel();
    CHECK(h.router.Transcribe(std::vector<float>(1600, 0.1f)).empty());
    CHECK(h.cloud->calls == 0);
    CHECK(h.local->transcribe_calls == 0);
}

TEST_CASE("a cancel that lands mid-flight returns an empty transcript with no local re-run (#35)") {
    RouterHarness h("gnani", true, "key-1");
    h.router.OnUtteranceBegin();
    // The scripted cloud call is the in-flight window: the cancel lands while
    // the provider works, and the polled check the router handed down (the
    // one the provider loop consults between clips) must report it.
    h.cloud->script = [&h]() {
        h.router.RequestCancel();
        SttTranscription result;
        result.cancelled = h.cloud->last_cancel_check != nullptr && h.cloud->last_cancel_check();
        if (result.cancelled) {
            result.error = SttErrorCategory::Cancelled;
        } else {
            result.success = true;
            result.text = "cloud";
        }
        return result;
    };
    CHECK(h.router.Transcribe(std::vector<float>(1600, 0.1f)).empty());
    CHECK(h.cloud->calls == 1);
    CHECK(h.local->transcribe_calls == 0);
}

TEST_CASE("a cancel holds for the rest of the utterance and the next one starts clean (#35)") {
    RouterHarness h("gnani", true, "key-1");
    h.router.OnUtteranceBegin();
    h.router.RequestCancel();
    CHECK(h.router.Transcribe(std::vector<float>(1600, 0.1f)).empty());
    // A later call of the SAME utterance stays cancelled: the reset moved to
    // the utterance boundary (OnUtteranceBegin), so the old per-call entry
    // reset can no longer re-arm an upload mid-utterance.
    CHECK(h.router.TranscribeWithPrompt(std::vector<float>(1600, 0.1f), "ctx").empty());
    CHECK(h.cloud->calls == 0);
    CHECK(h.local->transcribe_calls == 0);
    CHECK(h.local->prompt_calls == 0);
    // The next utterance snapshots the bumped generation in its begin and
    // transcribes normally - the generation reset of the fix.
    h.router.OnUtteranceBegin();
    CHECK(h.router.Transcribe(std::vector<float>(1600, 0.1f)) == "cloud");
    CHECK(h.cloud->calls == 1);
    CHECK(h.local->transcribe_calls == 0);
}

TEST_CASE("a pre-request cancel never enters the transport in the full chain (#35)") {
    // Full production chain: router -> GnaniProvider -> scripted transport
    // (the tests/test_fix_fg.cpp W07-2 shape). The step is armed to abort
    // once entered, so entering at all would mean the upload started; the
    // pin is that the pre-request cancel keeps it from ever starting.
    ScriptedHttpStep step;
    step.abort_on_cancel = true;
    step.body = R"({"transcript":"clip"})";
    ScriptedHttpTransport transport({step});
    GnaniProviderSettings settings;
    settings.api_key_id = "stt-key-id";

    LiveRouting live;
    SttRouter router(std::unique_ptr<IInferenceProvider>(new LocalFake()),
                     std::unique_ptr<ISttProvider>(new GnaniProvider(transport, settings)),
                     Routing(live, "gnani"));
    router.OnUtteranceBegin();
    // The cancel lands just before the request - the upload must not start.
    router.RequestCancel();
    CHECK(router.Transcribe(std::vector<float>(16000, 0.3f)).empty());
    CHECK(transport.entered() == 0);
    CHECK(transport.Requests().empty());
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

// ---------------------------------------------------------------------------
// Issue #55: the Linux daemon's cloud wiring shape, end to end. main.cpp's
// LWF_HAVE_CURL block constructs a real GnaniProvider over the transport and
// hands SttRouter live sources reading the SettingsStore the SIGHUP reload
// writes (provider/consent) plus the env-read key source. This pins that
// exact shape with the production provider - the request that leaves is a
// real vendor request (GnaniContract host/path), and the store/key edits
// the daemon applies mid-run gate the next utterance. The transport is the
// scripted fake (the wire itself stays CI territory, the same honest split
// WindowsHttpClient's tests have); everything above it is the production
// chain.
// ---------------------------------------------------------------------------
TEST_CASE("#55: the daemon wiring shape routes and gates a real provider end to end") {
    const std::string path = lwf_test::TempPath("stt_daemon_shape.json");
    std::remove(path.c_str());
    SettingsStore store(path);
    store.SetString("stt_provider", "gnani");
    store.SetBool("stt_consent_accepted", true);
    // The daemon's api_key_source reads the vendor env var live per
    // utterance; the test models that with a mutable string instead of
    // mutating the environment (setenv from parallel tests is racy).
    std::string api_key = "key-1";

    ScriptedHttpStep step;
    step.body = R"({"transcript":"clip"})";
    ScriptedHttpTransport transport({step, step, step});
    GnaniProviderSettings gnani_settings;
    gnani_settings.api_key_id = "key-id-1";

    SttRoutingConfig config;
    config.cloud_provider_name = "gnani";
    config.provider_source = [&store] { return store.GetString("stt_provider"); };
    config.consent_source = [&store] { return store.GetBool("stt_consent_accepted"); };
    config.api_key_source = [&api_key] { return api_key; };
    SttRouter router(
        std::unique_ptr<IInferenceProvider>(new LocalFake()),
        std::unique_ptr<ISttProvider>(new GnaniProvider(transport, gnani_settings)),
        std::move(config));

    // All inputs allow: the utterance goes through the real provider, and the
    // request that leaves carries the documented vendor contract.
    CHECK(router.Transcribe(std::vector<float>(16000, 0.3f)) == "clip");
    REQUIRE(transport.Requests().size() == 1);
    CHECK(transport.Requests()[0].host == GnaniContract::kHost);
    CHECK(transport.Requests()[0].path == GnaniContract::kPath);

    // The daemon's SIGHUP reload rewrites the same store these sources read:
    // revoking consent stops the uploads at the next utterance.
    store.SetBool("stt_consent_accepted", false);
    router.OnUtteranceBegin();
    CHECK(router.Transcribe(std::vector<float>(16000, 0.3f)) == "local");
    CHECK(transport.Requests().size() == 1);  // no second upload

    // Consent re-granted but the key gone from the environment: local.
    store.SetBool("stt_consent_accepted", true);
    router.OnUtteranceBegin();
    api_key.clear();
    CHECK(router.Transcribe(std::vector<float>(16000, 0.3f)) == "local");
    CHECK(transport.Requests().size() == 1);

    // The key returns: cloud again, no restart involved.
    api_key = "key-2";
    router.OnUtteranceBegin();
    CHECK(router.Transcribe(std::vector<float>(16000, 0.3f)) == "clip");
    CHECK(transport.Requests().size() == 2);
    std::remove(path.c_str());
}
