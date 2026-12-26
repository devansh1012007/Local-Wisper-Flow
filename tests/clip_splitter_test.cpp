#include <doctest/doctest.h>

#include "stt/cloud/ClipSplitter.h"
#include "core/IVadProvider.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace {

constexpr std::uint32_t kRate = 16000;
constexpr std::size_t kClipFrames = 472000;  // 29500 ms at 16 kHz
constexpr std::size_t kSpanFrames = 1600;     // kQuietSpanMs at 16 kHz

// Fills [begin, begin + frames) with `level`, clipped to the buffer.
void Fill(std::vector<float>& pcm, std::size_t begin, std::size_t frames, float level) {
    for (std::size_t i = begin; i < pcm.size() && i < begin + frames; ++i) {
        pcm[i] = level;
    }
}

// True when every sample of pcm[begin, begin + frames) is at or below the
// shared amplitude floor - i.e. the region is quiet by the kVadAmplitudeFloor
// convention the splitter borrows.
bool QuietRegion(const std::vector<float>& pcm, std::size_t begin, std::size_t frames) {
    if (begin >= pcm.size()) {
        return false;
    }
    for (std::size_t i = begin; i < begin + frames && i < pcm.size(); ++i) {
        if (std::fabs(pcm[i]) > kVadAmplitudeFloor) {
            return false;
        }
    }
    return true;
}

std::vector<float> ConstantAudio(std::size_t samples, float level) {
    return std::vector<float>(samples, level);
}

}  // namespace

TEST_CASE("split lands in the silent gap when a word crosses the cap point") {
    // Issue #37: 56.25 s of audio whose word straddles the old fixed 29.5 s
    // boundary. Speech runs to 28.75 s, a 625 ms silent gap follows, then a
    // loud word starts at 29.375 s - 100 ms before the cap - and runs past
    // it. The fixed-stride splitter cut the word in half; the quiet-point
    // splitter must cut at the end of the gap instead.
    std::vector<float> pcm(900000, 0.0f);
    Fill(pcm, 0, 460000, 0.3f);        // speech 0 .. 28.75 s
    // gap 460000 .. 470000 stays zero
    Fill(pcm, 470000, 12000, 0.5f);   // the word: 29.375 s .. 30.125 s
    Fill(pcm, 482000, 418000, 0.3f);  // speech to the end

    const std::vector<AudioClip> clips = SplitIntoClips(pcm, kRate, 29500);

    REQUIRE(clips.size() == 2);
    // The cut is the exact end of the gap / start of the word: the
    // quietest 100 ms span is the last one fully inside the gap.
    CHECK(clips[0].begin == 0);
    CHECK(clips[0].frames == 470000);
    CHECK(clips[1].begin == 470000);
    CHECK(clips[1].frames == 430000);
    // Both clips stay inside the vendor cap.
    CHECK(clips[0].frames <= kClipFrames);
    CHECK(clips[1].frames <= kClipFrames);
    // The word is not split: it lies entirely in the second clip, and the
    // span before the boundary is quiet.
    CHECK(clips[1].begin <= 470000);
    CHECK(clips[1].begin + clips[1].frames >= 482000);
    CHECK(QuietRegion(pcm, 470000 - kSpanFrames, kSpanFrames));
}

TEST_CASE("split cuts at the exact cap point when nothing near the limit is quiet") {
    // No span in the search window is under the shared amplitude floor, so
    // the least-bad cut is the exact cap point - the fixed-stride behavior
    // the #36 budget-count tests pin (constant audio keeps it).
    const std::vector<AudioClip> loud = SplitIntoClips(ConstantAudio(900000, 0.3f), kRate, 29500);
    REQUIRE(loud.size() == 2);
    CHECK(loud[0] == AudioClip{0, kClipFrames});
    CHECK(loud[1] == AudioClip{kClipFrames, 900000 - kClipFrames});

    // Quiet-but-above-floor audio takes the same fallback: the amplitude
    // floor, not relative quietness, decides what counts as silence.
    const std::vector<AudioClip> murmur =
        SplitIntoClips(ConstantAudio(900000, 0.05f), kRate, 29500);
    REQUIRE(murmur.size() == 2);
    CHECK(murmur[0] == AudioClip{0, kClipFrames});
    CHECK(murmur[1] == AudioClip{kClipFrames, 900000 - kClipFrames});
}

TEST_CASE("audio within the cap stays a single clip; the overflow is the remainder") {
    // Exact fit (the #36 boundary from below): 29.5 s exactly is one clip.
    const std::vector<AudioClip> exact = SplitIntoClips(ConstantAudio(kClipFrames, 0.3f), kRate, 29500);
    REQUIRE(exact.size() == 1);
    CHECK(exact[0] == AudioClip{0, kClipFrames});

    // One frame over with no quiet point: cap clip plus 1-frame remainder.
    const std::vector<AudioClip> over =
        SplitIntoClips(ConstantAudio(kClipFrames + 1, 0.3f), kRate, 29500);
    REQUIRE(over.size() == 2);
    CHECK(over[0] == AudioClip{0, kClipFrames});
    CHECK(over[1] == AudioClip{kClipFrames, 1});
}

TEST_CASE("splitting is deterministic for the same audio") {
    std::vector<float> pcm(900000, 0.0f);
    Fill(pcm, 0, 300000, 0.3f);
    Fill(pcm, 300000, 8000, 0.0005f);  // shallow pause, still under the floor
    Fill(pcm, 308000, 160000, 0.25f);
    // gap 468000 .. 472800
    Fill(pcm, 472800, 427200, 0.4f);

    const std::vector<AudioClip> first = SplitIntoClips(pcm, kRate, 29500);
    const std::vector<AudioClip> second = SplitIntoClips(pcm, kRate, 29500);
    REQUIRE(first.size() == second.size());
    for (std::size_t i = 0; i < first.size(); ++i) {
        CHECK(first[i].begin == second[i].begin);
        CHECK(first[i].frames == second[i].frames);
    }
}

TEST_CASE("clips tile the audio exactly and never exceed the cap") {
    // 87.5 s of alternating 125 ms speech bursts and 125 ms gaps: every
    // search window contains quiet spans, so every boundary lands in a gap.
    std::vector<float> pcm(1400000, 0.0f);
    for (std::size_t begin = 0; begin + 2000 <= pcm.size(); begin += 4000) {
        Fill(pcm, begin, 2000, 0.3f);
    }

    const std::vector<AudioClip> clips = SplitIntoClips(pcm, kRate, 29500);
    REQUIRE(clips.size() >= 3);
    CHECK(clips[0].begin == 0);
    std::size_t end = 0;
    for (std::size_t i = 0; i < clips.size(); ++i) {
        CHECK(clips[i].frames > 0);
        CHECK(clips[i].frames <= kClipFrames);
        CHECK(clips[i].begin == end);  // consecutive, no gaps or overlap
        end = clips[i].begin + clips[i].frames;
        if (i > 0) {
            // Every cut either sits after a fully quiet kQuietSpanMs or is
            // a full-cap fallback cut (no silence near that limit).
            const std::size_t cut = clips[i].begin;
            const bool quiet_before = QuietRegion(pcm, cut - kSpanFrames, kSpanFrames);
            const bool cap_cut = clips[i - 1].frames == kClipFrames;
            const bool boundary_ok = quiet_before || cap_cut;
            CHECK_MESSAGE(boundary_ok,
                          "boundary neither follows a quiet span nor sits at the cap");
        }
    }
    CHECK(end == pcm.size());  // the clips cover every frame exactly once
}

TEST_CASE("a cap smaller than the search window still cuts at the quiet gap") {
    // 1000 ms cap (16000 frames): the 2.5 s search window clamps to the
    // whole clip. Speech 0 .. 0.5 s, gap 0.5 .. 0.75 s, speech on to 2.5 s.
    std::vector<float> pcm(40000, 0.0f);
    Fill(pcm, 0, 8000, 0.3f);
    // gap 8000 .. 12000 stays zero
    Fill(pcm, 12000, 28000, 0.3f);

    const std::vector<AudioClip> clips = SplitIntoClips(pcm, kRate, 1000);

    REQUIRE(clips.size() == 3);
    CHECK(clips[0] == AudioClip{0, 12000});        // cut at the gap end
    CHECK(clips[1] == AudioClip{12000, 16000});    // no quiet near limit: cap cut
    CHECK(clips[2] == AudioClip{28000, 12000});   // remainder
    for (const AudioClip& clip : clips) {
        CHECK(clip.frames <= 16000);
    }
}

TEST_CASE("degenerate inputs yield no clips") {
    CHECK(SplitIntoClips({}, kRate, 29500).empty());
    CHECK(SplitIntoClips(ConstantAudio(16000, 0.3f), 0, 29500).empty());
    CHECK(SplitIntoClips(ConstantAudio(16000, 0.3f), kRate, 0).empty());
}
