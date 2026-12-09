#include "ui/panels/player_view.hpp"

#include "baccan_sampler/player_parameters.hpp"
#include "core/device_gesture.hpp"
#include "core/sampler_zones.hpp"
#include "core/sound_pack.hpp"
#include "ui/param_widgets.hpp"
#include "ui/theme.hpp"

#include <SDL3/SDL.h>
#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <complex>
#include <cstdio>
#include <map>
#include <numeric>
#include <set>
#include <tuple>

namespace baccan::ui {
namespace {

namespace bs = baccan::sampler;
namespace pp = baccan::sampler::player;

ImU32 kCard() { return tokens().card; }
ImU32 kGraphBg() { return tokens().canvas; }
ImU32 kGraphGrid() { return ink(18); }
ImU32 kAmpFill() { return with_alpha(tokens().accent, 45.0F / 255.0F); }
ImU32 kToneLine() { return tokens().info; }
ImU32 kToneFill() { return with_alpha(tokens().info, 40.0F / 255.0F); }
ImU32 kWave() { return with_alpha(tokens().waveform, 200.0F / 255.0F); }
ImU32 kLoop() { return tokens().success; }
ImU32 kLoopFill() { return with_alpha(tokens().success, 28.0F / 255.0F); }
ImU32 kShade() { return with_alpha(tokens().canvas, 130.0F / 255.0F); }
ImU32 kNode() { return tokens().text; }
ImU32 kLabel() { return tokens().text_dim; }
ImU32 kText() { return tokens().text; }
ImVec4 kWarning() { return ImGui::ColorConvertU32ToFloat4(tokens().warning); }
ImVec4 kError() { return ImGui::ColorConvertU32ToFloat4(tokens().danger); }

float ui_scale() {
    return ImGui::GetStyle().FontScaleDpi;
}

ImVec4 last_rect() {
    const ImVec2 a = ImGui::GetItemRectMin();
    const ImVec2 b = ImGui::GetItemRectMax();
    return {a.x, a.y, b.x, b.y};
}

/// Puts the next widget on the current line when `width` still fits there.
void flow(float width) {
    const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <= right) {
        ImGui::SameLine();
    }
}

/// Where sounds without a category of the catalogue are listed.
constexpr const char* kOtherSounds = "Other sounds";

bool black_key(int note) {
    const int n = note % 12;
    return n == 1 || n == 3 || n == 6 || n == 8 || n == 10;
}

std::string joined(const std::vector<std::string>& parts) {
    std::string out;
    for (const std::string& p : parts) {
        out += (out.empty() ? "" : ", ") + p;
    }
    return out;
}

std::string lower(std::string_view text) {
    std::string out(text);
    std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

/// Text that never runs past `width`.
void clipped_text(ImDrawList* dl, ImVec2 at, float width, ImU32 colour, const std::string& text) {
    const ImVec4 clip(at.x, at.y, at.x + width, at.y + 4.0F * ImGui::GetTextLineHeight());
    dl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), at, colour, text.c_str(), nullptr, 0.0F, &clip);
}

} // namespace

PlayerView::PlayerView(audio::AudioEngine& engine, core::CommandBus& command_bus, audio::player::PlayerService& service)
    : engine_(engine), bus_(command_bus), service_(service) {}

PlayerView::~PlayerView() {
    scan_->cancel.store(true, std::memory_order_relaxed);
    scanner_.stop(); // the running scan ends after its current folder or pack
}

void PlayerView::set_wake_callback(std::function<void()> wake) {
    const std::scoped_lock lock(scan_->mutex);
    scan_->wake = std::move(wake);
}

void PlayerView::set_folders(std::function<std::vector<std::filesystem::path>()> folders,
                             std::function<void(const std::filesystem::path&)> add) {
    folders_ = std::move(folders);
    add_folder_ = std::move(add);
    scanned_ = false;
}

void PlayerView::rescan() {
    scanned_ = true;
    if (!folders_) {
        library_ = {};
        return;
    }
    scanning_ = true;
    const std::uint64_t serial = ++scan_serial_;
    scanner_.post([mailbox = scan_, folders = folders_(), serial, catalog = catalog_] {
        core::LibraryScan scan;
        try {
            scan = core::scan_sound_folders(folders, &mailbox->cancel, *catalog);
        } catch (const std::exception&) { // out of memory: show what there is, which is nothing
            scan.truncated = true;
        }
        std::function<void()> wake;
        {
            const std::scoped_lock lock(mailbox->mutex);
            mailbox->result = std::move(scan);
            mailbox->serial = serial;
            wake = mailbox->wake;
        }
        if (wake) {
            wake();
        }
    });
}

void PlayerView::watch_instrument() {
    if (showing_ == 0 || showing_ != track_id_ || generation_ != bus_.project_generation()) {
        return;
    }
    const core::TrackModel* t = bus_.model().find_track(showing_);
    if (t != nullptr && t->instrument.has_value() && core::is_sampler(*t->instrument)) {
        switched_ = showing_;
        showing_ = 0;
        track_id_ = 0;
    }
}

const core::TrackModel* PlayerView::track() const {
    const core::TrackModel* t = bus_.model().find_track(track_id_);
    return t != nullptr && t->instrument.has_value() && core::is_player(*t->instrument) ? t : nullptr;
}

audio::AudioDevice* PlayerView::device() const {
    audio::ChannelStrip* strip = engine_.graph().find_strip(track_id_);
    audio::AudioDevice* dev = strip != nullptr ? strip->instrument() : nullptr;
    return dev != nullptr && dev->param_count() == pp::kParamCount ? dev : nullptr;
}

float PlayerView::value(const core::TrackModel& t, std::uint32_t param) const {
    for (const auto& [id, v] : t.instrument->params) {
        if (id == param) {
            return v;
        }
    }
    return param < pp::kParamCount ? pp::kParams[param].default_norm : 0.0F;
}

void PlayerView::set_params(std::vector<std::pair<std::uint32_t, float>> params, const char* label, bool gesture) {
    if (core::set_device_params_gesture(bus_, track_id_, -1, params, label, gesture)) {
        for (const auto& [id, v] : params) {
            engine_.submit_command(audio::EngineCommand::make_device_param(track_id_, -1, id, v));
        }
    }
}

void PlayerView::knob(const core::TrackModel& t, std::uint32_t param, const char* label) {
    if (const audio::AudioDevice* dev = device()) {
        widgets::param_knob(
            *dev, param, label, value(t, param),
            [&](float v, const char* name, bool gesture) { set_params({{param, v}}, name, gesture); },
            [&] { bus_.break_coalescing(); });
    }
}

void PlayerView::open_track(std::uint32_t track_id) {
    if (track_id != track_id_) {
        release_audition();
        track_id_ = track_id;
        shown_zone_ = core::kPlayerMaxZones;
        peaks_.reset();
        peaks_of_ = nullptr;
    }
}

void PlayerView::load(const audio::player::Source& source) {
    const audio::player::Status status = service_.start(track() != nullptr ? track_id_ : 0U, source);
    message_ = status.message;
    message_is_error_ = status.state == audio::player::State::Failed;
}

void PlayerView::show(std::string_view view) {
    if (view == kOtherSounds || catalog_->category(view) != nullptr) {
        category_ = view;
        search_.fill('\0');
    } else if (view == "sound") {
        wanted_tab_ = Tab::Sound;
    } else if (view == "map") {
        wanted_tab_ = Tab::Map;
    } else if (view == "about") {
        wanted_tab_ = Tab::About;
    } else if (view == "downloads") {
        downloads_wanted_ = setup_ != nullptr;
    }
}

void PlayerView::open_file(const std::filesystem::path& file) {
    const std::scoped_lock lock(mailbox_->mutex);
    mailbox_->file = file;
}

void PlayerView::set_search(std::string_view text) noexcept {
    const std::size_t n = std::min(text.size(), search_.size() - 1);
    std::copy_n(text.data(), n, search_.data());
    search_[n] = '\0';
}

std::optional<ImVec4> PlayerView::category_rect(std::string_view name) const {
    for (const auto& [category, rect] : category_rects_) {
        if (category == name) {
            return rect;
        }
    }
    return std::nullopt;
}

std::optional<ImVec4> PlayerView::preset_rect(std::size_t index) const {
    return index < preset_rects_.size() ? std::optional<ImVec4>(preset_rects_[index]) : std::nullopt;
}

std::optional<ImVec4> PlayerView::item_rect(std::size_t index) const {
    for (const auto& [i, rect] : rows_) {
        if (i == index) {
            return rect;
        }
    }
    return std::nullopt;
}

std::optional<ImVec4> PlayerView::key_rect(int note) const {
    if (note < 0 || note > 127 || keys_[static_cast<std::size_t>(note)].z <= keys_[static_cast<std::size_t>(note)].x) {
        return std::nullopt;
    }
    return keys_[static_cast<std::size_t>(note)];
}

void PlayerView::update() {
    {
        const std::scoped_lock lock(scan_->mutex);
        if (scan_->result.has_value()) {
            if (scan_->serial == scan_serial_) { // an older scan's result is passed over
                library_ = std::move(*scan_->result);
                scanning_ = false;
            }
            scan_->result.reset();
        }
    }
    if (generation_ != bus_.project_generation()) { // another project: ids mean nothing there
        generation_ = bus_.project_generation();
        release_audition();
        service_.cancel();
        track_id_ = 0;
        showing_ = 0;
        switched_ = 0;
        shown_zone_ = core::kPlayerMaxZones;
        peaks_.reset();
        peaks_of_ = nullptr;
        message_.clear();
    }
    watch_instrument();
    if (setup_ != nullptr) {
        if (const std::uint64_t n = setup_->installed_count(); n != seen_installs_) {
            seen_installs_ = n;
            rescan(); // the new library shows up in the browser
        }
        const core::SoundSetup::Status s = setup_->status();
        if (s.job != seen_setup_job_ && s.state != core::SoundSetup::State::Running &&
            s.state != core::SoundSetup::State::Idle) {
            seen_setup_job_ = s.job;
            message_ = s.folder + ": " + s.message;
            message_is_error_ = s.state == core::SoundSetup::State::Failed;
            if (!downloads_.libraries.empty()) {
                downloads_ = setup_->list();
            }
        }
    }
    const audio::player::Status& status = service_.status();
    if (status.job != seen_job_ && status.state != audio::player::State::Loading) {
        seen_job_ = status.job;
        message_ = status.message;
        message_is_error_ = status.state == audio::player::State::Failed;
        if (status.job == pack_job_ && !pack_to_add_.empty()) {
            if (status.state == audio::player::State::Done && add_folder_) {
                add_folder_(pack_to_add_);
                rescan();
            } else if (status.state == audio::player::State::Failed) {
                message_ = "Pack refused: " + status.message;
            }
            pack_to_add_.clear();
        }
        if (status.state == audio::player::State::Done) {
            open_track(status.track_id);
            shown_zone_ = core::kPlayerMaxZones;
        }
    }
    std::filesystem::path file;
    std::filesystem::path folder;
    {
        const std::scoped_lock lock(mailbox_->mutex);
        file.swap(mailbox_->file);
        folder.swap(mailbox_->folder);
    }
    if (!folder.empty() && add_folder_) {
        add_folder_(folder);
        rescan();
    }
    if (!file.empty()) {
        if (file.filename() == core::kPackManifest) {
            // A pack: its first instrument is read on the loading thread, and its folder joins the
            // list once that worked (AUDIT_2 H5: the pack was read here, on the interface thread).
            load({file.parent_path(), {}});
            pack_to_add_ = file.parent_path();
            pack_job_ = service_.status().job;
            if (service_.status().state == audio::player::State::Failed) {
                pack_to_add_.clear();
            }
        } else {
            load({file, {}});
        }
    }
}

void PlayerView::open_dialog(bool folder) {
    // SDL calls the callback exactly once, possibly on another thread; the mailbox is shared, so a
    // late answer is harmless even if this view is gone.
    struct Request {
        std::shared_ptr<DialogMailbox> mailbox;
        bool folder;
    };
    auto* request = new Request{mailbox_, folder};
    const SDL_DialogFileCallback answer = [](void* userdata, const char* const* files, int) {
        const std::unique_ptr<Request> owned(static_cast<Request*>(userdata));
        if (files == nullptr || files[0] == nullptr) {
            return;
        }
        const std::scoped_lock lock(owned->mailbox->mutex);
        (owned->folder ? owned->mailbox->folder : owned->mailbox->file) = files[0];
    };
    if (folder) {
        SDL_ShowOpenFolderDialog(answer, request, SDL_GetKeyboardFocus(), nullptr, false);
    } else {
        static const SDL_DialogFileFilter kFilters[] = {{"SFZ instruments and packs", "sfz;json"}, {"All files", "*"}};
        SDL_ShowOpenFileDialog(answer, request, SDL_GetKeyboardFocus(), kFilters, 2, nullptr, false);
    }
}

void PlayerView::new_player_track() {
    const std::uint32_t id = bus_.create_track(core::TrackCategory::Instrument, core::kPlayerName, 0xE0A030FF,
                                               std::string(core::kPlayerId));
    if (id != 0) {
        open_track(id);
    }
}

void PlayerView::draw_toolbar() {
    const float scale = ui_scale();
    const core::TrackModel* current = track();
    ImGui::SetNextItemWidth(190.0F * scale);
    if (ImGui::BeginCombo("##player_track", current != nullptr ? current->name.c_str() : "No player track")) {
        for (const core::TrackModel& t : bus_.model().tracks) {
            if (t.instrument.has_value() && core::is_player(*t.instrument)) {
                ImGui::PushID(static_cast<int>(t.track_id));
                if (ImGui::Selectable(t.name.c_str(), t.track_id == track_id_)) {
                    open_track(t.track_id);
                }
                ImGui::PopID();
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button("New player")) {
        new_player_track();
    }
    ImGui::SetItemTooltip("A new instrument track with an empty player: the next sound you pick goes there");
}

// ---- Browser ----------------------------------------------------------------------------------

void PlayerView::draw_row(std::size_t index, const std::string& label) {
    const core::TrackModel* t = track();
    const core::SoundReference* loaded =
        t != nullptr && t->instrument->sound.has_value() ? &*t->instrument->sound : nullptr;
    const core::LibraryItem& item = library_.items[index];
    const bool here = loaded != nullptr && loaded->path == item.path.string() &&
                      (item.sfz || loaded->instrument_id == item.instrument_id);
    ImGui::PushID(static_cast<int>(index));
    if (ImGui::Selectable(label.c_str(), here)) {
        load({item.path, item.instrument_id});
    }
    rows_.emplace_back(index, last_rect());
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) {
        const std::string kind = item.sfz ? item.path.filename().string() : std::to_string(item.zones) + " zones";
        ImGui::SetTooltip("%s\n%s  -  %s", item.name.c_str(), item.library.c_str(), kind.c_str());
    }
    ImGui::PopID();
}

void PlayerView::draw_tree(const std::vector<std::size_t>& indices) {
    const core::TrackModel* t = track();
    const core::SoundReference* loaded =
        t != nullptr && t->instrument->sound.has_value() ? &*t->instrument->sound : nullptr;
    std::set<std::string> libraries;
    for (const std::size_t i : indices) {
        libraries.insert(library_.items[i].library);
    }
    std::size_t at = 0;
    while (at < indices.size()) {
        const std::string& library = library_.items[indices[at]].library;
        const bool holds = loaded != nullptr && loaded->path.find(library) != std::string::npos;
        const ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanAvailWidth |
                                         (libraries.size() <= 2 || holds ? ImGuiTreeNodeFlags_DefaultOpen : 0);
        const bool open = ImGui::TreeNodeEx(library.c_str(), flags);
        std::string category;
        for (; at < indices.size() && library_.items[indices[at]].library == library; ++at) {
            if (!open) {
                continue;
            }
            const core::LibraryItem& item = library_.items[indices[at]];
            if (item.category != category) {
                category = item.category;
                if (!category.empty()) {
                    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(tokens().text_dim), "%s", category.c_str());
                }
            }
            draw_row(indices[at], item.name);
        }
        if (open) {
            ImGui::TreePop();
        }
    }
}

std::string PlayerView::group_of(const core::LibraryItem& item) const {
    const bool known = item.catalogued || (!item.sfz && catalog_->category(item.category) != nullptr);
    return known ? item.category : std::string(kOtherSounds);
}

void PlayerView::draw_categories() {
    std::map<std::string, std::size_t> counts;
    for (const core::LibraryItem& item : library_.items) {
        ++counts[group_of(item)];
    }
    const auto row = [&](const std::string& name) {
        const auto it = counts.find(name);
        if (it == counts.end()) {
            return;
        }
        if (ImGui::Selectable(name.c_str(), false)) {
            category_ = name;
        }
        const ImVec4 rect = last_rect();
        category_rects_.emplace_back(name, rect);
        const std::string count = std::to_string(it->second);
        ImGui::GetWindowDrawList()->AddText(
            ImVec2(rect.z - ImGui::CalcTextSize(count.c_str()).x - 4.0F * ui_scale(), rect.y),
            ImGui::GetColorU32(ImGuiCol_TextDisabled), count.c_str());
    };
    for (const core::CatalogCategory& c : catalog_->categories()) {
        row(c.name);
    }
    row(kOtherSounds);
}

void PlayerView::draw_category() {
    std::vector<std::size_t> indices;
    for (std::size_t i = 0; i < library_.items.size(); ++i) {
        if (group_of(library_.items[i]) == category_) {
            indices.push_back(i);
        }
    }
    const bool back = ImGui::SmallButton("< All sounds");
    category_rects_.emplace_back(std::string(), last_rect());
    if (back || (indices.empty() && !scanning_)) {
        category_.clear();
        return;
    }
    ImGui::SameLine();
    ImGui::TextUnformatted(category_.c_str());
    if (category_ == kOtherSounds) {
        draw_tree(indices);
        return;
    }
    // Sorted by library already: each one's name stands above its instruments.
    std::string library;
    for (const std::size_t i : indices) {
        if (library_.items[i].library != library) {
            library = library_.items[i].library;
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(tokens().text_dim), "%s", library.c_str());
        }
        draw_row(i, library_.items[i].name);
    }
}

void PlayerView::draw_library_rows() {
    const std::string needle = lower(search_.data());
    if (!needle.empty()) {
        std::size_t found = 0;
        for (std::size_t i = 0; i < library_.items.size(); ++i) {
            const core::LibraryItem& item = library_.items[i];
            if (lower(item.name + " " + item.file_name + " " + item.category + " " + item.library).find(needle) !=
                std::string::npos) {
                draw_row(i, item.name + "  -  " + item.library);
                ++found;
            }
        }
        if (found == 0) {
            ImGui::TextDisabled("Nothing matches");
        }
        return;
    }
    // Categories once the catalogue knows some of the sounds; else the libraries as they are.
    if (std::ranges::none_of(library_.items, [](const core::LibraryItem& item) { return item.catalogued; })) {
        std::vector<std::size_t> all(library_.items.size());
        std::iota(all.begin(), all.end(), std::size_t{0});
        draw_tree(all);
    } else if (category_.empty()) {
        draw_categories();
    } else {
        draw_category();
    }
}

void PlayerView::draw_browser(float width, float height) {
    const float scale = ui_scale();
    rows_.clear();
    category_rects_.clear();
    if (!ImGui::BeginChild("##player_browser", ImVec2(width, height), ImGuiChildFlags_Borders)) {
        ImGui::EndChild();
        return;
    }
    ImGui::SetNextItemWidth(-1.0F);
    ImGui::InputTextWithHint("##player_search", "Search sounds", search_.data(), search_.size());
    const bool installing = setup_ != nullptr && setup_->busy();
    const float buttons = ImGui::GetFrameHeightWithSpacing() * (library_.refused.empty() ? 1.0F : 2.0F) +
                          (width < 250.0F * scale ? ImGui::GetFrameHeightWithSpacing() : 0.0F) +
                          (setup_ != nullptr ? ImGui::GetFrameHeightWithSpacing() : 0.0F) +
                          (installing ? 2.0F * ImGui::GetFrameHeightWithSpacing() : 0.0F);
    if (ImGui::BeginChild("##player_list", ImVec2(0.0F, -buttons))) {
        if (scanning_) {
            ImGui::TextDisabled("Looking through the sound folders...");
        }
        if (library_.items.empty()) {
            if (!scanning_) {
                ImGui::TextWrapped(setup_ != nullptr
                                       ? "No sounds yet. Use Get sounds... below, or add a folder that holds "
                                         "sound packs or SFZ instruments."
                                       : "No sounds yet. Add a folder that holds sound packs or SFZ instruments.");
            }
        } else {
            draw_library_rows();
        }
        if (library_.truncated) {
            ImGui::TextColored(kWarning(), "Too much to list: add smaller folders");
        }
    }
    ImGui::EndChild();
    if (!library_.refused.empty()) {
        ImGui::TextColored(kError(), "%zu pack%s refused", library_.refused.size(),
                           library_.refused.size() == 1 ? "" : "s");
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) {
            std::string text;
            for (std::size_t i = 0; i < library_.refused.size() && i < 8; ++i) {
                text += library_.refused[i].first.filename().string() + ": " + library_.refused[i].second + "\n";
            }
            ImGui::SetTooltip("%s", text.c_str());
        }
    }
    if (ImGui::Button("Add folder...")) {
        open_dialog(true);
    }
    ImGui::SetItemTooltip("A folder with sound packs or SFZ libraries");
    flow(90.0F * scale);
    if (ImGui::Button("Open file...")) {
        open_dialog(false);
    }
    ImGui::SetItemTooltip("One .sfz instrument, or a pack's pack.json");
    flow(70.0F * scale);
    if (ImGui::Button("Rescan")) {
        rescan();
    }
    if (setup_ != nullptr) {
        draw_setup_status();
        if (ImGui::Button("Get sounds...", ImVec2(-1.0F, 0.0F))) {
            downloads_wanted_ = true;
        }
        ImGui::SetItemTooltip("Download free, verified sound libraries with their credits");
        draw_downloads();
    }
    ImGui::EndChild();
}

void PlayerView::draw_setup_status() {
    const core::SoundSetup::Status s = setup_->status();
    if (s.state != core::SoundSetup::State::Running) {
        return;
    }
    const auto mb = [](std::uint64_t bytes) { return static_cast<double>(bytes) / 1.0e6; };
    char text[160]{};
    if (s.phase == "extract") {
        std::snprintf(text, sizeof text, "Unpacking %s...", s.folder.c_str());
    } else if (s.phase == "download") {
        std::snprintf(text, sizeof text, "%s: %.0f of %.0f MB", s.folder.c_str(), mb(s.bytes), mb(s.total));
    } else {
        std::snprintf(text, sizeof text, "Starting %s...", s.folder.c_str());
    }
    ImGui::TextUnformatted(text);
    const float fraction = s.phase == "download" && s.total > 0
                               ? static_cast<float>(static_cast<double>(s.bytes) / static_cast<double>(s.total))
                           : s.phase == "extract" ? 1.0F
                                                  : 0.0F;
    const float cancel = ImGui::CalcTextSize("Cancel").x + 2.0F * ImGui::GetStyle().FramePadding.x +
                         ImGui::GetStyle().ItemSpacing.x;
    ImGui::ProgressBar(fraction, ImVec2(-cancel, 0.0F), "");
    ImGui::SameLine();
    if (ImGui::Button("Cancel##sound_setup")) {
        (void)setup_->cancel();
    }
    ImGui::SetItemTooltip("Stop; nothing is installed and the temporary files are removed");
}

void PlayerView::draw_downloads() {
    const char* const kPopup = "Get sounds";
    if (downloads_wanted_) {
        downloads_wanted_ = false;
        downloads_ = setup_->list();
        confirm_id_.clear();
        setup_error_.clear();
        ImGui::OpenPopup(kPopup);
    }
    const float scale = ui_scale();
    ImGui::SetNextWindowSize(ImVec2(620.0F * scale, 0.0F), ImGuiCond_Appearing);
    if (!ImGui::BeginPopupModal(kPopup, nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        return;
    }
    const auto mb = [](std::uint64_t bytes) { return static_cast<double>(bytes) / 1.0e6; };
    const bool busy = setup_->busy();
    if (!downloads_.error.empty()) {
        ImGui::TextColored(kError(), "%s", downloads_.error.c_str());
    }
    const auto chosen = std::ranges::find(downloads_.libraries, confirm_id_, &core::SoundDownload::id);
    if (chosen != downloads_.libraries.end()) {
        const core::SoundDownload& lib = *chosen;
        std::string authors;
        for (const std::string& a : lib.authors) {
            authors += (authors.empty() ? "" : ", ") + a;
        }
        ImGui::TextUnformatted(lib.folder.c_str());
        ImGui::TextWrapped("By %s. Licence: %s.", authors.c_str(), lib.licence.c_str());
        ImGui::TextWrapped("Downloads %.0f MB from %s", mb(lib.archive_bytes), lib.archive_url.c_str());
        ImGui::TextWrapped("Installs in %s and needs about %.0f MB of free space while installing. The download "
                           "is checked against its SHA-256 before anything is unpacked.",
                           (downloads_.packs / lib.folder).string().c_str(), mb(lib.archive_bytes + lib.unpacked_bytes));
        if (!setup_error_.empty()) {
            ImGui::TextColored(kError(), "%s", setup_error_.c_str());
        }
        ImGui::BeginDisabled(busy);
        if (ImGui::Button("Download and install")) {
            setup_error_ = setup_->start(lib.id);
            if (setup_error_.empty()) {
                confirm_id_.clear();
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Back")) {
            confirm_id_.clear();
            setup_error_.clear();
        }
        ImGui::EndPopup();
        return;
    }
    ImGui::TextWrapped("Free sound libraries checked by Baccan Studio. Each downloads from its authors' "
                       "published archive and installs with its credits; nothing is downloaded until you agree.");
    if (busy) {
        ImGui::TextColored(kWarning(), "Another library is being installed; it can be followed in the browser.");
    }
    if (ImGui::BeginTable("##sound_downloads", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Library", ImGuiTableColumnFlags_WidthStretch, 3.0F);
        ImGui::TableSetupColumn("Licence", ImGuiTableColumnFlags_WidthStretch, 1.2F);
        ImGui::TableSetupColumn("Download", ImGuiTableColumnFlags_WidthStretch, 1.2F);
        ImGui::TableSetupColumn("##action", ImGuiTableColumnFlags_WidthStretch, 1.4F);
        ImGui::TableHeadersRow();
        for (const core::SoundDownload& lib : downloads_.libraries) {
            ImGui::PushID(lib.id.c_str());
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(lib.folder.c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(lib.licence.c_str());
            ImGui::TableNextColumn();
            ImGui::Text("%.0f MB", mb(lib.archive_bytes));
            ImGui::TableNextColumn();
            switch (lib.state) {
            case core::SoundDownload::State::Installed:
                ImGui::TextDisabled("Installed");
                break;
            case core::SoundDownload::State::Conflict:
                ImGui::TextColored(kWarning(), "Folder in use");
                ImGui::SetItemTooltip("%s already holds other files; they are left untouched",
                                      (downloads_.packs / lib.folder).string().c_str());
                break;
            case core::SoundDownload::State::Available:
                ImGui::BeginDisabled(busy);
                if (ImGui::SmallButton("Install...")) {
                    confirm_id_ = lib.id;
                    setup_error_.clear();
                }
                ImGui::EndDisabled();
                break;
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::TextDisabled("Installed in %s", downloads_.packs.string().c_str());
    if (ImGui::Button("Close")) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

// ---- The loaded instrument --------------------------------------------------------------------

const core::SampleSlotModel* PlayerView::shown_zone(const core::TrackModel& t) const {
    if (const core::SampleSlotModel* s = t.instrument->find_sample(shown_zone_)) {
        return s;
    }
    const core::SampleSlotModel* best = nullptr;
    int distance = 1000;
    for (const core::SampleSlotModel& s : t.instrument->slots()) {
        const int d = last_key_ < s.zone.key_low    ? s.zone.key_low - last_key_
                      : last_key_ > s.zone.key_high ? last_key_ - s.zone.key_high
                                                    : 0;
        if (d < distance || (d == distance && best != nullptr && s.zone.velocity_high >= 100 &&
                             best->zone.velocity_high < 100)) {
            best = &s;
            distance = d;
        }
    }
    return best;
}

void PlayerView::draw_header(const core::TrackModel& t) {
    const float scale = ui_scale();
    const core::SoundReference& sound = *t.instrument->sound;
    const float line = ImGui::GetTextLineHeight();
    const bool low = ImGui::GetWindowHeight() < 430.0F * scale;
    const float title = ImGui::GetFontSize() * (low ? 1.25F : 1.6F);
    const float height = title + (low ? 2.0F : 3.0F) * line + (low ? 18.0F : 22.0F) * scale;
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(at, ImVec2(at.x + width, at.y + height), kCard(), 6.0F * scale);
    dl->AddRectFilled(at, ImVec2(at.x + 5.0F * scale, at.y + height), tokens().accent, 6.0F * scale,
                      ImDrawFlags_RoundCornersLeft);
    const float x = at.x + 16.0F * scale;
    const float combo = std::min(190.0F * scale, 0.34F * width);
    const float text_width = width - combo - 40.0F * scale;
    {
        const ImVec4 clip(x, at.y, x + text_width, at.y + height);
        dl->AddText(ImGui::GetFont(), title, ImVec2(x, at.y + 6.0F * scale), kText(), sound.instrument_name.c_str(),
                    nullptr, 0.0F, &clip);
    }
    float y = at.y + title + 10.0F * scale;
    std::string where = sound.pack_name;
    if (!sound.category.empty()) {
        where += (where.empty() ? "" : "  /  ") + sound.category;
    }
    where += (where.empty() ? "" : "  /  ") + std::to_string(t.instrument->slots().size()) + " zones";
    clipped_text(dl, ImVec2(x, y), text_width, kLabel(), where);
    y += line + 2.0F * scale;
    // Who made it, always in sight.
    const std::string licence = sound.licence.empty() ? "licence not stated" : sound.licence;
    const ImVec2 pill = ImGui::CalcTextSize(licence.c_str());
    const std::string authors = sound.authors.empty() ? "author not stated" : "by " + joined(sound.authors);
    const float authors_width = std::min(ImGui::CalcTextSize(authors.c_str()).x, text_width - pill.x - 24.0F * scale);
    clipped_text(dl, ImVec2(x, y), authors_width, sound.authors.empty() ? ImGui::GetColorU32(kWarning()) : kText(),
                 authors);
    const float px = x + authors_width + 12.0F * scale;
    const ImU32 licence_fill = mix(sound.licence.empty() ? tokens().warning : tokens().success, tokens().canvas, 0.5F);
    dl->AddRectFilled(ImVec2(px, y - 1.0F * scale), ImVec2(px + pill.x + 12.0F * scale, y + line + 1.0F * scale),
                      licence_fill,
                      0.5F * line);
    dl->AddText(ImVec2(px + 6.0F * scale, y), text_on(licence_fill), licence.c_str());
    y += line + 4.0F * scale;
    const auto differences = std::ranges::count_if(
        sound.notes, [](const std::string& note) { return !note.starts_with("No effect here"); });
    if (low) { // the requests and the differences are under About this sound
    } else if (!sound.requests.empty()) {
        clipped_text(dl, ImVec2(x, y), text_width, tokens().accent, "The authors ask: " + sound.requests.front());
    } else if (differences > 0) {
        clipped_text(dl, ImVec2(x, y), text_width, kLabel(),
                     std::to_string(differences) + (differences == 1 ? " difference" : " differences") +
                         " from the original (About this sound)");
    }

    ImGui::SetCursorScreenPos(at);
    ImGui::InvisibleButton("##player_card", ImVec2(std::max(1.0F, width - combo - 20.0F * scale), height));
    if (ImGui::IsItemClicked()) {
        wanted_tab_ = Tab::About;
    }
    ImGui::SetItemTooltip("About this sound: authors, source, licence");

    ImGui::SetCursorScreenPos(ImVec2(at.x + width - combo - 10.0F * scale, at.y + 10.0F * scale));
    ImGui::SetNextItemWidth(combo);
    ImGui::BeginDisabled(t.frozen);
    if (ImGui::BeginCombo("##player_preset", "Sound settings", ImGuiComboFlags_HeightLarge)) {
        ImGui::TextDisabled("This instrument");
        for (std::size_t i = 0; i < sound.presets.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::Selectable(sound.presets[i].name.c_str())) {
                set_params(sound.presets[i].params, "Load Preset", false);
            }
            ImGui::PopID();
        }
        ImGui::Separator();
        ImGui::TextDisabled("%s", core::kPlayerName);
        for (std::size_t i = 0; i < pp::kPresets.size(); ++i) {
            ImGui::PushID(static_cast<int>(1000 + i));
            if (ImGui::Selectable(pp::kPresets[i].name)) {
                std::vector<std::pair<std::uint32_t, float>> params;
                for (std::uint32_t p = 0; p < pp::kParamCount; ++p) {
                    params.emplace_back(p, pp::kPresets[i].values[p]);
                }
                set_params(std::move(params), "Load Preset", false);
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    ImGui::SetCursorScreenPos(at);
    ImGui::Dummy(ImVec2(width, height));
}

void PlayerView::draw_waveform(const core::TrackModel& t, ImVec2 size) {
    const float scale = ui_scale();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const ImVec2 corner(at.x + size.x, at.y + size.y);
    ImGui::InvisibleButton("##player_wave", size);
    const core::SampleSlotModel* zone = shown_zone(t);
    if (zone != nullptr && ImGui::IsItemActivated()) {
        audition(t.track_id, std::clamp<int>(zone->zone.root_key, zone->zone.key_low, zone->zone.key_high),
                 static_cast<float>(zone->zone.velocity_high) / 127.0F);
    }
    if (ImGui::IsItemDeactivated()) {
        release_audition();
    }
    ImGui::SetItemTooltip("The sample that sounds. Hold to hear it.");
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(at, corner, kGraphBg(), 5.0F * scale);
    if (zone == nullptr || zone->buffer == nullptr) {
        dl->AddText(ImVec2(at.x + 8.0F * scale, at.y + 6.0F * scale), ImGui::GetColorU32(kError()), "No audio");
        return;
    }
    if (peaks_ == nullptr || peaks_of_ != zone->buffer.get()) {
        peaks_ = std::make_unique<core::WaveformPeaks>(zone->buffer);
        peaks_of_ = zone->buffer.get();
    }
    const std::size_t frames = zone->buffer->frame_count();
    const auto x_of = [&](double frame) {
        return at.x + static_cast<float>(frame / static_cast<double>(frames)) * size.x;
    };
    const float middle = at.y + 0.55F * size.y;
    // Quiet recordings are drawn to fill the height: the shape matters here, not the level.
    const float half = 0.40F * size.y / std::max(0.001F, std::min(1.0F, peaks_->highest()));
    const core::ZonePoints points = core::resolve_zone_points(zone->zone, frames);
    dl->PushClipRect(at, corner, true);
    if (zone->zone.loop != core::ZoneLoop::Off) {
        dl->AddRectFilled(ImVec2(x_of(static_cast<double>(points.loop_start)), at.y),
                          ImVec2(x_of(static_cast<double>(points.loop_end)), corner.y), kLoopFill());
    }
    const double per_pixel = static_cast<double>(frames) / std::max(1.0F, size.x);
    for (float px = 0.0F; px < size.x; px += 1.0F) {
        const auto a = static_cast<std::size_t>(px * per_pixel);
        if (a >= frames) {
            break;
        }
        const std::size_t b = std::min(frames, std::max(a + 1, static_cast<std::size_t>((px + 1.0F) * per_pixel)));
        const auto [llo, lhi] = peaks_->range(0, a, b);
        const auto [rlo, rhi] = peaks_->range(1, a, b);
        const float y0 = middle - std::max(lhi, rhi) * half;
        const float y1 = middle - std::min(llo, rlo) * half;
        dl->AddRectFilled(ImVec2(at.x + px, y0), ImVec2(at.x + px + 1.0F, std::max(y1, y0 + 1.0F)), kWave());
    }
    dl->AddRectFilled(at, ImVec2(x_of(static_cast<double>(points.start)), corner.y), kShade());
    dl->AddRectFilled(ImVec2(x_of(static_cast<double>(points.end)), at.y), corner, kShade());
    if (zone->zone.loop != core::ZoneLoop::Off) {
        for (const std::uint64_t frame : {points.loop_start, points.loop_end}) {
            const float x = x_of(static_cast<double>(frame));
            dl->AddLine(ImVec2(x, at.y), ImVec2(x, corner.y), kLoop(), 1.5F * scale);
        }
    }
    if (const audio::AudioDevice* dev = device()) {
        std::uint32_t playing = 0;
        double frame = 0.0;
        if (dev->sample_playhead(playing, frame) && playing == zone->slot) {
            const float x = x_of(frame);
            dl->AddLine(ImVec2(x, at.y), ImVec2(x, corner.y), tokens().accent, 2.0F * scale);
        }
    }
    std::string text = zone->name + "   root " + core::note_name(zone->zone.root_key) + "   keys " +
                       core::note_name(zone->zone.key_low) + " - " + core::note_name(zone->zone.key_high);
    if (zone->zone.sequence_length > 1) {
        text += "   round robin " + std::to_string(zone->zone.sequence_position) + "/" +
                std::to_string(zone->zone.sequence_length);
    }
    if (zone->zone.loop != core::ZoneLoop::Off) {
        text += "   looped";
    }
    dl->AddRectFilled(at, ImVec2(corner.x, at.y + ImGui::GetTextLineHeight() + 4.0F * scale),
                      with_alpha(tokens().canvas, 210.0F / 255.0F), 5.0F * scale, ImDrawFlags_RoundCornersTop);
    clipped_text(dl, ImVec2(at.x + 8.0F * scale, at.y + 2.0F * scale), size.x - 16.0F * scale, kLabel(), text);
    dl->PopClipRect();
}

void PlayerView::draw_envelope(const core::TrackModel& t, ImVec2 size) {
    const float scale = ui_scale();
    const core::SampleSlotModel* zone = shown_zone(t);
    const core::ZoneEnvelope own = zone != nullptr && zone->zone.envelope.has_value() ? *zone->zone.envelope
                                                                                      : core::ZoneEnvelope{};
    const float attack = own.attack_s + bs::envelope_seconds(value(t, pp::kAttack));
    const float decay = own.decay_s * pp::time_scale(value(t, pp::kDecay), pp::kDecayRange);
    const float release = own.release_s * pp::time_scale(value(t, pp::kRelease), pp::kReleaseRange);

    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##player_envelope", size);
    envelope_rect_ = last_rect();
    const float pad = 7.0F * scale;
    const float left = at.x + pad;
    const float width = size.x - 2.0F * pad;
    const float top = at.y + pad + ImGui::GetTextLineHeight();
    const float bottom = at.y + size.y - pad;
    const float segment = 0.29F * width; // ten seconds, on a square-root axis
    const auto span = [segment](float s) { return segment * std::sqrt(std::clamp(s, 0.0F, 10.0F) / 10.0F); };
    const auto seconds = [segment](float x) {
        const float u = std::clamp(x / segment, 0.0F, 1.0F);
        return 10.0F * u * u;
    };
    const ImVec2 p0(left, bottom);
    const ImVec2 peak(left + span(attack), top);
    const ImVec2 hold(peak.x + span(own.hold_s), top);
    const float level = bottom - own.sustain * (bottom - top);
    const ImVec2 held(hold.x + span(decay), level);
    const ImVec2 off(held.x + 0.10F * width, level);
    const ImVec2 silent(off.x + span(release), bottom);

    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const std::array<ImVec2, 3> nodes{peak, held, silent};
    if (ImGui::IsItemActivated() && !t.frozen) {
        envelope_node_ = 0;
        float best = 1.0e9F;
        for (int i = 0; i < 3; ++i) {
            const float dx = nodes[static_cast<std::size_t>(i)].x - mouse.x;
            const float dy = nodes[static_cast<std::size_t>(i)].y - mouse.y;
            if (dx * dx + dy * dy < best) {
                best = dx * dx + dy * dy;
                envelope_node_ = i;
            }
        }
        bus_.break_coalescing();
    }
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 1.0F)) {
        const auto scaled = [](float wanted, float original, float range) {
            const float ratio = std::max(wanted, original / range) / std::max(original, 1.0e-4F);
            return std::clamp(0.5F * (std::log(ratio) / std::log(range) + 1.0F), 0.0F, 1.0F);
        };
        if (envelope_node_ == 0) {
            const float add = std::max(0.0F, seconds(mouse.x - left) - own.attack_s);
            set_params({{pp::kAttack, std::cbrt(add / 10.0F)}}, "Attack", true);
        } else if (envelope_node_ == 1 && own.decay_s > 0.0F) {
            set_params({{pp::kDecay, scaled(seconds(mouse.x - hold.x), own.decay_s, pp::kDecayRange)}}, "Decay", true);
        } else if (envelope_node_ == 2) {
            set_params({{pp::kRelease, scaled(seconds(mouse.x - off.x), own.release_s, pp::kReleaseRange)}},
                       "Release", true);
        }
    }
    if (ImGui::IsItemDeactivated()) {
        envelope_node_ = -1;
        bus_.break_coalescing();
    }
    // `set_params` / `break_coalescing` above may replace `bus_.model().tracks`, invalidating `t`.
    ImGui::SetItemTooltip("Drag the points: attack, decay and release of this sound");

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 corner(at.x + size.x, at.y + size.y);
    dl->AddRectFilled(at, corner, kGraphBg(), 5.0F * scale);
    dl->PushClipRect(at, corner, true);
    for (int i = 1; i < 4; ++i) {
        const float y = top + (bottom - top) * static_cast<float>(i) / 4.0F;
        dl->AddLine(ImVec2(left, y), ImVec2(left + width, y), kGraphGrid());
    }
    std::vector<ImVec2> curve{p0, peak, hold};
    constexpr int kSteps = 24; // decay and release fall exponentially, to -60 dB at their time
    for (int i = 1; i <= kSteps; ++i) {
        const float u = static_cast<float>(i) / kSteps;
        const float l = own.sustain + (1.0F - own.sustain) * std::pow(0.001F, u);
        curve.emplace_back(hold.x + u * (held.x - hold.x), i == kSteps ? held.y : bottom - l * (bottom - top));
    }
    curve.push_back(off);
    for (int i = 1; i <= kSteps; ++i) {
        const float u = static_cast<float>(i) / kSteps;
        const float l = i == kSteps ? 0.0F : own.sustain * std::pow(0.001F, u);
        curve.emplace_back(off.x + u * (silent.x - off.x), bottom - l * (bottom - top));
    }
    for (std::size_t i = 1; i < curve.size(); ++i) {
        dl->AddQuadFilled(ImVec2(curve[i - 1].x, bottom), curve[i - 1], curve[i], ImVec2(curve[i].x, bottom), kAmpFill());
    }
    dl->AddPolyline(curve.data(), static_cast<int>(curve.size()), tokens().accent, 2.0F * scale);
    dl->AddLine(ImVec2(off.x, top), ImVec2(off.x, bottom), kGraphGrid()); // where the key is let go
    for (int i = 0; i < 3; ++i) {
        const float r = (envelope_node_ == i ? 6.0F : 4.5F) * scale;
        dl->AddCircleFilled(nodes[static_cast<std::size_t>(i)], r, kNode());
        dl->AddCircle(nodes[static_cast<std::size_t>(i)], r, tokens().accent, 0, 1.5F * scale);
    }
    const auto time = [](float s) {
        char text[24]{};
        if (s < 1.0F) {
            std::snprintf(text, sizeof text, "%.0f ms", static_cast<double>(s * 1000.0F));
        } else {
            std::snprintf(text, sizeof text, "%.2f s", static_cast<double>(s));
        }
        return std::string(text);
    };
    const std::string text = "SHAPE   A " + time(attack) + "   D " + time(decay) + "   R " + time(release);
    clipped_text(dl, ImVec2(left, at.y + 3.0F * scale), width, kLabel(), text);
    dl->PopClipRect();
}

void PlayerView::draw_tone(const core::TrackModel& t, ImVec2 size) {
    const float scale = ui_scale();
    float tone = value(t, pp::kTone);
    float resonance = value(t, pp::kResonance);
    float contour = pp::contour_octaves(value(t, pp::kContour));
    float velocity_tone = value(t, pp::kVelocityTone);

    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##player_tone", size);
    tone_rect_ = last_rect();
    const float pad = 7.0F * scale;
    const float left = at.x + pad;
    const float width = size.x - 2.0F * pad;
    const float top = at.y + pad + ImGui::GetTextLineHeight();
    const float bottom = at.y + size.y - pad;
    const float zero = top + 0.38F * (bottom - top); // 0 dB
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    if (ImGui::IsItemActivated() && !t.frozen) {
        tone_drag_ = true;
        bus_.break_coalescing();
    }
    if (tone_drag_ && ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 1.0F)) {
        set_params({{pp::kTone, std::clamp((mouse.x - left) / width, 0.0F, 1.0F)},
                    {pp::kResonance, std::clamp((zero - mouse.y) / std::max(1.0F, zero - top), 0.0F, 1.0F)}},
                   "Tone", true);
        if (const core::TrackModel* now = track()) {
            tone = value(*now, pp::kTone);
            resonance = value(*now, pp::kResonance);
            contour = pp::contour_octaves(value(*now, pp::kContour));
            velocity_tone = value(*now, pp::kVelocityTone);
        }
    }
    if (ImGui::IsItemDeactivated()) {
        tone_drag_ = false;
        bus_.break_coalescing();
    }
    ImGui::SetItemTooltip("Drag: left and right for the tone, up for resonance");

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 corner(at.x + size.x, at.y + size.y);
    dl->AddRectFilled(at, corner, kGraphBg(), 5.0F * scale);
    dl->PushClipRect(at, corner, true);
    for (const float hz : {100.0F, 1000.0F, 10000.0F}) {
        const float x = left + width * std::log(hz / 20.0F) / std::log(1000.0F);
        dl->AddLine(ImVec2(x, top), ImVec2(x, bottom), kGraphGrid());
    }
    dl->AddLine(ImVec2(left, zero), ImVec2(left + width, zero), kGraphGrid());
    const bool open = tone >= 0.999F && resonance <= 0.001F && std::fabs(contour) < 0.02F &&
                      velocity_tone <= 0.001F;
    const double cutoff = bs::cutoff_hz(tone);
    const auto curve_at = [&](double cut, ImU32 line, bool filled) {
        std::vector<ImVec2> curve;
        constexpr int kSteps = 96;
        for (int i = 0; i <= kSteps; ++i) {
            const float u = static_cast<float>(i) / kSteps;
            const double hz = 20.0 * std::pow(1000.0, static_cast<double>(u));
            const std::complex<double> s(0.0, hz / cut);
            const double k = 2.0 - 1.96 * static_cast<double>(resonance);
            const double gain = open ? 1.0 : std::abs(1.0 / (s * s + k * s + 1.0));
            const double db = std::clamp(20.0 * std::log10(std::max(gain, 1.0e-6)), -36.0, 30.0);
            const float y = db >= 0.0 ? zero - static_cast<float>(db / 30.0) * (zero - top)
                                      : zero + static_cast<float>(-db / 36.0) * (bottom - zero);
            curve.emplace_back(left + u * width, y);
        }
        if (filled) {
            for (std::size_t i = 1; i < curve.size(); ++i) {
                dl->AddQuadFilled(ImVec2(curve[i - 1].x, bottom), curve[i - 1], curve[i], ImVec2(curve[i].x, bottom),
                                  kToneFill());
            }
        }
        dl->AddPolyline(curve.data(), static_cast<int>(curve.size()), line, (filled ? 2.0F : 1.0F) * scale);
    };
    if (std::fabs(contour) >= 0.02F) { // where the contour starts the note
        curve_at(std::clamp(cutoff * std::pow(2.0, static_cast<double>(contour)), 20.0, 20000.0),
                 with_alpha(tokens().info, 110.0F / 255.0F), false);
    }
    curve_at(cutoff, kToneLine(), true);
    const ImVec2 node(left + tone * width, zero - resonance * (zero - top));
    dl->AddCircleFilled(node, (tone_drag_ ? 6.0F : 4.5F) * scale, kNode());
    dl->AddCircle(node, (tone_drag_ ? 6.0F : 4.5F) * scale, kToneLine(), 0, 1.5F * scale);
    char hz[48]{};
    pp::format_value(pp::kTone, tone, hz, sizeof hz);
    const std::string text = std::string("TONE   ") + hz;
    clipped_text(dl, ImVec2(left, at.y + 3.0F * scale), width, kLabel(), text);
    dl->PopClipRect();
}

void PlayerView::draw_sound_tab(const core::TrackModel& t) {
    const float scale = ui_scale();
    const float width = ImGui::GetContentRegionAvail().x;
    const bool side = width >= 520.0F * scale;
    const float graph_width = side ? 0.5F * (width - ImGui::GetStyle().ItemSpacing.x) : width;
    const float graph_height = std::clamp(0.26F * ImGui::GetContentRegionAvail().y, 84.0F * scale, 170.0F * scale);
    ImGui::BeginDisabled(t.frozen);
    draw_envelope(t, ImVec2(graph_width, graph_height));
    if (side) {
        ImGui::SameLine();
    }
    if (const core::TrackModel* now = track()) {
        draw_tone(*now, ImVec2(graph_width, graph_height));
    }

    struct Control {
        std::uint32_t id;
        const char* label;
    };
    struct Group {
        const char* name;
        std::vector<Control> controls;
    };
    static const std::array<Group, 6> kGroups{{
        {"SHAPE", {{pp::kAttack, "Attack"}, {pp::kDecay, "Decay"}, {pp::kRelease, "Release"}}},
        {"TONE", {{pp::kTone, "Tone"}, {pp::kResonance, "Reso"}, {pp::kContour, "Contour"},
                  {pp::kContourTime, "Time"}}},
        {"TOUCH", {{pp::kVelocity, "Velocity"}, {pp::kVelocityTone, "To Tone"}}},
        {"MOTION", {{pp::kVibrato, "Vibrato"}, {pp::kVibratoRate, "Rate"}, {pp::kVibratoFade, "Fade In"}}},
        {"SOUND", {{pp::kVolume, "Volume"}, {pp::kPan, "Pan"}, {pp::kDrive, "Drive"}}},
        {"PLAYING", {{pp::kTranspose, "Transpose"}, {pp::kFineTune, "Fine"}, {pp::kVoiceMode, "Mode"},
                     {pp::kGlide, "Glide"}, {pp::kBendRange, "Bend"}, {pp::kPolyphony, "Voices"}}},
    }};
    const float cell = 76.0F * scale;
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    bool first = true;
    for (const Group& group : kGroups) {
        const float wanted = static_cast<float>(group.controls.size()) * (cell + spacing);
        if (!first) {
            flow(std::min(wanted, ImGui::GetContentRegionAvail().x) + 2.0F * spacing);
        }
        first = false;
        ImGui::BeginGroup();
        ImGui::TextDisabled("%s", group.name);
        const float start = ImGui::GetCursorScreenPos().x;
        const float right = start + ImGui::GetContentRegionAvail().x;
        for (std::size_t i = 0; i < group.controls.size(); ++i) {
            if (i > 0 && ImGui::GetItemRectMax().x + spacing + cell <= right) {
                ImGui::SameLine();
            }
            if (const core::TrackModel* now = track()) {
                knob(*now, group.controls[i].id, group.controls[i].label);
            }
        }
        ImGui::EndGroup();
    }
    ImGui::EndDisabled();
}

void PlayerView::draw_map_tab(const core::TrackModel& t, float height) {
    const float scale = ui_scale();
    const std::vector<core::SampleSlotModel>& zones = t.instrument->slots();
    std::map<std::tuple<int, int, int, int>, int> cells; // keys and velocities -> samples there
    int low = 127;
    int high = 0;
    std::set<const core::AudioClipBuffer*> buffers;
    std::size_t bytes = 0;
    for (const core::SampleSlotModel& s : zones) {
        ++cells[{s.zone.key_low, s.zone.key_high, s.zone.velocity_low, s.zone.velocity_high}];
        low = std::min<int>(low, s.zone.key_low);
        high = std::max<int>(high, s.zone.key_high);
        if (s.buffer != nullptr && buffers.insert(s.buffer.get()).second) {
            bytes += s.buffer->frame_count() * 2U * sizeof(float);
        }
    }
    low = std::max(0, std::min(low, high) - 2);
    high = std::min(127, high + 2);
    const ImVec2 size(ImGui::GetContentRegionAvail().x,
                      std::max(90.0F * scale, height - ImGui::GetTextLineHeightWithSpacing() - 8.0F * scale));
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const ImVec2 corner(at.x + size.x, at.y + size.y);
    ImGui::InvisibleButton("##player_map", size);
    map_rect_ = last_rect();
    const float key_width = size.x / static_cast<float>(high - low + 1);
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const int key = std::clamp(low + static_cast<int>((mouse.x - at.x) / key_width), 0, 127);
    const int velocity = std::clamp(static_cast<int>(127.0F * (corner.y - mouse.y) / size.y) + 1, 1, 127);
    if (ImGui::IsItemActivated()) {
        last_key_ = key;
        audition(t.track_id, key, static_cast<float>(velocity) / 127.0F);
    }
    if (ImGui::IsItemDeactivated()) {
        release_audition();
    }
    if (ImGui::IsItemHovered()) {
        const auto here = std::ranges::count_if(zones, [key, velocity](const core::SampleSlotModel& s) {
            return key >= s.zone.key_low && key <= s.zone.key_high && velocity >= s.zone.velocity_low &&
                   velocity <= s.zone.velocity_high;
        });
        ImGui::SetTooltip("%s, velocity %d: %d zone%s", core::note_name(key).c_str(), velocity, static_cast<int>(here),
                          here == 1 ? "" : "s");
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(at, corner, kGraphBg(), 5.0F * scale);
    dl->PushClipRect(at, corner, true);
    for (int note = low; note <= high; ++note) {
        if (note % 12 == 0) {
            const float x = at.x + static_cast<float>(note - low) * key_width;
            dl->AddLine(ImVec2(x, at.y), ImVec2(x, corner.y), kGraphGrid());
            dl->AddText(ImVec2(x + 3.0F * scale, corner.y - ImGui::GetTextLineHeight()), kLabel(),
                        core::note_name(note).c_str());
        }
    }
    const core::SampleSlotModel* shown = shown_zone(t);
    std::uint32_t playing = 0;
    double frame = 0.0;
    const bool sounding = device() != nullptr && device()->sample_playhead(playing, frame);
    for (const auto& [cell, count] : cells) {
        const auto& [key_low, key_high, vel_low, vel_high] = cell;
        const ImVec2 a(at.x + static_cast<float>(key_low - low) * key_width + 1.0F,
                       corner.y - size.y * static_cast<float>(vel_high) / 127.0F + 1.0F);
        const ImVec2 b(at.x + static_cast<float>(key_high + 1 - low) * key_width - 1.0F,
                       corner.y - size.y * static_cast<float>(vel_low - 1) / 127.0F - 1.0F);
        const bool lit = sounding && shown != nullptr && shown->zone.key_low == key_low &&
                         shown->zone.key_high == key_high && shown->zone.velocity_low == vel_low &&
                         shown->zone.velocity_high == vel_high;
        dl->AddRectFilled(a, b, lit ? with_alpha(tokens().accent, 200.0F / 255.0F)
                                    : with_alpha(tokens().accent, static_cast<float>(std::min(40 + 14 * count, 120)) / 255.0F),
                          2.0F * scale);
        dl->AddRect(a, b, with_alpha(tokens().accent, 170.0F / 255.0F), 2.0F * scale);
        if (count > 1 && b.x - a.x > 22.0F * scale && b.y - a.y > ImGui::GetTextLineHeight()) {
            dl->AddText(ImVec2(a.x + 3.0F * scale, a.y + 1.0F * scale), kText(), ("x" + std::to_string(count)).c_str());
        }
    }
    dl->PopClipRect();
    ImGui::TextDisabled("%zu zones, %zu samples, %.0f MB in memory. Louder notes are higher; click to play.",
                        zones.size(), buffers.size(), static_cast<double>(bytes) / 1.0e6);
}

void PlayerView::draw_about_tab(const core::TrackModel& t) {
    const core::SoundReference& sound = *t.instrument->sound;
    const auto field = [](const char* name, const std::string& text) {
        ImGui::TextDisabled("%s", name);
        ImGui::SameLine(110.0F * ui_scale());
        if (text.empty()) {
            ImGui::TextColored(kWarning(), "not stated");
        } else {
            ImGui::TextWrapped("%s", text.c_str());
        }
    };
    ImGui::SeparatorText("About this sound");
    field("Sound", sound.instrument_name);
    field(sound.origin == "sfz" ? "Library" : "Pack",
          sound.pack_name + (sound.pack_version.empty() ? "" : "  " + sound.pack_version));
    field("Authors", joined(sound.authors));
    field("Licence", sound.licence);
    field("Source", sound.source);
    if (sound.source.starts_with("https://") || sound.source.starts_with("http://")) {
        ImGui::SetCursorPosX(110.0F * ui_scale());
        if (ImGui::SmallButton("Open in the web browser")) {
            const std::string url = sound.source.substr(0, sound.source.find_first_of(" ,"));
            (void)SDL_OpenURL(url.c_str());
        }
    }
    field("Version", sound.source_version);
    if (sound.authors.empty() || sound.licence.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, kWarning());
        ImGui::TextWrapped("The files do not say who made this sound or under which licence. Find out before you "
                           "share music made with it. A credits.json beside the instrument can say it.");
        ImGui::PopStyleColor();
    }
    if (!sound.requests.empty()) {
        ImGui::SeparatorText("What the authors ask");
        for (const std::string& request : sound.requests) {
            ImGui::Bullet();
            ImGui::TextWrapped("%s", request.c_str());
        }
    }
    // Every sample names its own authors; list each combination once.
    std::map<std::tuple<std::string, std::string, std::string>, int> credits;
    for (const core::SampleSlotModel& s : t.instrument->slots()) {
        ++credits[{s.credit.author, s.credit.source, s.credit.licence}];
    }
    if (credits.size() > 1) {
        ImGui::SeparatorText("Samples");
        for (const auto& [credit, count] : credits) {
            const auto& [author, source, licence] = credit;
            ImGui::Bullet();
            ImGui::TextWrapped("%d zone%s: %s - %s - %s", count, count == 1 ? "" : "s",
                               author.empty() ? "author not stated" : author.c_str(),
                               source.empty() ? "source not stated" : source.c_str(),
                               licence.empty() ? "licence not stated" : licence.c_str());
        }
    }
    if (!sound.notes.empty()) {
        ImGui::SeparatorText("Differences from the original");
        ImGui::TextDisabled("What this player does not reproduce, or loads in one fixed way.");
        for (const std::string& note : sound.notes) {
            ImGui::Bullet();
            ImGui::TextWrapped("%s", note.c_str());
        }
    }
    ImGui::SeparatorText("In this project");
    ImGui::TextWrapped("The samples this sound uses are saved inside the .baccan project: it opens without the %s.",
                       sound.origin == "sfz" ? "library" : "pack");
    ImGui::TextDisabled("Loaded from");
    ImGui::TextWrapped("%s", sound.path.c_str());
}

void PlayerView::audition(std::uint32_t track_id, int note, float velocity) {
    if (auditioning_ == note && auditioning_track_ == track_id) {
        return;
    }
    release_audition();
    auditioning_ = note;
    auditioning_track_ = track_id;
    engine_.submit_command(audio::EngineCommand::make_note_on(track_id, static_cast<std::uint8_t>(note), velocity));
}

void PlayerView::release_audition() {
    if (auditioning_ >= 0) {
        engine_.submit_command(
            audio::EngineCommand::make_note_off(auditioning_track_, static_cast<std::uint8_t>(auditioning_)));
        auditioning_ = -1;
    }
}

void PlayerView::draw_keyboard(const core::TrackModel& t, ImVec2 size) {
    const float scale = ui_scale();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    keys_.fill(ImVec4(0.0F, 0.0F, 0.0F, 0.0F));
    std::array<bool, 128> mapped{};
    int low = 127;
    int high = 0;
    for (const core::SampleSlotModel& s : t.instrument->slots()) {
        for (int note = s.zone.key_low; note <= s.zone.key_high; ++note) {
            mapped[static_cast<std::size_t>(note)] = true;
        }
        // An instrument's range, not counting zones that stretch to the ends of the keyboard.
        low = std::min<int>(low, std::max(s.zone.key_low, std::min<std::uint8_t>(s.zone.root_key, s.zone.key_high)));
        high = std::max<int>(high, std::min(s.zone.key_high, std::max(s.zone.root_key, s.zone.key_low)));
    }
    // As many octaves as fit, around the instrument's range.
    const int octaves = std::clamp(static_cast<int>(size.x / (7.0F * 14.0F * scale)), 2, 10);
    const int centre = low <= high ? (low + high) / 2 : 60;
    const int first = std::clamp((centre / 12 - octaves / 2) * 12, 0, 12 * std::max(0, 11 - octaves));
    int whites = 0;
    for (int note = first; note < std::min(128, first + octaves * 12); ++note) {
        whites += black_key(note) ? 0 : 1;
    }
    const float white_w = size.x / static_cast<float>(std::max(1, whites));
    int white = 0;
    for (int note = first; note < std::min(128, first + octaves * 12); ++note) {
        if (black_key(note)) {
            const float x = at.x + static_cast<float>(white) * white_w - 0.3F * white_w;
            keys_[static_cast<std::size_t>(note)] = {x, at.y, x + 0.6F * white_w, at.y + 0.6F * size.y};
        } else {
            const float x = at.x + static_cast<float>(white) * white_w;
            keys_[static_cast<std::size_t>(note)] = {x, at.y, x + white_w, at.y + size.y};
            ++white;
        }
    }
    ImGui::InvisibleButton("##player_keys", size);
    if (ImGui::IsItemActive()) {
        const ImVec2 m = ImGui::GetIO().MousePos;
        int under = -1;
        for (const bool black : {true, false}) { // black keys lie on top
            for (int note = 0; note < 128 && under < 0; ++note) {
                const ImVec4& r = keys_[static_cast<std::size_t>(note)];
                if (black_key(note) == black && r.z > r.x && m.x >= r.x && m.x < r.z && m.y >= r.y && m.y < r.w) {
                    under = note;
                }
            }
        }
        if (under >= 0) {
            const ImVec4& r = keys_[static_cast<std::size_t>(under)];
            const float velocity = std::clamp(0.2F + 0.8F * (m.y - r.y) / std::max(1.0F, r.w - r.y), 0.05F, 1.0F);
            if (under != auditioning_) {
                last_key_ = under;
                shown_zone_ = core::kPlayerMaxZones; // follow the key until the engine says which zone
            }
            audition(t.track_id, under, velocity);
        }
    }
    if (ImGui::IsItemDeactivated()) {
        release_audition();
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (const bool black : {false, true}) {
        for (int note = 0; note < 128; ++note) {
            const ImVec4& r = keys_[static_cast<std::size_t>(note)];
            if (black_key(note) != black || r.z <= r.x) {
                continue;
            }
            ImU32 colour = black ? tokens().key_black : tokens().key_white;
            if (mapped[static_cast<std::size_t>(note)]) {
                colour = black ? mix(tokens().key_black, tokens().accent, 0.45F) : mix(tokens().key_white, tokens().accent, 0.4F);
            }
            if (auditioning_ == note) {
                colour = tokens().accent;
            }
            dl->AddRectFilled(ImVec2(r.x, r.y), ImVec2(r.z - 1.0F, r.w), colour, 2.0F);
            if (!black && note % 12 == 0 && r.z - r.x > 15.0F * scale) {
                dl->AddText(ImVec2(r.x + 2.0F, r.w - ImGui::GetTextLineHeight()), text_on(colour),
                            core::note_name(note).c_str());
            }
        }
    }
}

void PlayerView::draw_empty(ImVec2 size) {
    const float scale = ui_scale();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(at, ImVec2(at.x + size.x, at.y + size.y), kGraphBg(), 8.0F * scale);
    const std::array<std::string, 3> lines{
        "Pick a sound on the left",
        "One click loads it, with the names of the people who made it.",
        scanning_ && library_.items.empty() ? "Looking through the sound folders..."
        : library_.items.empty()            ? "Nothing found yet: use Add folder..."
                                            : "Then play: keyboard, piano roll or MIDI."};
    float y = at.y + 0.38F * size.y;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const float font = ImGui::GetFontSize() * (i == 0 ? 1.5F : 1.0F);
        const ImVec2 text = ImGui::GetFont()->CalcTextSizeA(font, 10000.0F, 0.0F, lines[i].c_str());
        dl->AddText(ImGui::GetFont(), font, ImVec2(at.x + std::max(8.0F, 0.5F * (size.x - text.x)), y),
                    i == 0 ? kText() : kLabel(), lines[i].c_str());
        y += font + 8.0F * scale;
    }
    ImGui::Dummy(size);
}

void PlayerView::draw_presets(const core::TrackModel& t) {
    const std::vector<core::InstrumentPreset>& presets = t.instrument->sound->presets;
    if (presets.size() < 2) {
        return; // only the instrument's default: nothing to choose
    }
    const core::InstrumentPreset* chosen = nullptr;
    ImGui::BeginDisabled(t.frozen);
    for (std::size_t i = 0; i < presets.size(); ++i) {
        const char* label = i == 0 ? "Default" : presets[i].name.c_str();
        const bool active = std::ranges::all_of(presets[i].params, [&](const auto& p) {
            return std::fabs(value(t, p.first) - p.second) < 1e-4F;
        });
        if (i > 0) {
            flow(ImGui::CalcTextSize(label).x + 2.0F * ImGui::GetStyle().FramePadding.x);
        }
        ImGui::PushID(static_cast<int>(i));
        if (active) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImGui::ColorConvertU32ToFloat4(tokens().accent));
            ImGui::PushStyleColor(ImGuiCol_Text, tokens().on_accent);
        }
        if (ImGui::SmallButton(label)) {
            chosen = &presets[i];
        }
        preset_rects_.push_back(last_rect());
        if (active) {
            ImGui::PopStyleColor(2);
        }
        ImGui::PopID();
    }
    ImGui::EndDisabled();
    if (chosen != nullptr) {
        set_params(chosen->params, "Load Preset", false);
    }
}

void PlayerView::draw_instrument(float height) {
    const float scale = ui_scale();
    const core::TrackModel* t = track();
    const bool loading = service_.busy();
    if (loading) {
        char text[160]{};
        std::snprintf(text, sizeof text, "Loading %s...  %.0f %%",
                      service_.status().source.path.stem().string().c_str(),
                      static_cast<double>(service_.progress() * 100.0F));
        ImGui::ProgressBar(service_.progress(), ImVec2(-90.0F * scale, 0.0F), text);
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) {
            service_.cancel();
        }
    } else if (!message_.empty() && message_is_error_) {
        ImGui::PushStyleColor(ImGuiCol_Text, kError());
        ImGui::TextWrapped("%s", message_.c_str());
        ImGui::PopStyleColor();
    }
    if (t == nullptr || !t->instrument->sound.has_value() || t->instrument->slots().empty()) {
        draw_empty(ImGui::GetContentRegionAvail());
        return;
    }
    // The sample that sounds, or the one the last key would play.
    if (const audio::AudioDevice* dev = device()) {
        std::uint32_t playing = 0;
        double frame = 0.0;
        if (dev->sample_playhead(playing, frame)) {
            shown_zone_ = playing;
        }
    }
    draw_header(*t);
    if (t = track(); t == nullptr || !t->instrument->sound.has_value() || t->instrument->slots().empty()) {
        return;
    }
    draw_presets(*t);
    if (t = track(); t == nullptr || !t->instrument->sound.has_value() || t->instrument->slots().empty()) {
        return;
    }
    // In a low window the controls come first: the waveform makes room.
    const bool low = height < 430.0F * scale;
    const float keys = low ? 30.0F * scale : std::clamp(0.09F * height, 40.0F * scale, 64.0F * scale);
    if (!low) {
        const float wave = std::clamp(0.17F * height, 60.0F * scale, 130.0F * scale);
        draw_waveform(*t, ImVec2(ImGui::GetContentRegionAvail().x, wave));
    }
    const float tabs = std::max(60.0F * scale, ImGui::GetContentRegionAvail().y - keys -
                                                   ImGui::GetStyle().ItemSpacing.y);
    if (ImGui::BeginChild("##player_tabs", ImVec2(0.0F, tabs))) {
        if (ImGui::BeginTabBar("##player_tab_bar")) {
            const auto item = [this](Tab tab, const char* name) {
                const ImGuiTabItemFlags flags =
                    wanted_tab_ == tab ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
                const bool open = ImGui::BeginTabItem(name, nullptr, flags);
                if (open) {
                    tab_ = tab;
                }
                return open;
            };
            if (item(Tab::Sound, "Sound")) {
                if (ImGui::BeginChild("##player_sound")) {
                    if (const core::TrackModel* now = track()) {
                        draw_sound_tab(*now);
                    }
                }
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
            if (item(Tab::Map, "Map")) {
                if (const core::TrackModel* now = track()) {
                    draw_map_tab(*now, ImGui::GetContentRegionAvail().y);
                }
                ImGui::EndTabItem();
            }
            if (item(Tab::About, "About this sound")) {
                if (ImGui::BeginChild("##player_about")) {
                    if (const core::TrackModel* now = track()) {
                        draw_about_tab(*now);
                    }
                }
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
            if (wanted_tab_ == tab_) {
                wanted_tab_.reset();
            }
            ImGui::EndTabBar();
        }
    }
    ImGui::EndChild();
    if (const core::TrackModel* now = track()) {
        draw_keyboard(*now, ImVec2(ImGui::GetContentRegionAvail().x, keys));
    }
}

void PlayerView::draw() {
    preset_rects_.clear();
    if (!scanned_) {
        rescan();
    }
    watch_instrument(); // the instrument may have been swapped earlier in this frame
    if (switched_ != 0) {
        return; // before another player is taken up
    }
    if (track() == nullptr) { // show the first player there is
        for (const core::TrackModel& t : bus_.model().tracks) {
            if (t.instrument.has_value() && core::is_player(*t.instrument)) {
                open_track(t.track_id);
                break;
            }
        }
    }
    if (const core::TrackModel* t = track()) {
        showing_ = t->track_id;
    }
    const float scale = ui_scale();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    wide_ = avail.x >= 760.0F * scale;
    const float browser = std::clamp(0.26F * avail.x, 180.0F * scale, 340.0F * scale);
    const float height = std::max(avail.y, 240.0F * scale);
    draw_browser(browser, height);
    ImGui::SameLine();
    if (ImGui::BeginChild("##player_instrument", ImVec2(0.0F, height))) {
        draw_instrument(height);
    }
    ImGui::EndChild();
}

} // namespace baccan::ui
