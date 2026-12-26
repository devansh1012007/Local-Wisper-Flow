#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

class IAudioCapture {
public:
    virtual ~IAudioCapture() = default;

    virtual void Start() = 0;
    virtual void Stop() = 0;

    // Issue #31 (VAD off the real-time audio thread): the capture's session
    // recording contract moved to the CONSUMER. The real-time callback only
    // pushes frames into the preallocated SPSC transport ring (AudioRing.h);
    // whoever wants the audio drains it through DrainAudio() and accumulates
    // it on its own thread - the engine worker for dictation sessions, the
    // VAD calibrator for its phases, the setup mic test for its sample
    // window. This method stays on the interface for callers that predate
    // the transport; captures without a recording side return empty.
    virtual std::vector<float> GetRecordedAudio() { return {}; }

    // Issue #31: worker-side drain of the real-time transport ring. Pops up
    // to `max_samples` frames (oldest first) into `dst` and returns the
    // count read; 0 means the transport is empty. The drain is the ONLY
    // consumer of the ring, so a capture driven by one drainer must keep all
    // its drains serialized (the engine does this with drain_mutex_ around
    // every call). The default returns 0 - captures without a transport
    // (test stubs, the light build's null capture) deliver no audio.
    virtual std::size_t DrainAudio(float* dst, std::size_t max_samples) {
        (void)dst;
        (void)max_samples;
        return 0;
    }

    // Issue #31: preallocate/grow the real-time transport ring so a worker
    // stall of up to `capacity_ms` of audio (a max_recording-length session
    // ending while a rolling mic keeps delivering) cannot drop frames. The
    // engine calls this at construction with its max_recording_ms so the
    // bound follows the setting. Contract: only call while the device is
    // NOT running - the ring is rebuilt here, and the real-time callback
    // writes it. The default is a no-op.
    virtual void ReserveAudioTransportMs(int capacity_ms) { (void)capacity_ms; }

    // Issue #31: frames the real-time side dropped because the transport
    // ring was full (the observable "worker fell behind" counter - monotonic,
    // no reset). The default reports none.
    virtual std::uint64_t DroppedAudioFrames() const { return 0; }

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
    // delivering audio through the transport ring (so the engine can keep
    // the last preroll_ms of audio in an in-memory pre-roll ring), while
    // NOTHING accumulates on the capture side - the session audio is owned
    // by the engine while rolling, and pre-roll audio is never written to
    // disk. Calling this on an already-running device keeps it running and
    // only closes the session-recording side. Returns true when rolling
    // capture is active; false when this capture has no rolling path, in
    // which case the caller keeps its classic flow (Start() per session,
    // Stop() at session end) and the pre-roll ring simply stays empty. The
    // default returns false without touching the device.
    virtual bool BeginRolling() { return false; }

    // #48 (mic picker): re-target the configured device selection onto
    // `device_name` ("" = the session default) and re-open the capture on
    // it - the live-switch seam behind the daemon's SIGHUP reload of a
    // changed mic_device. Implementations that support switching route
    // through their Reinitialize() and return its verdict; the default
    // returns false so captures without a selection concept (the light
    // build's null capture, test stubs) keep their device untouched and
    // callers can report the switch as not applied. Same contract as
    // Reinitialize(): only call while the device is NOT running.
    virtual bool SetDeviceName(const std::string& device_name) {
        (void)device_name;
        return false;
    }
};
