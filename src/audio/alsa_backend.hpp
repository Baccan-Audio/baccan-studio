#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>
#include <vector>

/// Direct ALSA backend (M18): used when no JACK / PipeWire server is available or when the user
/// selects it in Settings → Audio. Owns a real-time thread that reads the capture PCM, calls the
/// engine's block callback and writes the playback PCM; MIDI comes from the ALSA sequencer.
namespace baccan::audio {

struct AlsaConfig {
    std::string playback_device = "default"; ///< e.g. "default", "hw:0,0", "plughw:1,0"
    std::string capture_device;              ///< empty = no capture
    std::uint32_t sample_rate = 48000;
    std::uint32_t period_frames = 256;
    std::uint32_t periods = 2;
    bool midi_connect_all = true;
    std::vector<std::string> midi_inputs; ///< "client:port" names when !midi_connect_all
};

struct AlsaDeviceInfo {
    std::string name;        ///< PCM name to open ("hw:CARD=Generic,DEV=0", "default", …)
    std::string description; ///< human readable
};

class AlsaBackend {
public:
    /// Called on the RT thread for every period: (out_l, out_r, frames, inputs, num_inputs).
    using BlockCallback = std::function<void(float*, float*, std::uint32_t, const float* const*,
                                             std::uint32_t)>;
    /// Called on the RT thread for each incoming raw MIDI message.
    using MidiCallback = std::function<void(const std::uint8_t*, std::size_t)>;

    AlsaBackend() = default;
    AlsaBackend(const AlsaBackend&) = delete;
    AlsaBackend& operator=(const AlsaBackend&) = delete;
    AlsaBackend(AlsaBackend&&) = delete;
    AlsaBackend& operator=(AlsaBackend&&) = delete;
    ~AlsaBackend() { stop(); }

    /// Opens and configures the devices (actual rate / period available afterwards).
    bool open(const AlsaConfig& config, std::string* error);
    /// Starts the RT thread (after open()).
    void run(BlockCallback block, MidiCallback midi);
    void stop() noexcept;

    [[nodiscard]] bool running() const noexcept { return running_.load(); }
    [[nodiscard]] std::uint32_t sample_rate() const noexcept { return sample_rate_; }
    [[nodiscard]] std::uint32_t period_frames() const noexcept { return period_; }
    [[nodiscard]] std::uint32_t capture_channels() const noexcept { return capture_channels_; }
    [[nodiscard]] std::uint64_t xruns() const noexcept { return xruns_.load(); }
    [[nodiscard]] const std::string& description() const noexcept { return description_; }

    /// Playback (`capture` = false) or capture PCM devices from ALSA hints.
    [[nodiscard]] static std::vector<AlsaDeviceInfo> list_pcm_devices(bool capture);
    /// Readable ALSA sequencer ports ("client:port" + name), for MIDI input selection.
    [[nodiscard]] static std::vector<AlsaDeviceInfo> list_midi_sources();

private:
    void thread_main();

    void* playback_ = nullptr; ///< snd_pcm_t*
    void* capture_ = nullptr;  ///< snd_pcm_t*
    void* seq_ = nullptr;      ///< snd_seq_t*
    int seq_port_ = -1;
    int play_format_ = 0;      ///< snd_pcm_format_t
    int cap_format_ = 0;
    std::uint32_t sample_rate_ = 48000;
    std::uint32_t period_ = 256;
    std::uint32_t play_channels_ = 2;
    std::uint32_t capture_channels_ = 0;
    std::string description_;
    BlockCallback block_;
    MidiCallback midi_;
    std::atomic<bool> running_{false};
    std::atomic<std::uint64_t> xruns_{0};
    std::thread thread_;
};

} // namespace baccan::audio
