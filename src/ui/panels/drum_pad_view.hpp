#pragma once

#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace baccan::ui::panels {

/// Pad editor of the drum machine in the Device Rack (ROADMAP M29): a 4 x 4 grid
/// (click or hold to audition, drop a Browser sample on a pad) and, for the selected pad, loading,
/// clearing, clean-up and the sample playback knobs. Every change goes through the `CommandBus`.
class DrumPadView {
public:
    DrumPadView(audio::AudioEngine& engine, core::CommandBus& command_bus);

    /// Draws the editor for the sample slots of `device`, the instrument of `track_id`.
    /// `draw_knob` draws one parameter control the way the Device Rack does.
    void draw(std::uint32_t track_id, audio::AudioDevice& device,
              const std::function<void(const audio::ParamInfo&)>& draw_knob);

    /// Applies the file dialog's answer (also called by `draw`).
    void poll();

    [[nodiscard]] std::uint32_t selected_pad() const noexcept { return selected_pad_; }

private:
    /// What a file dialog is answering; filled by its callback, which may run on another thread.
    struct DialogMailbox {
        struct Answer {
            std::uint32_t track_id = 0;
            std::uint32_t instance_id = 0;
            std::uint32_t pad = 0;
            std::filesystem::path file;
        };
        std::mutex mutex;
        std::optional<Answer> answer;
    };

    void open_file_dialog(std::uint32_t track_id, std::uint32_t pad);
    void load_file(std::uint32_t track_id, std::uint32_t pad, const std::filesystem::path& file);
    void reprocess(std::uint32_t track_id, const core::SampleSlotModel& sample,
                   const core::SampleProcessing& processing);
    void audition_button(std::uint32_t track_id, std::uint8_t key);
    void draw_credit(std::uint32_t track_id, const core::SampleSlotModel& sample, bool frozen);

    audio::AudioEngine& engine_;
    core::CommandBus& bus_;
    std::shared_ptr<DialogMailbox> mailbox_ = std::make_shared<DialogMailbox>();
    core::SampleProcessing new_sample_processing_; ///< clean-up applied to the next file loaded
    std::uint32_t selected_pad_ = 0;
    std::array<char, 256> credit_author_{};
    std::array<char, 600> credit_source_{};
    std::array<char, 256> credit_licence_{};
    std::string error_;
    std::uint32_t error_track_ = 0;
};

} // namespace baccan::ui::panels
