// #23 regression pin: LocalProviderStack must forward the streaming prompt.
//
// The class used to exist as two byte-identical inline copies in src/main.cpp
// (the _WIN32 block and the Linux daemon block), and neither overrode
// TranscribeWithPrompt - so the IInferenceProvider default silently dropped
// the prompt and called Transcribe(audio). Every streamed segment reached
// local Whisper without the previous text (punctuation, casing, names across
// pauses). The fix is one override forwarding to stt_.TranscribeWithPrompt;
// the merge itself stays in LocalWhisperProvider.
//
// This file compiles the extracted header directly against the shared test
// fakes. FakeStt::prompts already records every forwarded prompt; this
// change also added FakeStt::last_audio (recorded on the same single
// caller-thread contract as prompts) so the audio side of "verbatim" can be
// pinned too. The last two cases are source-as-text checks in the D-9
// convention (LWF_SOURCE_DIR, like tests/test_fix_ft.cpp): the header must
// not grow transcript logging (the privacy gate: transcripts only via the
// Log opt-in double gate, never from a provider adapter), and main.cpp must
// not re-grow an inline copy that can drift from the shared definition.

#include "Fakes.h"

#include "stt/LocalProviderStack.h"

#include <doctest/doctest.h>
#include <cstddef>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace lwf_test;

std::string ReadSourceFile(const std::string& relative) {
    const std::string path = std::string(LWF_SOURCE_DIR) + "/" + relative;
    INFO("path=", path);
    std::ifstream file(path);
    REQUIRE(file.is_open());
    std::ostringstream stream;
    stream << file.rdbuf();
    const std::string text = stream.str();
    REQUIRE_FALSE(text.empty());
    return text;
}

std::size_t CountOccurrences(const std::string& text, const std::string& needle) {
    std::size_t count = 0;
    std::size_t pos = text.find(needle);
    while (pos != std::string::npos) {
        ++count;
        pos = text.find(needle, pos + needle.size());
    }
    return count;
}

}  // namespace

TEST_CASE("TranscribeWithPrompt forwards the prompt and the audio verbatim (#23)") {
    FakeStt stt;
    stt.transcript = "Hello world.";
    PassthroughLlm llm;
    LocalProviderStack stack(stt, llm);

    const std::vector<float> audio{0.25f, -0.5f, 1.0f, 0.125f};
    const std::string result = stack.TranscribeWithPrompt(audio, "Hello world. The user said");

    // The stt provider's reply comes back unchanged through the adapter.
    CHECK(result == stt.transcript);
    // The prompt reached the stt provider: with the pre-fix default the
    // base class dropped it and prompts stayed empty while the audio was
    // still transcribed - exactly the silent regression this pins.
    REQUIRE(stt.prompts.size() == 1);
    CHECK(stt.prompts[0] == "Hello world. The user said");
    // The audio vector itself was forwarded, not emptied or re-sliced.
    CHECK(stt.last_audio == audio);
    // One stt call - the wrapper delegated instead of re-implementing.
    CHECK(stt.transcribe_count.load() == 1);
}

TEST_CASE("plain Transcribe still forwards to the stt provider without a prompt") {
    FakeStt stt;
    stt.transcript = "one-shot text";
    PassthroughLlm llm;
    LocalProviderStack stack(stt, llm);

    const std::vector<float> audio{0.5f, -0.5f, 0.25f};
    CHECK(stack.Transcribe(audio) == stt.transcript);
    CHECK(stt.transcribe_count.load() == 1);
    // The one-shot path never touches the prompt entry point.
    CHECK(stt.prompts.empty());
}

TEST_CASE("ProcessText still routes to the llm provider") {
    FakeStt stt;
    ScriptedLlm llm;
    llm.reply = "cleaned text";
    LocalProviderStack stack(stt, llm);

    CHECK(stack.ProcessText("raw text", "fix punctuation") == "cleaned text");
    CHECK(llm.call_count == 1);
    CHECK(llm.last_text == "raw text");
    CHECK(llm.last_prompt == "fix punctuation");
}

TEST_CASE("the LocalProviderStack header adds no transcript logging (#23)") {
    const std::string header = ReadSourceFile("src/stt/LocalProviderStack.h");

    // The adapter is a pure forwarder. Transcripts may only ever be written
    // through the Log opt-in double gate (engine flag + Log opt-in + Debug
    // level), never from a provider wrapper, so the header must carry no
    // Log dependency at all.
    CHECK(header.find("#include \"core/Log.h\"") == std::string::npos);
    CHECK(header.find("lwf::Log") == std::string::npos);
    CHECK(header.find("Log::Transcript") == std::string::npos);
}

TEST_CASE("main.cpp carries no inline LocalProviderStack copy (#23)") {
    const std::string main_cpp = ReadSourceFile("src/main.cpp");
    const std::string header = ReadSourceFile("src/stt/LocalProviderStack.h");

    // The class definition lives in the shared header only - the two
    // platform blocks include it instead of re-declaring it, so the
    // Windows and Linux wirings cannot drift apart again (the duplication
    // is what let the missing override hide until #23).
    CHECK(main_cpp.find("class LocalProviderStack") == std::string::npos);
    INFO("includes=", CountOccurrences(main_cpp, "#include \"stt/LocalProviderStack.h\""));
    CHECK(CountOccurrences(main_cpp, "#include \"stt/LocalProviderStack.h\"") == 2);
    CHECK(header.find("class LocalProviderStack final : public IInferenceProvider") !=
          std::string::npos);
}
