#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

// A half-open slice [begin, begin + frames) of the source PCM buffer.
struct AudioClip {
    std::size_t begin = 0;
    std::size_t frames = 0;

    bool operator==(const AudioClip& other) const {
        return begin == other.begin && frames == other.frames;
    }
};

// Issue #37 quiet-point search tuning: when a clip's content would exceed
// the cap, the splitter scans the last kQuietSearchMs of the would-be clip
// for the quietest kQuietSpanMs span and cuts at that span's end, so the
// boundary lands in a pause instead of mid-word.
inline constexpr std::size_t kQuietSearchMs = 2500;
inline constexpr std::size_t kQuietSpanMs = 100;

// Splits pcm into consecutive clips of at most max_clip_ms milliseconds
// (at the given sample rate). An empty buffer yields no clips; the last
// clip is the short remainder. A clip is never longer than the cap.
//
// Issue #37: the boundary between two clips is no longer a fixed stride.
// When the remaining audio no longer fits one clip, the splitter searches
// the tail of the would-be clip (the last kQuietSearchMs before the cap
// point) for the span of kQuietSpanMs with the lowest peak amplitude and
// cuts at that span's end; a span counts as quiet only under the shared
// kVadAmplitudeFloor convention. When nothing near the limit is quiet, the
// least-bad cut is the exact cap point (the previous fixed-stride
// behavior), so the #36 budget/exact-fit counting semantics are unchanged
// for silence-free audio.
std::vector<AudioClip> SplitIntoClips(const std::vector<float>& pcm, std::uint32_t sample_rate,
                                      std::size_t max_clip_ms);
