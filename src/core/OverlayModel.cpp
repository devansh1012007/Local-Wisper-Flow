#include "core/OverlayModel.h"

#include <algorithm>

namespace OverlayModel {

Visual VisualFor(PillState state, const std::string& message) {
    Visual visual;
    visual.state = state;
    switch (state) {
        case PillState::Hidden:
            visual.visible = false;
            break;
        case PillState::Ready:
        case PillState::Listening:
        case PillState::Thinking:
        case PillState::Paused:
        case PillState::Sleeping:
        case PillState::Waking:
            visual.visible = true;
            break;
        case PillState::Done:
            visual.visible = true;
            visual.dwell_after_ms = 600;
            break;
        case PillState::Attention:
            visual.visible = true;
            visual.message = message;
            visual.dwell_after_ms = 6000;
            break;
    }
    return visual;
}

std::string TailFitUtf8(const std::string& text,
                        float max_width,
                        const std::function<float(const std::string&)>& measure,
                        const std::string& ellipsis) {
    if (text.empty() || max_width <= 0.0f || !measure) {
        return {};
    }
    if (measure(text) <= max_width) {
        return text;
    }
    std::vector<std::size_t> starts;
    starts.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if ((static_cast<unsigned char>(text[i]) & 0xC0) != 0x80) {
            starts.push_back(i);
        }
    }
    if (starts.empty()) {
        return {};
    }
    // Binary search for the smallest index lo where ellipsis + text[starts[lo]..] fits.
    std::size_t lo = 0;
    std::size_t hi = starts.size();
    while (lo < hi) {
        const std::size_t mid = lo + (hi - lo) / 2;
        const std::string cand = ellipsis + text.substr(starts[mid]);
        if (measure(cand) <= max_width) {
            hi = mid;
        } else {
            lo = mid + 1;
        }
    }
    if (lo >= starts.size()) {
        return measure(ellipsis) <= max_width ? ellipsis : std::string();
    }
    return ellipsis + text.substr(starts[lo]);
}

WaveformRing::WaveformRing(std::size_t capacity) : buffer_(capacity, 0.0f) {}

void WaveformRing::Push(float level) {
    buffer_[head_] = level;
    head_ = (head_ + 1) % buffer_.size();
    if (filled_ < buffer_.size()) {
        ++filled_;
    }
}

std::vector<float> WaveformRing::Snapshot() const {
    std::vector<float> snapshot;
    snapshot.reserve(filled_);
    const std::size_t start = filled_ < buffer_.size() ? 0 : head_;
    for (std::size_t i = 0; i < filled_; ++i) {
        snapshot.push_back(buffer_[(start + i) % buffer_.size()]);
    }
    return snapshot;
}

std::size_t WaveformRing::Size() const {
    return filled_;
}

Rect PillPosition(const Rect& work_area, int pill_width, int pill_height, int margin,
                  double dpi_scale) {
    const int scaled_width = static_cast<int>(static_cast<double>(pill_width) * dpi_scale);
    const int scaled_height = static_cast<int>(static_cast<double>(pill_height) * dpi_scale);
    const int scaled_margin = static_cast<int>(static_cast<double>(margin) * dpi_scale);
    Rect position;
    position.width = scaled_width;
    position.height = scaled_height;
    position.x = work_area.x + (work_area.width - scaled_width) / 2;
    position.x = std::max(position.x, work_area.x);
    position.y = work_area.y + work_area.height - scaled_height - scaled_margin;
    position.y = std::max(position.y, work_area.y);
    return position;
}

Rect ClampPosition(const Rect& work_area, int x, int y, int width, int height) {
    Rect position;
    position.width = width;
    position.height = height;
    const int max_x = std::max(work_area.x, work_area.x + work_area.width - width);
    const int max_y = std::max(work_area.y, work_area.y + work_area.height - height);
    position.x = std::clamp(x, work_area.x, max_x);
    position.y = std::clamp(y, work_area.y, max_y);
    return position;
}

}  // namespace OverlayModel
