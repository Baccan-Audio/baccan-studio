#include "audio/port_labels.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <map>

namespace baccan::audio {

namespace {

bool starts_with(std::string_view s, std::string_view p) { return s.substr(0, p.size()) == p; }
bool ends_with(std::string_view s, std::string_view p) { return s.size() >= p.size() && s.substr(s.size() - p.size()) == p; }

std::string replace_underscores(std::string s) {
    std::ranges::replace(s, '_', ' ');
    // collapse the doubled spaces left by "__"
    std::string out;
    for (const char c : s) {
        if (c == ' ' && !out.empty() && out.back() == ' ') {
            continue;
        }
        out.push_back(c);
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out;
}

/// "Focusrite_Scarlett_Solo_USB_Y7FW25Z1A1FEFA" -> drops a trailing serial-number-like token.
std::string strip_serial(std::string body) {
    const auto us = body.find_last_of('_');
    if (us == std::string::npos) {
        return body;
    }
    const std::string_view tail = std::string_view(body).substr(us + 1);
    const bool has_digit = std::ranges::any_of(tail, [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; });
    const bool alnum_upper = std::ranges::all_of(tail, [](char c) {
        return std::isdigit(static_cast<unsigned char>(c)) != 0 || std::isupper(static_cast<unsigned char>(c)) != 0;
    });
    if (tail.size() >= 8 && has_digit && alnum_upper) {
        body.resize(us);
    }
    return body;
}

/// The readable name of a PipeWire / ALSA node when no alias is available.
std::string friendly_node_name(std::string_view node) {
    std::string_view rest = node;
    for (const std::string_view prefix : {"alsa_input.", "alsa_output.", "bluez_input.", "bluez_output.", "v4l2_input."}) {
        if (starts_with(rest, prefix)) {
            rest.remove_prefix(prefix.size());
            break;
        }
    }
    if (starts_with(rest, "usb-")) {
        rest.remove_prefix(4);
        const auto dot = rest.find('.');
        std::string body(rest.substr(0, dot));
        if (const auto dash = body.find_last_of('-'); dash != std::string::npos && body.size() - dash <= 3U) {
            body.resize(dash); // the "-00" interface index
        }
        return replace_underscores(strip_serial(std::move(body)));
    }
    if (starts_with(rest, "pci-")) {
        std::string profile;
        if (rest.find("hdmi") != std::string_view::npos) {
            profile = "HDMI";
        } else if (rest.find("analog") != std::string_view::npos) {
            profile = "analog";
        } else if (rest.find("iec958") != std::string_view::npos || rest.find("digital") != std::string_view::npos) {
            profile = "digital";
        }
        return profile.empty() ? "Built-in audio" : "Built-in audio (" + profile + ")";
    }
    return replace_underscores(std::string(rest));
}

struct ChannelName {
    std::string label;
    int index = 0;
};

ChannelName describe_channel(std::string_view port) {
    // "capture_FL", "monitor_FR", "output_AUX1", "capture_1", "in_2"
    const auto us = port.find_last_of('_');
    const std::string_view tail = us == std::string_view::npos ? port : port.substr(us + 1);
    static const std::array<std::pair<std::string_view, ChannelName>, 8> kNamed{{
        {"FL", {"Left", 0}}, {"FR", {"Right", 1}}, {"MONO", {"Mono", 0}}, {"FC", {"Center", 2}},
        {"LFE", {"Bass (LFE)", 3}}, {"RL", {"Rear left", 4}}, {"RR", {"Rear right", 5}}, {"SL", {"Side left", 6}},
    }};
    for (const auto& [key, ch] : kNamed) {
        if (tail == key) {
            return ch;
        }
    }
    if (tail == "SR") {
        return {"Side right", 7};
    }
    if (starts_with(tail, "AUX") && tail.size() > 3 && std::isdigit(static_cast<unsigned char>(tail[3])) != 0) {
        const int n = std::atoi(std::string(tail.substr(3)).c_str());
        return {"Input " + std::to_string(n + 1), n};
    }
    if (!tail.empty() && std::ranges::all_of(tail, [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; })) {
        const int n = std::atoi(std::string(tail).c_str());
        return {"Input " + std::to_string(n), std::max(0, n - 1)};
    }
    return {std::string(port), 100};
}

int category_order(SourceCategory c) noexcept {
    switch (c) {
    case SourceCategory::Hardware: return 0;
    case SourceCategory::Application: return 1;
    case SourceCategory::OutputMonitor: return 2;
    case SourceCategory::Video: return 3;
    case SourceCategory::Virtual: return 4;
    }
    return 5;
}

} // namespace

const char* source_category_label(SourceCategory c, bool playback) noexcept {
    switch (c) {
    case SourceCategory::Hardware: return playback ? "Speakers, headphones and audio interfaces" : "Microphones and audio interfaces";
    case SourceCategory::OutputMonitor: return "Computer output (loopback)";
    case SourceCategory::Application: return "Other applications";
    case SourceCategory::Video: return "Cameras and capture cards";
    case SourceCategory::Virtual: return "System helpers";
    }
    return "";
}

bool SourceDevice::has_stereo_pair() const noexcept {
    return channels.size() >= 2 && channels[0].channel_index == 0 && channels[1].channel_index == 1 &&
           channels[0].channel_label == "Left" && channels[1].channel_label == "Right";
}

SourcePort describe_port(std::string_view name, std::string_view alias) {
    SourcePort sp;
    sp.port = std::string(name);
    const auto colon = name.find(':');
    const std::string_view node = colon == std::string_view::npos ? name : name.substr(0, colon);
    const std::string_view port = colon == std::string_view::npos ? std::string_view{} : name.substr(colon + 1);
    sp.device_id = std::string(node);
    const ChannelName ch = describe_channel(port.empty() ? name : port);
    sp.channel_label = ch.label;
    sp.channel_index = ch.index;

    // PipeWire's JACK layer names clients after the device description ("Scarlett Solo ..."), so
    // the category comes from the port name: capture_* = a source, monitor_* = loopback of an
    // output, output_* = a program, playback_* = an output device. The raw "alsa_input." style
    // node names (plain JACK / older PipeWire) are understood too.
    const bool is_monitor = starts_with(port, "monitor");
    const bool is_split = ends_with(node, ".split") || starts_with(node, "Split ") || starts_with(node, "effect_") ||
                          starts_with(node, "easyeffects");
    if (starts_with(node, "v4l2_input.")) {
        sp.category = SourceCategory::Video;
    } else if (is_split) {
        sp.category = SourceCategory::Virtual;
    } else if (is_monitor) {
        sp.category = SourceCategory::OutputMonitor;
        sp.device_id += "#monitor"; // a device's capture and monitor ports are different sources
    } else if (starts_with(port, "capture") || starts_with(node, "alsa_input.") || starts_with(node, "bluez_input.") ||
               node == "system") {
        sp.category = SourceCategory::Hardware;
    } else if (starts_with(port, "playback") || starts_with(node, "alsa_output.") || starts_with(node, "bluez_output.")) {
        sp.category = starts_with(port, "playback") ? SourceCategory::Hardware : SourceCategory::Virtual;
    } else {
        sp.category = SourceCategory::Application;
    }

    std::string base;
    if (!alias.empty()) {
        const auto ac = alias.find(':');
        const std::string_view a = ac == std::string_view::npos ? alias : alias.substr(0, ac);
        if (!a.empty() && !starts_with(a, "alsa_") && !starts_with(a, "bluez_") && !starts_with(a, "v4l2_")) {
            base = std::string(a);
        }
    }
    if (node == "system") {
        base = "System capture";
    }
    if (base.empty()) {
        const bool raw = starts_with(node, "alsa_") || starts_with(node, "bluez_") || starts_with(node, "v4l2_");
        base = (sp.category == SourceCategory::Application || !raw) ? std::string(node) : friendly_node_name(node);
    }
    sp.device_label = sp.category == SourceCategory::OutputMonitor ? "Monitor of " + base : base;
    return sp;
}

std::vector<SourceDevice> group_ports(const std::vector<SourcePort>& ports) {
    std::vector<SourceDevice> devices;
    std::map<std::string, std::size_t> index;
    for (const SourcePort& p : ports) {
        auto [it, inserted] = index.try_emplace(p.device_id, devices.size());
        if (inserted) {
            SourceDevice d;
            d.device_id = p.device_id;
            d.label = p.device_label;
            d.category = p.category;
            devices.push_back(std::move(d));
        }
        devices[it->second].channels.push_back(p);
    }
    for (SourceDevice& d : devices) {
        std::ranges::stable_sort(d.channels, {}, &SourcePort::channel_index);
    }
    std::ranges::stable_sort(devices, [](const SourceDevice& a, const SourceDevice& b) {
        if (category_order(a.category) != category_order(b.category)) {
            return category_order(a.category) < category_order(b.category);
        }
        return a.label < b.label;
    });
    std::map<std::pair<int, std::string>, int> seen;
    for (SourceDevice& d : devices) {
        const int n = ++seen[{category_order(d.category), d.label}];
        if (n > 1) {
            d.label += " (" + std::to_string(n) + ")";
        }
    }
    return devices;
}

std::string short_port_label(std::string_view name, std::string_view alias) {
    if (name.empty()) {
        return {};
    }
    const SourcePort sp = describe_port(name, alias);
    if (sp.channel_label.empty() || sp.channel_index == 100) {
        return sp.device_label;
    }
    return sp.device_label + " · " + sp.channel_label;
}

// ---- ALSA ----------------------------------------------------------------------------------

AlsaChoice describe_alsa_pcm(std::string_view name, std::string_view description) {
    AlsaChoice c;
    c.name = std::string(name);
    const auto colon = name.find(':');
    const std::string_view type = colon == std::string_view::npos ? name : name.substr(0, colon);
    const std::string_view params = colon == std::string_view::npos ? std::string_view{} : name.substr(colon + 1);
    const auto nl = description.find('\n');
    const std::string first(description.substr(0, nl));

    if (type == "default") {
        c.kind = AlsaKind::SystemDefault;
        c.label = "System default";
        return c;
    }
    if (type == "pipewire" || type == "pulse" || type == "jack") {
        c.kind = AlsaKind::SystemDefault;
        c.label = type == "pipewire" ? "PipeWire sound server" : type == "pulse" ? "PulseAudio sound server" : "JACK sound server";
        return c;
    }
    for (const std::string_view hidden : {"null", "lavrate", "samplerate", "speexrate", "speex", "upmix", "vdownmix", "oss",
                                          "usbstream", "a52", "lfe", "linear", "plug", "dmix_", "file", "hooks", "multi"}) {
        if (type == hidden) {
            c.kind = AlsaKind::Hidden;
            c.label = c.name;
            return c;
        }
    }
    const auto card_pos = params.find("CARD=");
    if (card_pos != std::string_view::npos) {
        const auto end = params.find(',', card_pos);
        c.card = std::string(params.substr(card_pos + 5, end == std::string_view::npos ? std::string_view::npos : end - card_pos - 5));
        const auto dev_pos = params.find("DEV=");
        if (dev_pos != std::string_view::npos) {
            c.card += ",DEV=" + std::string(params.substr(dev_pos + 4));
        }
    }
    if (type == "hw" || type == "plughw") {
        c.kind = AlsaKind::Card;
        const std::string base = first.empty() ? (c.card.empty() ? c.name : c.card) : first;
        c.label = type == "hw" ? base + " (direct hardware)" : base;
        return c;
    }
    c.kind = AlsaKind::Advanced;
    c.label = (first.empty() ? c.name : first) + " — " + std::string(type);
    return c;
}

std::vector<AlsaChoice> simplify_alsa_list(const std::vector<AlsaChoice>& all, bool include_advanced) {
    std::vector<AlsaChoice> out;
    for (const AlsaChoice& c : all) {
        if (c.kind == AlsaKind::SystemDefault) {
            out.push_back(c);
        }
    }
    std::map<std::string, std::size_t> by_card; // card key -> index in `out`
    for (const AlsaChoice& c : all) {
        if (c.kind != AlsaKind::Card) {
            continue;
        }
        const bool plug = starts_with(c.name, "plughw:");
        if (const auto it = by_card.find(c.card); it != by_card.end()) {
            if (plug && starts_with(out[it->second].name, "hw:")) {
                out[it->second] = c; // prefer plughw (works with any format)
            }
            continue;
        }
        by_card[c.card] = out.size();
        out.push_back(c);
    }
    if (include_advanced) {
        for (const AlsaChoice& c : all) {
            if (c.kind == AlsaKind::Advanced) {
                out.push_back(c);
            }
        }
    }
    return out;
}

} // namespace baccan::audio
