// M26: readable names and macro categories for capture ports and ALSA devices.
#include "audio/port_labels.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace baccan::audio;

TEST_CASE("Port labels: PipeWire capture ports read as device + channel", "[m26][ports]") {
    const auto l = describe_port("alsa_input.usb-Focusrite_Scarlett_Solo_USB_Y7FW25Z1A1FEFA-00.Direct__Direct__source:capture_FL", "");
    CHECK(l.category == SourceCategory::Hardware);
    CHECK(l.device_label == "Focusrite Scarlett Solo USB");
    CHECK(l.channel_label == "Left");
    CHECK(l.channel_index == 0);
    const auto r = describe_port("alsa_input.usb-Focusrite_Scarlett_Solo_USB_Y7FW25Z1A1FEFA-00.Direct__Direct__source:capture_FR", "");
    CHECK(r.channel_label == "Right");
    CHECK(r.device_id == l.device_id);
    // the JACK alias carries the nickname PipeWire shows in other applications
    const auto a = describe_port("alsa_input.pci-0000_c5_00.6.analog-stereo:capture_FL", "ALC245 Analog:capture_FL");
    CHECK(a.device_label == "ALC245 Analog");
    // without an alias the PCI name is generic but readable
    const auto b = describe_port("alsa_input.pci-0000_c5_00.6.analog-stereo:capture_FL", "");
    CHECK(b.device_label == "Built-in audio (analog)");
    const auto m = describe_port("alsa_input.usb-Sony_Interactive_Entertainment_DualSense_Wireless_Controller-00.HiFi__Mic__source:capture_MONO", "");
    CHECK(m.channel_label == "Mono");
    CHECK(m.device_label == "Sony Interactive Entertainment DualSense Wireless Controller");
    const auto aux = describe_port("alsa_input.hw_Controller_0:capture_AUX1", "DualSense Wireless Controller:capture_AUX1");
    CHECK(aux.channel_label == "Input 2");
}

TEST_CASE("Port labels: categories separate microphones, loopback, apps, cameras and helpers", "[m26][ports]") {
    CHECK(describe_port("alsa_output.pci-0000_c5_00.6.analog-stereo:monitor_FL", "ALC245 Analog:monitor_FL").category ==
          SourceCategory::OutputMonitor);
    CHECK(describe_port("alsa_output.pci-0000_c5_00.6.analog-stereo:monitor_FL", "ALC245 Analog:monitor_FL").device_label ==
          "Monitor of ALC245 Analog");
    CHECK(describe_port("v4l2_input.pci-0000_c7_00.0-usb-0_4.3_1.0:capture_1", "").category == SourceCategory::Video);
    CHECK(describe_port("Firefox:output_FL", "").category == SourceCategory::Application);
    CHECK(describe_port("Firefox:output_FL", "").device_label == "Firefox");
    CHECK(describe_port("alsa_input.usb-Sony_X-00.HiFi__Mic__source.split:monitor_AUX0", "").category == SourceCategory::Virtual);
    const auto sys = describe_port("system:capture_1", "");
    CHECK(sys.category == SourceCategory::Hardware);
    CHECK(sys.device_label == "System capture");
    CHECK(sys.channel_label == "Input 1");
    CHECK(std::string(source_category_label(SourceCategory::Hardware)) == "Microphones and audio interfaces");
}

TEST_CASE("Port labels: PipeWire's JACK layer names clients after the device", "[m26][ports]") {
    const auto mic = describe_port("Scarlett Solo (3rd Gen.) Direct Scarlett Solo USB:capture_FL", "");
    CHECK(mic.category == SourceCategory::Hardware);
    CHECK(mic.device_label == "Scarlett Solo (3rd Gen.) Direct Scarlett Solo USB");
    CHECK(mic.channel_label == "Left");
    const auto mon = describe_port("Ryzen HD Audio Controller Stereo analogico:monitor_FL", "");
    CHECK(mon.category == SourceCategory::OutputMonitor);
    CHECK(mon.device_label == "Monitor of Ryzen HD Audio Controller Stereo analogico");
    CHECK(describe_port("Firefox:output_FL", "").category == SourceCategory::Application);
    CHECK(describe_port("Split DualSense wireless controller (PS5) Internal Microphone:monitor_AUX0", "").category ==
          SourceCategory::Virtual);
    CHECK(describe_port("Scarlett Solo (3rd Gen.) Direct Scarlett Solo USB:playback_FL", "").category ==
          SourceCategory::Hardware);
    // a device's capture ports and its monitor ports are two sources
    const auto devices = group_ports({describe_port("DualSense:capture_AUX0", ""), describe_port("DualSense:monitor_AUX0", "")});
    CHECK(devices.size() == 2);
}

TEST_CASE("Port labels: devices are grouped, ordered and told apart", "[m26][ports]") {
    std::vector<SourcePort> ports;
    for (const char* n : {"alsa_output.a:monitor_FL", "alsa_input.usb-Mic_One-00.x:capture_FR", "alsa_input.usb-Mic_One-00.x:capture_FL",
                          "Firefox:output_FL", "alsa_input.usb-Mic_One-01.x:capture_MONO"}) {
        ports.push_back(describe_port(n, ""));
    }
    const auto devices = group_ports(ports);
    REQUIRE(devices.size() == 4);
    CHECK(devices[0].category == SourceCategory::Hardware);
    CHECK(devices[0].channels.size() == 2);
    CHECK(devices[0].channels[0].channel_label == "Left"); // sorted by channel
    CHECK(devices[0].has_stereo_pair());
    CHECK_FALSE(devices[1].has_stereo_pair());
    CHECK(devices[0].label == "Mic One");       // two devices with the same label are told apart
    CHECK(devices[1].label == "Mic One (2)");
    CHECK(devices[2].category == SourceCategory::Application);
    CHECK(devices[3].category == SourceCategory::OutputMonitor); // loopback last (after apps)
}

TEST_CASE("Port labels: short labels for a stored setting", "[m26][ports]") {
    CHECK(short_port_label("alsa_input.pci-0000_c5_00.6.analog-stereo:capture_FR", "ALC245 Analog:capture_FR") ==
          "ALC245 Analog · Right");
    CHECK(short_port_label("", "") == "");
}

TEST_CASE("ALSA list: one entry per card, the system defaults, no plumbing", "[m26][ports]") {
    struct Hint { const char* name; const char* desc; };
    const Hint hints[] = {
        {"null", "Discard all samples (playback) or generate zero samples (capture)"},
        {"lavrate", "Rate Converter Plugin Using Libav/FFmpeg Library"},
        {"jack", "JACK Audio Connection Kit"},
        {"pipewire", "PipeWire Sound Server"},
        {"pulse", "PulseAudio Sound Server"},
        {"default", "Default ALSA Output (currently PipeWire Media Server)"},
        {"usbstream:CARD=Generic", "HD-Audio Generic\nUSB Stream Output"},
        {"hw:CARD=Generic_1,DEV=0", "HD-Audio Generic, ALC245 Analog\nDirect hardware device without any conversions"},
        {"plughw:CARD=Generic_1,DEV=0", "HD-Audio Generic, ALC245 Analog\nHardware device with all software conversions"},
        {"sysdefault:CARD=Generic_1", "HD-Audio Generic, ALC245 Analog\nDefault Audio Device"},
        {"front:CARD=Generic_1,DEV=0", "HD-Audio Generic, ALC245 Analog\nFront output / input"},
        {"dsnoop:CARD=Generic_1,DEV=0", "HD-Audio Generic, ALC245 Analog\nDirect sample snooping device"},
        {"hw:CARD=USB,DEV=0", "Scarlett Solo USB, USB Audio\nDirect hardware device without any conversions"},
        {"plughw:CARD=USB,DEV=0", "Scarlett Solo USB, USB Audio\nHardware device with all software conversions"},
    };
    std::vector<AlsaChoice> all;
    for (const Hint& h : hints) {
        all.push_back(describe_alsa_pcm(h.name, h.desc));
    }
    CHECK(all[0].kind == AlsaKind::Hidden);
    CHECK(all[1].kind == AlsaKind::Hidden);
    CHECK(all[6].kind == AlsaKind::Hidden);
    CHECK(all[5].kind == AlsaKind::SystemDefault);
    CHECK(all[5].label == "System default");

    const auto simple = simplify_alsa_list(all, false);
    // jack + pipewire + pulse + default, then the two cards once each
    REQUIRE(simple.size() == 6);
    CHECK(simple[4].name == "plughw:CARD=Generic_1,DEV=0");
    CHECK(simple[4].label == "HD-Audio Generic, ALC245 Analog");
    CHECK(simple[5].name == "plughw:CARD=USB,DEV=0");
    CHECK(simple[5].label == "Scarlett Solo USB, USB Audio");
    const auto with_advanced = simplify_alsa_list(all, true);
    CHECK(with_advanced.size() > simple.size());
    // a card that only has hw: is still offered
    const auto only_hw = simplify_alsa_list({describe_alsa_pcm("hw:CARD=Lone,DEV=0", "Lone Card\nDirect hardware device")}, false);
    REQUIRE(only_hw.size() == 1);
    CHECK(only_hw[0].label == "Lone Card (direct hardware)");
}
