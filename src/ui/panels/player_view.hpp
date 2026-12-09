#pragma once

#include "audio/audio_edit_service.hpp"
#include "audio/audio_engine.hpp"
#include "audio/player_service.hpp"
#include "core/audio_edit.hpp"
#include "core/command_bus.hpp"
#include "core/sound_catalog.hpp"
#include "core/sound_library.hpp"
#include "core/sound_setup.hpp"
#include "ui/panel.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace baccan::ui {

/// The window of the preset player (docs/PLAYER.md): the instruments of the sound folders on the
/// left, one click loads; on the right the loaded sound with its credits, a few controls with their
/// curves, its map over keys and velocities, and *About this sound*. Zones are not edited here.
/// Every change goes through the CommandBus.
class PlayerView final : public Panel {
public:
    enum class Tab : std::uint8_t { Sound, Map, About };

    PlayerView(audio::AudioEngine& engine, core::CommandBus& command_bus, audio::player::PlayerService& service);
    PlayerView(const PlayerView&) = delete;
    PlayerView& operator=(const PlayerView&) = delete;
    PlayerView(PlayerView&&) = delete;
    PlayerView& operator=(PlayerView&&) = delete;
    ~PlayerView() override;

    [[nodiscard]] const char* id() const override { return "player"; }
    [[nodiscard]] const char* title() const override { return core::kPlayerName; }
    [[nodiscard]] ImVec2 default_detached_size() const override { return {1180.0F, 760.0F}; }
    [[nodiscard]] bool visible_by_default() const override { return false; }

    void draw_toolbar() override;
    void draw() override;
    /// Call once per UI frame, drawn or not: file dialog answers and finished folder scans.
    void update();
    /// Called from the scanning thread when a scan finished (wakes an idle UI).
    void set_wake_callback(std::function<void()> wake);

    /// The folders to look through, and what to do when the user adds one.
    void set_folders(std::function<std::vector<std::filesystem::path>()> folders,
                     std::function<void(const std::filesystem::path&)> add);
    /// Looks through the folders again, on a worker thread; `update` takes the result.
    void rescan();
    /// The verified libraries *Get sounds...* offers (none: the button is not shown). It must outlive the view.
    void set_sound_setup(core::SoundSetup* setup) noexcept { setup_ = setup; }
    /// Opens the *Get sounds* window (as its button does).
    void open_downloads() noexcept { downloads_wanted_ = true; }
    [[nodiscard]] const core::LibraryScan& library() const noexcept { return library_; }
    /// The catalogue the folders are listed with (default: the application's). It must outlive the view.
    void set_catalog(const core::SoundCatalog& catalog) noexcept {
        catalog_ = &catalog;
        scanned_ = false;
    }
    /// The category whose instruments the browser lists; empty: the list of categories.
    [[nodiscard]] const std::string& category() const noexcept { return category_; }
    void show_category(std::string name) { category_ = std::move(name); }
    [[nodiscard]] bool scanning() const noexcept { return scanning_; }

    /// Shows the player of this track.
    void open_track(std::uint32_t track_id);
    [[nodiscard]] std::uint32_t track_id() const noexcept { return track_id_; }
    /// The track this window was showing and which now has the sampler instead, so the window is the
    /// wrong one; 0 when there is none. Reading it clears it.
    [[nodiscard]] std::uint32_t take_switched_track() noexcept { return std::exchange(switched_, 0U); }
    /// Loads into the shown player; into a new track when there is none.
    void load(const audio::player::Source& source);
    void show_tab(Tab tab) noexcept { wanted_tab_ = tab; }
    /// A section by name (sound, map, about), the Get sounds window (downloads) or a category of the
    /// browser; anything else is ignored.
    void show(std::string_view view);
    void set_search(std::string_view text) noexcept;
    /// As if `file` (an `.sfz` or a pack's `pack.json`) was picked in *Open file...*; taken up by
    /// the next `update`.
    void open_file(const std::filesystem::path& file);

    // ---- The last frame, for UI tests -----------------------------------------------------------
    /// Screen rectangle of the browser row of `library().items[index]`, when drawn.
    [[nodiscard]] std::optional<ImVec4> item_rect(std::size_t index) const;
    /// A row of the category list; "" is the button that goes back to it.
    [[nodiscard]] std::optional<ImVec4> category_rect(std::string_view name) const;
    /// The button of the loaded instrument's preset `index`.
    [[nodiscard]] std::optional<ImVec4> preset_rect(std::size_t index) const;
    [[nodiscard]] std::optional<ImVec4> key_rect(int note) const;
    [[nodiscard]] ImVec4 envelope_rect() const noexcept { return envelope_rect_; }
    [[nodiscard]] ImVec4 tone_rect() const noexcept { return tone_rect_; }
    [[nodiscard]] ImVec4 map_screen_rect() const noexcept { return map_rect_; }
    [[nodiscard]] bool wide_layout() const noexcept { return wide_; }
    [[nodiscard]] const std::string& message() const noexcept { return message_; }

private:
    struct DialogMailbox {
        std::mutex mutex;
        std::filesystem::path file;
        std::filesystem::path folder;
    };
    /// Where the scanning thread leaves its result (AUDIT_2 H5: a scan could freeze the window).
    struct ScanMailbox {
        std::mutex mutex;
        std::optional<core::LibraryScan> result;
        std::uint64_t serial = 0; ///< of `result`
        std::function<void()> wake;
        std::atomic<bool> cancel{false};
    };

    [[nodiscard]] const core::TrackModel* track() const;
    /// Notices that the shown track got the other sample instrument.
    void watch_instrument();
    [[nodiscard]] audio::AudioDevice* device() const;
    [[nodiscard]] float value(const core::TrackModel& track, std::uint32_t param) const;
    void set_params(std::vector<std::pair<std::uint32_t, float>> params, const char* label, bool gesture);
    void knob(const core::TrackModel& track, std::uint32_t param, const char* label);
    /// The zone the window shows: the one that sounds, else the one of the last key played, else
    /// the zone nearest middle C.
    [[nodiscard]] const core::SampleSlotModel* shown_zone(const core::TrackModel& track) const;
    void new_player_track();
    void open_dialog(bool folder);

    void draw_browser(float width, float height);
    /// The install line under the browser, and the *Get sounds* window with its confirmation.
    void draw_setup_status();
    void draw_downloads();
    void draw_library_rows();
    void draw_row(std::size_t index, const std::string& label);
    /// The instruments of `indices` as a tree of libraries.
    void draw_tree(const std::vector<std::size_t>& indices);
    void draw_categories();
    void draw_category();
    /// Where the category browser lists an instrument.
    [[nodiscard]] std::string group_of(const core::LibraryItem& item) const;
    void draw_presets(const core::TrackModel& track);
    void draw_instrument(float height);
    void draw_header(const core::TrackModel& track);
    void draw_empty(ImVec2 size);
    void draw_waveform(const core::TrackModel& track, ImVec2 size);
    void draw_sound_tab(const core::TrackModel& track);
    void draw_envelope(const core::TrackModel& track, ImVec2 size);
    void draw_tone(const core::TrackModel& track, ImVec2 size);
    void draw_map_tab(const core::TrackModel& track, float height);
    void draw_about_tab(const core::TrackModel& track);
    void draw_keyboard(const core::TrackModel& track, ImVec2 size);
    void audition(std::uint32_t track_id, int note, float velocity);
    void release_audition();

    audio::AudioEngine& engine_;
    core::CommandBus& bus_;
    audio::player::PlayerService& service_;
    std::function<std::vector<std::filesystem::path>()> folders_;
    std::function<void(const std::filesystem::path&)> add_folder_;
    std::shared_ptr<DialogMailbox> mailbox_ = std::make_shared<DialogMailbox>();

    core::LibraryScan library_;
    const core::SoundCatalog* catalog_ = &core::SoundCatalog::builtin();
    std::string category_;
    std::vector<std::pair<std::string, ImVec4>> category_rects_;
    std::vector<ImVec4> preset_rects_;
    bool scanned_ = false;
    bool scanning_ = false;
    std::uint64_t scan_serial_ = 0; ///< of the last scan asked for
    std::shared_ptr<ScanMailbox> scan_ = std::make_shared<ScanMailbox>();
    std::array<char, 128> search_{};
    std::vector<std::pair<std::size_t, ImVec4>> rows_;

    std::uint32_t track_id_ = 0;
    std::uint32_t showing_ = 0;  ///< the track whose instrument was on screen
    std::uint32_t switched_ = 0; ///< see `take_switched_track`
    std::uint64_t generation_ = 0;
    std::uint64_t seen_job_ = 0; ///< the last finished load that was taken up
    core::SoundSetup* setup_ = nullptr;
    std::uint64_t seen_installs_ = 0;   ///< `SoundSetup::installed_count()` when last rescanned
    std::uint64_t seen_setup_job_ = 0;  ///< the last ended install whose outcome was shown
    bool downloads_wanted_ = false;
    core::SoundDownloadList downloads_; ///< read when the window opens
    std::string confirm_id_;            ///< the library whose download is being confirmed
    std::string setup_error_;
    std::filesystem::path pack_to_add_; ///< a pack opened as a file: its folder joins once it loads
    std::uint64_t pack_job_ = 0;
    Tab tab_ = Tab::Sound;
    std::optional<Tab> wanted_tab_;
    bool wide_ = false;

    // Waveform of the shown zone
    std::unique_ptr<core::WaveformPeaks> peaks_;
    const core::AudioClipBuffer* peaks_of_ = nullptr;
    std::uint32_t shown_zone_ = core::kPlayerMaxZones; ///< none chosen yet
    int last_key_ = 60;

    std::array<ImVec4, 128> keys_{};
    int auditioning_ = -1;
    std::uint32_t auditioning_track_ = 0;

    ImVec4 envelope_rect_{0.0F, 0.0F, 0.0F, 0.0F};
    ImVec4 tone_rect_{0.0F, 0.0F, 0.0F, 0.0F};
    ImVec4 map_rect_{0.0F, 0.0F, 0.0F, 0.0F};
    int envelope_node_ = -1;
    bool tone_drag_ = false;

    std::string message_;
    bool message_is_error_ = false;

    audio::TaskThread scanner_; ///< last: stopped before anything it reads goes away
};

} // namespace baccan::ui
