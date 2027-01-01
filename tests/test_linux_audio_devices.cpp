#include "os/LinuxAudioDevices.h"

#include <doctest/doctest.h>
#include <string>
#include <vector>

using namespace lwf::linuxaudio;

TEST_CASE("ParsePactlSourcesOutput parses Ubuntu 26 PipeWire/PulseAudio sources and skips monitors") {
    const std::string sample = R"(Source #47
	State: SUSPENDED
	Name: alsa_output.pci-0000_00_1f.3.analog-stereo.monitor
	Description: Monitor of Built-in Audio Analog Stereo
	Driver: PipeWire

Source #48
	State: RUNNING
	Name: alsa_input.pci-0000_00_1f.3.analog-stereo
	Description: Built-in Audio Analog Stereo
	Driver: PipeWire

Source #52
	State: IDLE
	Name: alsa_input.usb-C-Media_USB_Audio-00.mono-fallback
	Description: USB PnP Sound Device Mono
	Driver: PipeWire

Source #53
	State: IDLE
	Name: alsa_input.dup
	Description: Built-in Audio Analog Stereo
)";

    const std::vector<std::string> devices = ParsePactlSourcesOutput(sample);
    REQUIRE(devices.size() == 2);
    CHECK(devices[0] == "Built-in Audio Analog Stereo");
    CHECK(devices[1] == "USB PnP Sound Device Mono");
}

TEST_CASE("ParseWpctlStatusOutput parses native PipeWire Audio Sources on Ubuntu 26") {
    const std::string sample = R"(PipeWire 'pipewire-0' [1.4.2, user@ubuntu26]

Audio
 ├─ Devices:
 │      42. Built-in Audio                      [alsa]
 │
 ├─ Sinks:
 │  *   47. Built-in Audio Analog Stereo        [vol: 0.65]
 │
 ├─ Sources:
 │  *   48. Built-in Audio Analog Stereo        [vol: 0.74]
 │      52. USB PnP Sound Device Mono           [vol: 1.00 MUTED]
 │      59. Monitor of Built-in Audio           [vol: 1.00]
 │
 ├─ Filters:
 │      61. Echo Cancel Source
 │
 └─ Streams:
        70. local-wisper-flow

Video
 ├─ Sources:
 │      80. Integrated Webcam
)";

    const std::vector<std::string> devices = ParseWpctlStatusOutput(sample);
    REQUIRE(devices.size() == 2);
    CHECK(devices[0] == "Built-in Audio Analog Stereo");
    CHECK(devices[1] == "USB PnP Sound Device Mono");
}

TEST_CASE("ParseArecordOutput extracts ALSA capture devices") {
    const std::string sample = R"(**** List of CAPTURE Hardware Devices ****
card 0: PCH [HDA Intel PCH], device 0: ALC257 Analog [ALC257 Analog]
card 1: Device [USB PnP Sound Device], device 0: USB Audio [USB PnP Sound Device]
)";

    const std::vector<std::string> devices = ParseArecordOutput(sample);
    REQUIRE(devices.size() == 2);
    CHECK(devices[0] == "HDA Intel PCH: ALC257 Analog");
    CHECK(devices[1] == "USB PnP Sound Device");
}

TEST_CASE("EnumerateLinuxCaptureDevices falls back pactl -> wpctl -> arecord cleanly") {
    std::vector<std::string> calls;
    auto runner_wpctl = [&](const lwf::process::Command& cmd, const std::string&, int) {
        calls.push_back(cmd.executable);
        lwf::process::RunResult r;
        if (cmd.executable == "pactl") {
            r.launched = false;
            return r;
        }
        if (cmd.executable == "wpctl") {
            r.launched = true;
            r.exit_code = 0;
            r.output = "Audio\n ├─ Sources:\n │  *  48. Blue Yeti Stereo [vol: 0.80]\n";
            return r;
        }
        return r;
    };
    const auto devs1 = EnumerateLinuxCaptureDevices(runner_wpctl, 1000);
    REQUIRE(devs1.size() == 1);
    CHECK(devs1[0] == "Blue Yeti Stereo");
    REQUIRE(calls.size() == 2);
    CHECK(calls[0] == "pactl");
    CHECK(calls[1] == "wpctl");

    calls.clear();
    auto runner_arecord = [&](const lwf::process::Command& cmd, const std::string&, int) {
        calls.push_back(cmd.executable);
        lwf::process::RunResult r;
        r.launched = true;
        r.exit_code = 0;
        if (cmd.executable == "arecord") {
            r.output = "card 2: Mic [Rode NT-USB], device 0: USB Audio [USB Audio]\n";
        }
        return r;
    };
    const auto devs2 = EnumerateLinuxCaptureDevices(runner_arecord, 1000);
    REQUIRE(devs2.size() == 1);
    CHECK(devs2[0] == "Rode NT-USB: USB Audio");
    REQUIRE(calls.size() == 3);

    CHECK(EnumerateLinuxCaptureDevices(nullptr, 1000).empty());
}
