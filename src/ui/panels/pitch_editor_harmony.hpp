#pragma once

#include "ai/tune_harmony.hpp"
#include "audio/tune_render.hpp"
#include "core/command_bus.hpp"

#include <imgui.h>

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace baccan::ui {

/// The pitch editor's "Harmony voices" window: key (suggested, always editable), voices, natural
/// variation and the *Create harmony track* button. A popup of the editor; what it creates comes from
/// `ai::create_harmony`, the same code as the MCP tool.
class HarmonyDialog {
public:
    /// What the editor is showing.
    struct Target {
        std::uint32_t track_id = 0;
        std::uint32_t clip_id = 0;
        std::shared_ptr<const tune::PitchEdit> edit; ///< the effective edit (null while analysing)
        core::CommandBus::PitchSeed seed;
    };

    /// Opens the window on the next `draw`.
    void open() noexcept { open_requested_ = true; }
    /// Call every frame inside the editor's window.
    void draw(core::CommandBus& bus, const audio::TuneRenderService* renderer, const Target& target);

    [[nodiscard]] bool is_open() const noexcept { return open_; }
    /// "Rendering harmony 1 of 3 ready, 45 %" while created voices are still rendering, else empty.
    /// Voices removed since (undo) are not counted.
    [[nodiscard]] std::string progress_text(const core::CommandBus& bus, const audio::TuneRenderService* renderer) const;

    /// Screen rectangle {x0, y0, x1, y1} of the create button in the last frame (zero when it was
    /// not drawn), for UI tests.
    [[nodiscard]] ImVec4 create_rect() const noexcept { return create_rect_; }
    /// The line under the button (what was created, or why nothing was), for UI tests.
    [[nodiscard]] const std::string& message() const noexcept { return message_; }

private:
    /// A voice made here. The recording tells it apart from a clip with the same ids in a project
    /// loaded later.
    struct Created {
        std::uint32_t track_id = 0;
        std::uint32_t clip_id = 0;
        std::weak_ptr<const core::AudioClipBuffer> audio;
    };

    void refresh(const core::CommandBus& bus, const Target& target);
    void draw_key(float label_w);
    void draw_chords(float label_w);
    void draw_voices();
    [[nodiscard]] std::vector<std::pair<std::uint32_t, std::uint32_t>> existing(const core::CommandBus& bus) const;

    bool open_requested_ = false;
    bool open_ = false;
    // What the suggestion was made for.
    std::uint32_t track_id_ = 0;
    std::uint32_t clip_id_ = 0;
    std::uint64_t revision_ = 0;
    std::shared_ptr<const tune::PitchEdit> edit_;
    bool suggested_ = false;
    ai::HarmonySuggestion suggestion_;
    // The request being built (kept while the program runs).
    std::vector<ai::HarmonyVoice> voices_;
    int preset_ = 0; ///< the preset the voices came from, -1 once changed
    tune::Scale key_{0, tune::ScaleType::Major};
    bool key_chosen_ = false; ///< by the user, for this clip
    bool follow_chords_ = true;
    float timing_ms_ = 12.0F;
    float pitch_cents_ = 8.0F;
    bool group_ = false;
    // What was created last.
    std::string message_;
    bool message_is_error_ = false;
    std::vector<Created> created_;
    ImVec4 create_rect_{0.0F, 0.0F, 0.0F, 0.0F};
};

} // namespace baccan::ui
