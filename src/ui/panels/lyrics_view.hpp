#pragma once

#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"
#include "ui/panel.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace baccan::ui {

/// 0.2 Teleprompter panel (docs/LYRICS.md): paste the song's lyrics, place the lines on the
/// Timeline (here, in the Timeline's Lyrics lane, or by tapping along while the song plays) and
/// read them in big type while singing or recording. The lines live in the project
/// (`ProjectModel::lyrics`) and change through the CommandBus, so they are saved and undoable.
class LyricsView final : public Panel {
public:
    LyricsView(audio::AudioEngine& engine, core::CommandBus& bus);

    [[nodiscard]] const char* id() const override { return "lyrics"; }
    [[nodiscard]] const char* title() const override { return "Teleprompter"; }
    [[nodiscard]] ImVec2 default_detached_size() const override { return {620.0F, 400.0F}; }
    [[nodiscard]] bool visible_by_default() const override { return false; }
    void draw_toolbar() override;
    void draw() override;

    /// Shows the text editor (Edit lyrics... in the Timeline's Lyrics lane, or no lyrics yet).
    void show_editor() noexcept { mode_ = Mode::Edit; }

    /// Tap sync: `begin_sync` starts with the line under (or after) the playhead; every `tap`
    /// starts the next line at the playhead and ends the one before it there; `tap_gap` ends the
    /// running line without starting the next (an instrumental break).
    void begin_sync();
    void end_sync() noexcept;
    void tap();
    void tap_gap();
    [[nodiscard]] bool syncing() const noexcept { return syncing_; }

private:
    enum class Mode : std::uint8_t { Prompt, Edit };

    void draw_prompt();
    void draw_editor();
    void draw_sync_bar();
    void handle_keys();
    [[nodiscard]] double playhead() const;
    /// Length of a new line: `bars_per_line_` bars of the signature at `beat`.
    [[nodiscard]] double new_line_beats(double beat) const;

    audio::AudioEngine& engine_;
    core::CommandBus& bus_;
    Mode mode_ = Mode::Prompt;
    float text_size_ = 40.0F; ///< size of the current line in Prompt (unscaled px)

    std::string text_;        ///< the text box
    std::string synced_text_; ///< the project's text last copied into the box
    bool box_active_ = false; ///< the text box is being typed in (keep what is there)
    int bars_per_line_ = 1;

    bool syncing_ = false;
    std::vector<std::uint32_t> sync_ids_; ///< the lines in song order when sync began
    std::size_t sync_next_ = 0;           ///< the next line to tap
    std::uint32_t sync_open_ = 0;         ///< the line tapped last, still running (0 = none)
};

/// Splits `text` into lines no wider than `max_width` at the current font, breaking at spaces
/// (a word wider than the line gets a line of its own).
std::vector<std::string> wrap_words(const std::string& text, float max_width);

} // namespace baccan::ui
