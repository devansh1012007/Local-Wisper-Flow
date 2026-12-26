#include "audio/CaptureDevices.h"

#ifdef LWF_BUILD_FULL
#include "miniaudio.h"
#endif

namespace lwf::audio {

#ifdef LWF_BUILD_FULL
// #48: moved verbatim from src/cli/Mains.cpp (#30), so setup, doctor and
// the TUI pickers share one enumeration instead of a private app-only
// helper. Mirrors the enumeration in MiniaudioCapture's ctor; the device
// ids stay owned by the context, so only the names cross this boundary.
std::vector<std::string> EnumerateCaptureDevices() {
    std::vector<std::string> names;
    ma_context context;
    if (ma_context_init(nullptr, 0, nullptr, &context) != MA_SUCCESS) {
        return names;
    }
    ma_device_info* capture_infos = nullptr;
    ma_uint32 capture_count = 0;
    if (ma_context_get_devices(&context, nullptr, nullptr, &capture_infos,
                               &capture_count) == MA_SUCCESS) {
        for (ma_uint32 i = 0; i < capture_count; ++i) {
            names.emplace_back(capture_infos[i].name);
        }
    }
    ma_context_uninit(&context);
    return names;
}
#else
// Light build: no miniaudio, so no enumeration. An empty list is the
// honest degrade callers already understand (the TUI keeps the free-text
// editor, doctor emits no mic_device rows).
std::vector<std::string> EnumerateCaptureDevices() {
    return {};
}
#endif

}  // namespace lwf::audio
