#pragma once

// Linux capture-device enumeration fallback for Ubuntu 24.04 / 26.04 desktops
// (PipeWire + PulseAudio + ALSA).
//
// In LWF_BUILD_FULL builds, lwf::audio::EnumerateCaptureDevices() (miniaudio)
// is authoritative because MiniaudioCapture::OpenDevice() matches those exact
// device names. In light builds (LWF_BUILD_FULL=OFF) — or when miniaudio
// returns an empty list on a PipeWire desktop — the TUI mic picker falls back
// to this Linux-native probe so users on Ubuntu 26.04 can still browse and
// select their microphone instead of guessing a device name by hand.
//
// Every parser is pure (string -> vector<string>) and the enumerator takes an
// injectable lwf::process::Runner so all paths are unit-tested headless.

#include "os/LinuxProcess.h"

#include <string>
#include <vector>

namespace lwf::linuxaudio {

// Parses `pactl list sources` output (works on PulseAudio and Ubuntu 24/26
// pipewire-pulse). Skips output monitor sources (*.monitor), prefers human
// Description (matching miniaudio's PulseAudio backend names), and deduplicates
// while preserving order.
std::vector<std::string> ParsePactlSourcesOutput(const std::string& output);

// Parses `wpctl status` output (native PipeWire / WirePlumber on Ubuntu 24/26,
// works even when pulseaudio-utils / pactl is not installed). Extracts capture
// device names from the Audio -> Sources section, stripping tree glyphs, node
// IDs, default-device '*' markers, and trailing '[vol: ...]' tags.
std::vector<std::string> ParseWpctlStatusOutput(const std::string& output);

// Parses `arecord -l` output as a last-resort ALSA capture-device fallback.
std::vector<std::string> ParseArecordOutput(const std::string& output);

// Probes PipeWire/PulseAudio/ALSA in order: `pactl list sources`, then
// `wpctl status`, then `arecord -l`. Returns the first non-empty list, or {}
// if no tool is available or no capture devices are present.
std::vector<std::string> EnumerateLinuxCaptureDevices(
    lwf::process::Runner runner = lwf::process::RealRunner(),
    int timeout_ms = 2000);

}  // namespace lwf::linuxaudio
