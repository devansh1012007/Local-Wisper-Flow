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

    // Issue #47 (pre-roll): open the capture device for ROLLING capture.
    // While rolling the device stays open BETWEEN dictations and keeps
    // delivering audio chunks to the chunk sink (so the engine can keep the
    // last preroll_ms of audio in an in-memory pre-roll ring), while NOTHING
    // accumulates in the session recording - the session audio is owned by
    // the engine while rolling, and pre-roll audio is never written to disk.
    // Calling this on an already-running device keeps it running and only
    // closes the session-recording side. Returns true when rolling capture is
    // active; false when this capture has no rolling path, in which case the
    // caller keeps its classic flow (Start() per session, Stop() at session
    // end) and the pre-roll ring simply stays empty. The default returns
    // false without touching the device.
    virtual bool BeginRolling() { return false; }
};
