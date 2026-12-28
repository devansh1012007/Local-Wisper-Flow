#pragma once

#include <string>
#include <vector>

// #48 (mic picker): the portable capture-device enumeration seam. Doctor
// (#30), setup's mic test and the settings TUI's mic picker all need the
// capture device names; the enumeration itself is miniaudio (FULL-build
// only), so it lives behind this one function instead of an app-only
// helper in src/cli/Mains.cpp.
//
// FULL builds (LWF_BUILD_FULL) enumerate through a miniaudio context -
// the same call MiniaudioCapture's ctor uses to resolve mic_device. Light
// builds return an EMPTY list (the honest degrade): callers must treat
// "empty" as "enumeration unavailable" and fall back to their free-text
// path, never as "the machine has no microphones".
namespace lwf::audio {

std::vector<std::string> EnumerateCaptureDevices();

}  // namespace lwf::audio
