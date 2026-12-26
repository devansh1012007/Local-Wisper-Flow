#pragma once

#include <cstddef>
#include <vector>

class IAudioChunkSink {
public:
    virtual ~IAudioChunkSink() = default;
    virtual void OnAudioChunk(const float* samples, std::size_t frame_count) = 0;
};

class IAudioCapture {
public:
    virtual ~IAudioCapture() = default;

    virtual void Start() = 0;
    virtual void Stop() = 0;
    virtual std::vector<float> GetRecordedAudio() = 0;

    virtual void SetChunkSink(IAudioChunkSink* sink) { (void)sink; }
    virtual float AudioLevel() const { return 0.0f; }
    virtual int SampleRate() const { return 16000; }
    virtual bool DeviceLost() const { return false; }

    // #26 (mic recovery): one-shot device recovery. Returns true when the
    // capture tore its device down and re-initialized it (re-enumerated and
    // re-opened, honouring its configured device selection), so a Start()
    // retry may succeed. The default returns false - implementations without
    // a recovery path keep the pre-#26 single-attempt behavior, and callers
    // must treat a false verdict as "retrying Start() is pointless".
    virtual bool Reinitialize() { return false; }
};
