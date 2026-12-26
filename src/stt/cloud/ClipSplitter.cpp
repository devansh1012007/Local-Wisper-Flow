#include "stt/cloud/ClipSplitter.h"

#include "core/IVadProvider.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <deque>

namespace {

// Chooses the cut index for the clip that would start at `begin` and is
// capped at `limit` (the first frame that exceeds the cap; `limit` is
// within pcm). Issue #37: instead of cutting at `limit` blindly, search the
// last `search_frames` before `limit` for the quietest `span_frames` span
// and cut at its end.
//
// Deterministic and pure: the scan is a single left-to-right pass with a
// monotonic deque (sliding-window peak), so the cost per boundary is
// bounded by the search window regardless of utterance length. Ties on
// the quietest peak resolve to the latest span so the clip carries the
// most audio that still ends in the pause.
std::size_t ChooseCut(const std::vector<float>& pcm, std::size_t begin, std::size_t limit,
                      std::size_t search_frames, std::size_t span_frames) {
    // The search window is the tail of the would-be clip, clamped to the
    // whole clip when the cap is smaller than the window (tiny-cap case).
    const std::size_t window_begin =
        (limit - begin > search_frames) ? limit - search_frames : begin;
    const std::size_t window_frames = limit - window_begin;
    if (span_frames == 0 || window_frames < span_frames) {
        // No span fits the window: nothing to search, cut at the cap.
        return limit;
    }

    // Sliding-window peak of |pcm| over every candidate span
    // [end - span_frames, end) inside [window_begin, limit). The deque
    // holds sample indices whose amplitudes strictly decrease, so the
    // front is always the span's peak.
    std::deque<std::size_t> peaks;
    float best_peak = 0.0f;
    std::size_t best_end = limit;
    bool found_quietest = false;
    for (std::size_t i = window_begin; i < limit; ++i) {
        const float amplitude = std::fabs(pcm[i]);
        while (!peaks.empty() && std::fabs(pcm[peaks.back()]) <= amplitude) {
            peaks.pop_back();
        }
        peaks.push_back(i);
        const std::size_t end = i + 1;
        while (peaks.front() + span_frames < end) {
            peaks.pop_front();
        }
        if (end - window_begin < span_frames) {
            continue;  // the span is not full yet
        }
        const float peak = std::fabs(pcm[peaks.front()]);
        if (!found_quietest || peak <= best_peak) {
            found_quietest = true;
            best_peak = peak;
            best_end = end;
        }
    }

    // The quietest span is only a safe cut when it is genuinely quiet by
    // the shared amplitude-floor convention. Otherwise the least-bad cut
    // is the exact cap point: never longer than the vendor limit, and
    // identical to the old fixed-stride boundary for silence-free audio.
    if (found_quietest && best_peak <= kVadAmplitudeFloor) {
        return best_end;
    }
    return limit;
}

}  // namespace

std::vector<AudioClip> SplitIntoClips(const std::vector<float>& pcm, std::uint32_t sample_rate,
                                      std::size_t max_clip_ms) {
    std::vector<AudioClip> clips;
    if (pcm.empty() || sample_rate == 0 || max_clip_ms == 0) {
        return clips;
    }
    const std::size_t clip_frames =
        std::max<std::size_t>(1, static_cast<std::size_t>(max_clip_ms * sample_rate / 1000));
    const std::size_t search_frames =
        std::max<std::size_t>(1, static_cast<std::size_t>(kQuietSearchMs * sample_rate / 1000));
    const std::size_t span_frames =
        std::max<std::size_t>(1, static_cast<std::size_t>(kQuietSpanMs * sample_rate / 1000));
    std::size_t begin = 0;
    while (begin < pcm.size()) {
        const std::size_t remaining = pcm.size() - begin;
        if (remaining <= clip_frames) {
            // Exact fit or the final remainder: one clip, no cut.
            clips.push_back(AudioClip{begin, remaining});
            break;
        }
        const std::size_t cut =
            ChooseCut(pcm, begin, begin + clip_frames, search_frames, span_frames);
        clips.push_back(AudioClip{begin, cut - begin});
        begin = cut;
    }
    return clips;
}
