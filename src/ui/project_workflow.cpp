#include "ui/project_workflow.hpp"

#include "baccan/version.hpp"
#include "core/project_io.hpp"

#include <imgui.h>

#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <cctype>
#include <ctime>

namespace baccan::ui {

namespace {

constexpr SDL_DialogFileFilter kOpenFilters[] = {
    {"Baccan project (*.baccan, *.baccan.json)", "baccan;json"},
};
constexpr SDL_DialogFileFilter kSaveFilters[] = {
    {"Baccan project (*.baccan)", "baccan"},
};


std::string format_time(std::int64_t unix_seconds) {
    const std::time_t t = static_cast<std::time_t>(unix_seconds);
    std::tm tm{};
    localtime_r(&t, &tm);
    std::array<char, 64> buf{};
    std::strftime(buf.data(), buf.size(), "%Y-%m-%d %H:%M", &tm);
    return buf.data();
}

} // namespace

ProjectWorkflow::ProjectWorkflow(Deps deps)
    : d_(deps)
    , pid_(static_cast<long>(::getpid())) {
    saved_revision_ = d_.bus.revision();
    autosaved_revision_ = saved_revision_;
    if (core::prune_missing_recent_projects(d_.settings.recent_projects)) {
        d_.settings_dirty = true;
    }
}

bool ProjectWorkflow::is_modified() const noexcept {
    return d_.bus.revision() != saved_revision_;
}

std::string ProjectWorkflow::window_title(const char* app_name) const {
    std::string title = core::project_display_name(path_);
    if (is_modified()) {
        title += " *";
    }
    title += " - ";
    title += app_name;
    return title;
}

void ProjectWorkflow::mark_saved() {
    saved_revision_ = d_.bus.revision();
    autosaved_revision_ = saved_revision_;
    core::remove_autosave(d_.config_dir, pid_);
}

void ProjectWorkflow::note_recent(const std::filesystem::path& file) {
    core::push_recent_project(d_.settings.recent_projects, file,
                              core::AppSettings::kMaxRecentProjects);
    d_.settings.last_project_dir = file.parent_path().string();
    d_.settings_dirty = true;
}

bool ProjectWorkflow::save_to(const std::filesystem::path& file, std::string* error_out) {
    core::ProjectModel snapshot = d_.bus.model();
    d_.engine.graph().capture_plugin_states(snapshot);
    std::string err;
    if (!core::save_project_file(snapshot, file, &err)) {
        d_.status = "Save error: " + err;
        if (error_out != nullptr) {
            *error_out = err;
        }
        return false;
    }
    path_ = file;
    d_.bus.break_coalescing(); // a later change is its own undo step: undo comes back to what was saved
    mark_saved();
    note_recent(file);
    d_.status = "Saved: " + file.filename().string();
    return true;
}

bool ProjectWorkflow::load_from(const std::filesystem::path& file) {
    std::string err;
    auto loaded = core::load_project_file(file, &err);
    if (!loaded.has_value()) {
        d_.status = "Load error: " + err;
        // A file that cannot be opened must not linger in the recent list.
        std::erase(d_.settings.recent_projects, file.string());
        d_.settings_dirty = true;
        return false;
    }
    d_.bus.reset_model(std::move(*loaded));
    path_ = file;
    mark_saved();
    note_recent(file);
    d_.status = "Loaded: " + file.filename().string();
    return true;
}

bool ProjectWorkflow::load_demo(const core::DemoSong& song) {
    if (song.file == nullptr || song.file[0] == '\0') {
        return false; // built-in loop
    }
    const char* base = SDL_GetBasePath();
    const auto file = core::find_demo_file(
        song, core::demo_search_dirs(base != nullptr ? std::filesystem::path(base) : std::filesystem::path()));
    if (!file.has_value()) {
        d_.status = std::string("Demo song not found: ") + song.title;
        return false;
    }
    std::string err;
    auto loaded = core::load_project_file(*file, &err);
    if (!loaded.has_value()) {
        d_.status = "Load error: " + err;
        return false;
    }
    // Untitled on purpose: Save asks for a new name instead of overwriting the installed demo.
    d_.bus.reset_model(std::move(*loaded));
    path_.clear();
    mark_saved();
    d_.status = std::string("Loaded demo song: ") + song.title;
    return true;
}

bool ProjectWorkflow::open_welcome_demo_if_due() {
    if (!core::welcome_due(d_.settings.welcome_shown_for, kVersionMajor, kVersionMinor)) {
        return false;
    }
    if (!load_demo(core::welcome_demo())) {
        return false;
    }
    d_.settings.welcome_shown_for = core::welcome_stamp(kVersionMajor, kVersionMinor);
    d_.settings_dirty = true;
    return true;
}

void ProjectWorkflow::adopt_loaded_project(const std::filesystem::path& file) {
    path_ = file;
    mark_saved();
    note_recent(file);
}

// ---- Actions ----------------------------------------------------------------------------------

void ProjectWorkflow::ask_or_perform(Pending action) {
    if (!is_modified()) {
        perform(action);
        return;
    }
    pending_ = std::move(action);
    open_unsaved_popup_ = true;
}

bool ProjectWorkflow::open_for_mcp(const std::filesystem::path& file, std::string& error) {
    pending_ = {};
    if (!load_from(file)) {
        error = d_.status;
        return false;
    }
    return true;
}

bool ProjectWorkflow::new_for_mcp(const std::string& demo, std::string& error) {
    pending_ = {};
    if (demo.empty()) {
        perform({Kind::New, {}, {}});
        return true;
    }
    for (const core::DemoSong& song : core::demo_catalog()) {
        if (demo == song.id) {
            if (song.file == nullptr || song.file[0] == '\0') {
                perform({Kind::NewDemo, {}, demo}); // the built-in loop
                return true;
            }
            if (load_demo(song)) {
                return true;
            }
            error = d_.status;
            return false;
        }
    }
    error = "unknown demo: " + demo;
    return false;
}

void ProjectWorkflow::perform(const Pending& action) {
    switch (action.kind) {
    case Kind::New:
        d_.bus.reset_model(core::make_empty_project());
        path_.clear();
        mark_saved();
        d_.status = "New project";
        break;
    case Kind::NewDemo: {
        const core::DemoSong* song = nullptr;
        for (const core::DemoSong& d : core::demo_catalog()) {
            if (action.demo_id == d.id) {
                song = &d;
            }
        }
        if (song == nullptr || !load_demo(*song)) {
            d_.bus.reset_model(core::make_first_playable_demo_project());
            path_.clear();
            mark_saved();
            d_.status = "Loaded First Playable Demo Song";
        }
        break;
    }
    case Kind::Open:
        (void)load_from(action.file);
        break;
    case Kind::Quit:
        quit_confirmed_ = true;
        break;
    case Kind::None:
        break;
    }
}

void ProjectWorkflow::request_new() { ask_or_perform({Kind::New, {}, {}}); }
void ProjectWorkflow::request_new_demo() { ask_or_perform({Kind::NewDemo, {}, "first_playable"}); }
void ProjectWorkflow::request_demo(const core::DemoSong& song) {
    ask_or_perform({Kind::NewDemo, {}, song.id});
}
void ProjectWorkflow::request_open(const std::filesystem::path& file) {
    ask_or_perform({Kind::Open, file, {}});
}
void ProjectWorkflow::request_quit() { ask_or_perform({Kind::Quit, {}, {}}); }

void ProjectWorkflow::request_open_dialog() {
    // Ask about unsaved changes first only once a file was actually chosen (see poll()).
    show_open_dialog();
}

void ProjectWorkflow::save() {
    // A project opened from an old `.baccan.json` is saved as `.baccan` through the Save As dialog
    // (never silently next to / over a possibly newer file); the old file stays untouched.
    if (path_.empty() || core::is_legacy_project_file(path_)) {
        save_as();
    } else {
        (void)save_to(path_);
    }
}

void ProjectWorkflow::save_as() {
    show_save_dialog(false);
}

bool ProjectWorkflow::save_for_mcp(const std::filesystem::path& requested, std::filesystem::path& saved,
                                   std::string& error) {
    if (requested.empty()) {
        if (path_.empty()) {
            error = "the project has never been saved: pass `path`";
            return false;
        }
        if (core::is_legacy_project_file(path_)) {
            error = "the project was opened from a legacy .baccan.json file: pass `path` to save it as .baccan";
            return false;
        }
        saved = path_;
    } else {
        saved = std::filesystem::absolute(core::with_project_extension(requested));
    }
    return save_to(saved, &error);
}

void ProjectWorkflow::request_export() {
    open_export_popup_ = true;
}

void ProjectWorkflow::request_export_stems() {
    open_stems_popup_ = true;
}

void ProjectWorkflow::request_import_midi() {
    const std::string start = dialog_start_dir(false);
    SDL_ShowOpenFileDialog(&ProjectWorkflow::on_midi_import_chosen, this, d_.window, &midi_filter_, 1,
                           start.empty() ? nullptr : start.c_str(), false);
}

void ProjectWorkflow::request_export_midi() {
    std::string start = dialog_start_dir(true);
    const std::string suggested =
        (start.empty() ? std::string{} : start + "/") + core::project_display_name(path_) + ".mid";
    SDL_ShowSaveFileDialog(&ProjectWorkflow::on_midi_export_chosen, this, d_.window, &midi_filter_, 1,
                           suggested.c_str());
}

void SDLCALL ProjectWorkflow::on_midi_import_chosen(void* userdata, const char* const* files, int) {
    auto* self = static_cast<ProjectWorkflow*>(userdata);
    if (files != nullptr && files[0] != nullptr) {
        const std::scoped_lock lock(self->dialog_mutex_);
        self->dialog_midi_import_ = std::filesystem::path(files[0]);
    }
}

void SDLCALL ProjectWorkflow::on_midi_export_chosen(void* userdata, const char* const* files, int) {
    auto* self = static_cast<ProjectWorkflow*>(userdata);
    if (files != nullptr && files[0] != nullptr) {
        const std::scoped_lock lock(self->dialog_mutex_);
        self->dialog_midi_export_ = std::filesystem::path(files[0]);
    }
}

void ProjectWorkflow::do_import_midi(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::string error;
    const auto parsed = core::parse_midi_file(bytes, &error);
    if (!parsed.has_value()) {
        d_.status = "MIDI import failed: " + error;
        return;
    }
    const auto tracks = d_.bus.import_midi(core::midi_file_to_import(*parsed), true);
    d_.status = tracks.empty() ? "The MIDI file has no notes"
                               : "Imported " + std::to_string(tracks.size()) + " MIDI track(s) from " + file.filename().string();
}

void ProjectWorkflow::do_export_midi(const std::filesystem::path& file) {
    std::filesystem::path target = file;
    if (target.extension() != ".mid" && target.extension() != ".midi") {
        target += ".mid";
    }
    const auto bytes = core::write_midi_file(core::project_to_midi_file(d_.bus.model()));
    std::ofstream out(target, std::ios::binary);
    if (out && out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
        d_.status = "Exported MIDI: " + target.filename().string();
    } else {
        d_.status = "MIDI export failed";
    }
}

void SDLCALL ProjectWorkflow::on_stems_chosen(void* userdata, const char* const* files, int) {
    auto* self = static_cast<ProjectWorkflow*>(userdata);
    if (files != nullptr && files[0] != nullptr) {
        const std::scoped_lock lock(self->dialog_mutex_);
        self->dialog_stems_ = std::filesystem::path(files[0]);
    }
}

void ProjectWorkflow::do_export_stems(const std::filesystem::path& directory) {
    d_.settings.last_export_dir = directory.string();
    d_.settings_dirty = true;
    const auto files = audio::export_stems(d_.bus.model(), directory, stem_options_);
    if (files.empty()) {
        d_.status = "Stem export failed (" +
                    std::string(core::audio_export_info(stem_options_.format).label) + ")";
    } else {
        d_.status = "Exported " + std::to_string(files.size()) + " stems to " + directory.string();
    }
}

// ---- Dialogs ----------------------------------------------------------------------------------

std::string ProjectWorkflow::dialog_start_dir(bool for_export) const {
    const std::string& dir = for_export ? d_.settings.last_export_dir : d_.settings.last_project_dir;
    if (!dir.empty()) {
        return dir;
    }
    if (!path_.empty()) {
        return path_.parent_path().string();
    }
    return {};
}

void ProjectWorkflow::show_open_dialog() {
    const std::string start = dialog_start_dir(false);
    SDL_ShowOpenFileDialog(&ProjectWorkflow::on_open_chosen, this, d_.window, kOpenFilters, 1,
                           start.empty() ? nullptr : start.c_str(), false);
}

void ProjectWorkflow::show_save_dialog(bool for_export) {
    std::string start = dialog_start_dir(for_export);
    const std::string base = core::project_display_name(path_);
    std::string suggested =
        (start.empty() ? std::string{} : start + "/") + base + (for_export ? ".wav" : core::kProjectExtension);
    if (for_export) {
        const auto& info = core::audio_export_info(export_options_.format);
        // SDL keeps the pattern string pointer: it must outlive the (asynchronous) dialog.
        export_filter_pattern_ = info.extension + 1; // without the dot
        export_filter_name_ = std::string(info.label) + " (*" + info.extension + ")";
        export_filter_ = SDL_DialogFileFilter{export_filter_name_.c_str(), export_filter_pattern_.c_str()};
        suggested = suggested.substr(0, suggested.size() - 4) + info.extension;
        SDL_ShowSaveFileDialog(&ProjectWorkflow::on_export_chosen, this, d_.window, &export_filter_, 1,
                               suggested.c_str());
    } else {
        SDL_ShowSaveFileDialog(&ProjectWorkflow::on_save_chosen, this, d_.window, kSaveFilters, 1,
                               suggested.c_str());
    }
}

void SDLCALL ProjectWorkflow::on_open_chosen(void* userdata, const char* const* files, int) {
    auto* self = static_cast<ProjectWorkflow*>(userdata);
    if (files != nullptr && files[0] != nullptr) {
        const std::scoped_lock lock(self->dialog_mutex_);
        self->dialog_open_ = std::filesystem::path(files[0]);
    }
}

void SDLCALL ProjectWorkflow::on_save_chosen(void* userdata, const char* const* files, int) {
    auto* self = static_cast<ProjectWorkflow*>(userdata);
    const std::scoped_lock lock(self->dialog_mutex_);
    if (files != nullptr && files[0] != nullptr) {
        self->dialog_save_ = std::filesystem::path(files[0]);
    } else {
        self->dialog_save_cancelled_ = true;
    }
}

void SDLCALL ProjectWorkflow::on_export_chosen(void* userdata, const char* const* files, int) {
    auto* self = static_cast<ProjectWorkflow*>(userdata);
    if (files != nullptr && files[0] != nullptr) {
        const std::scoped_lock lock(self->dialog_mutex_);
        self->dialog_export_ = std::filesystem::path(files[0]);
    }
}

void ProjectWorkflow::do_export(const std::filesystem::path& file) {
    std::filesystem::path target = file;
    const char* wanted = core::audio_export_info(export_options_.format).extension;
    std::string ext = target.extension().string();
    std::ranges::transform(ext, ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext != wanted) {
        target += wanted;
    }
    d_.settings.last_export_dir = target.parent_path().string();
    d_.settings_dirty = true;
    if (audio::AudioEngine::render_to_wav(d_.bus.model(), target, export_options_)) {
        d_.status = "Exported: " + target.filename().string();
    } else {
        d_.status = "Export failed (" + std::string(core::audio_export_info(export_options_.format).label) + ")";
    }
}

// ---- Per frame --------------------------------------------------------------------------------

void ProjectWorkflow::poll(bool busy) {
    std::optional<std::filesystem::path> open_file;
    std::optional<std::filesystem::path> save_file;
    std::optional<std::filesystem::path> export_file;
    std::optional<std::filesystem::path> stems_dir;
    std::optional<std::filesystem::path> midi_in;
    std::optional<std::filesystem::path> midi_out;
    bool save_cancelled = false;
    {
        const std::scoped_lock lock(dialog_mutex_);
        stems_dir.swap(dialog_stems_);
        midi_in.swap(dialog_midi_import_);
        midi_out.swap(dialog_midi_export_);
        open_file.swap(dialog_open_);
        save_file.swap(dialog_save_);
        export_file.swap(dialog_export_);
        save_cancelled = dialog_save_cancelled_;
        dialog_save_cancelled_ = false;
    }
    if (open_file.has_value()) {
        request_open(*open_file);
    }
    if (save_file.has_value()) {
        const bool ok = save_to(core::with_project_extension(*save_file));
        if (ok && save_then_perform_) {
            perform(pending_);
        }
        save_then_perform_ = false;
        pending_ = {};
    } else if (save_cancelled) {
        // Save As cancelled while answering the unsaved prompt: stay in the application.
        save_then_perform_ = false;
        pending_ = {};
    }
    if (export_file.has_value()) {
        do_export(*export_file);
    }
    if (stems_dir.has_value()) {
        do_export_stems(*stems_dir);
    }
    if (midi_in.has_value()) {
        do_import_midi(*midi_in);
    }
    if (midi_out.has_value()) {
        do_export_midi(*midi_out);
    }

    // Autosave: only while modified, not while playing/recording (plugin state capture can
    // round-trip to Wine hosts), and at most once per interval.
    if (d_.settings.autosave_enabled && !busy && is_modified() &&
        d_.bus.revision() != autosaved_revision_) {
        const auto interval = std::chrono::seconds(d_.settings.autosave_interval_s);
        if (std::chrono::steady_clock::now() - last_autosave_ >= interval) {
            (void)autosave_now();
        }
    }
}

bool ProjectWorkflow::autosave_now() {
    last_autosave_ = std::chrono::steady_clock::now();
    core::ProjectModel snapshot = d_.bus.model();
    d_.engine.graph().capture_plugin_states(snapshot);
    std::string err;
    if (!core::write_autosave(d_.config_dir, pid_, snapshot, path_, &err)) {
        std::fprintf(stderr, "baccan: autosave failed: %s\n", err.c_str());
        return false;
    }
    autosaved_revision_ = d_.bus.revision();
    return true;
}

void ProjectWorkflow::shutdown() {
    core::remove_autosave(d_.config_dir, pid_);
}

void ProjectWorkflow::check_recovery() {
    recoverable_ = core::find_recoverable_autosaves(d_.config_dir, core::process_is_alive);
    open_recovery_popup_ = !recoverable_.empty();
}

bool ProjectWorkflow::recover_autosave(const core::AutosaveInfo& info, std::string& error) {
    auto loaded = core::load_project_file(info.project_file, &error);
    if (!loaded.has_value()) {
        return false;
    }
    d_.bus.reset_model(std::move(*loaded));
    path_ = info.original_path;
    saved_revision_ = d_.bus.revision() - 1; // recovered work counts as modified
    autosaved_revision_ = saved_revision_;
    d_.status = "Recovered autosave from " + format_time(info.saved_at_unix);
    return true;
}

void ProjectWorkflow::refresh_recovery() {
    recoverable_ = core::find_recoverable_autosaves(d_.config_dir, core::process_is_alive);
}

// ---- UI ---------------------------------------------------------------------------------------

void ProjectWorkflow::draw_file_menu(const std::function<void()>& on_import_flp) {
    if (!ImGui::BeginMenu("File")) {
        return;
    }
    if (ImGui::MenuItem("New", "Ctrl+N")) {
        request_new();
    }
    if (ImGui::BeginMenu("Demo Songs")) {
        for (const core::DemoSong& demo : core::demo_catalog()) {
            if (ImGui::MenuItem(demo.title)) {
                request_demo(demo);
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", demo.description);
            }
        }
        ImGui::EndMenu();
    }
    if (ImGui::MenuItem("Open...", "Ctrl+O")) {
        request_open_dialog();
    }
    if (ImGui::BeginMenu("Open Recent", !d_.settings.recent_projects.empty())) {
        std::string chosen;
        for (const std::string& recent : d_.settings.recent_projects) {
            const std::string label = core::project_display_name(recent) + "  \xE2\x80\x94  " + recent;
            if (ImGui::MenuItem(label.c_str())) {
                chosen = recent;
            }
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Clear Recent")) {
            d_.settings.recent_projects.clear();
            d_.settings_dirty = true;
        }
        ImGui::EndMenu();
        if (!chosen.empty()) {
            request_open(chosen);
        }
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Save", "Ctrl+S")) {
        save();
    }
    if (ImGui::MenuItem("Save As...", "Ctrl+Shift+S")) {
        save_as();
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Import FL Studio Project (.flp)...")) {
        on_import_flp();
    }
    if (ImGui::MenuItem("Export Audio...", "Ctrl+E")) {
        request_export();
    }
    if (ImGui::MenuItem("Export Stems...")) {
        request_export_stems();
    }
    if (ImGui::MenuItem("Import MIDI File...")) {
        request_import_midi();
    }
    if (ImGui::MenuItem("Export MIDI File...")) {
        request_export_midi();
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Quit", "Ctrl+Q")) {
        request_quit();
    }
    ImGui::EndMenu();
}

void ProjectWorkflow::draw_modals() {
    draw_unsaved_modal();
    draw_export_modal();
    draw_stems_modal();
    draw_recovery_modal();
}

void ProjectWorkflow::draw_unsaved_modal() {
    if (open_unsaved_popup_) {
        ImGui::OpenPopup("Unsaved changes");
        open_unsaved_popup_ = false;
    }
    const ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5F, 0.5F));
    if (!ImGui::BeginPopupModal("Unsaved changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        return;
    }
    ImGui::Text("\"%s\" has unsaved changes.", core::project_display_name(path_).c_str());
    ImGui::TextDisabled("Save them before continuing?");
    ImGui::Spacing();
    const float fs = ImGui::GetFontSize();
    if (ImGui::Button("Save", ImVec2(fs * 7.0F, 0.0F))) {
        ImGui::CloseCurrentPopup();
        if (path_.empty() || core::is_legacy_project_file(path_)) {
            save_then_perform_ = true; // continues in poll() once the Save As dialog answers
            save_as();
        } else if (save_to(path_)) {
            perform(pending_);
            pending_ = {};
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Don't save", ImVec2(fs * 7.0F, 0.0F))) {
        ImGui::CloseCurrentPopup();
        perform(pending_);
        pending_ = {};
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(fs * 7.0F, 0.0F))) {
        ImGui::CloseCurrentPopup();
        pending_ = {};
    }
    ImGui::EndPopup();
}

void ProjectWorkflow::draw_export_modal() {
    if (open_export_popup_) {
        ImGui::OpenPopup("Export audio");
        open_export_popup_ = false;
    }
    const ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5F, 0.5F));
    if (!ImGui::BeginPopupModal("Export audio", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        return;
    }
    using Range = audio::AudioEngine::ExportOptions::Range;
    const auto& tr = d_.bus.model().transport;
    const bool loop_ok = tr.loop_enabled && tr.loop_end_beats > tr.loop_start_beats;
    if (!loop_ok && export_options_.range == Range::LoopRegion) {
        export_options_.range = Range::WholeProject;
    }

    int range = export_options_.range == Range::WholeProject ? 0 : 1;
    ImGui::TextUnformatted("Range");
    ImGui::RadioButton("Whole project (plus reverb tail)", &range, 0);
    ImGui::BeginDisabled(!loop_ok);
    ImGui::RadioButton("Loop region", &range, 1);
    ImGui::EndDisabled();
    if (!loop_ok) {
        ImGui::SameLine();
        ImGui::TextDisabled("(enable the loop in the Timeline)");
    }
    export_options_.range = range == 0 ? Range::WholeProject : Range::LoopRegion;

    static constexpr std::array<std::uint32_t, 4> kRates{44100, 48000, 88200, 96000};
    int rate_idx = 1;
    for (std::size_t i = 0; i < kRates.size(); ++i) {
        if (kRates[i] == export_options_.sample_rate) {
            rate_idx = static_cast<int>(i);
        }
    }
    static constexpr std::array<const char*, 4> kRateNames{"44100 Hz", "48000 Hz", "88200 Hz", "96000 Hz"};
    ImGui::Combo("Sample rate", &rate_idx, kRateNames.data(), static_cast<int>(kRateNames.size()));
    export_options_.sample_rate = kRates[static_cast<std::size_t>(rate_idx)];

    const auto& formats = core::audio_export_formats();
    const auto current_info = core::audio_export_info(export_options_.format);
    if (ImGui::BeginCombo("Format", current_info.label)) {
        for (const auto& info : formats) {
            const bool available = core::audio_export_available(info.format);
            ImGui::BeginDisabled(!available);
            const std::string label = std::string(info.label) + (available ? "" : "  (encoder not available)");
            if (ImGui::Selectable(label.c_str(), info.format == export_options_.format)) {
                export_options_.format = info.format;
            }
            ImGui::EndDisabled();
        }
        ImGui::EndCombo();
    }
    const std::uint32_t effective_rate =
        core::audio_export_sample_rate(export_options_.format, export_options_.sample_rate);
    if (effective_rate != export_options_.sample_rate) {
        ImGui::TextDisabled("%s is written at %u Hz (the song is resampled)",
                            core::audio_export_info(export_options_.format).label, effective_rate);
    }
    if (core::audio_export_info(export_options_.format).lossy) {
        int kbps = export_options_.lossy_kbps > 0 ? export_options_.lossy_kbps : 192;
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0F);
        if (ImGui::SliderInt("Bit rate (kbps)", &kbps, 64, 320)) {
            export_options_.lossy_kbps = kbps;
        }
    }

    ImGui::Spacing();
    const float fs = ImGui::GetFontSize();
    if (ImGui::Button("Export...", ImVec2(fs * 8.0F, 0.0F))) {
        ImGui::CloseCurrentPopup();
        show_save_dialog(true);
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(fs * 8.0F, 0.0F))) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void ProjectWorkflow::draw_stems_modal() {
    if (open_stems_popup_) {
        ImGui::OpenPopup("Export stems");
        open_stems_popup_ = false;
    }
    const ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5F, 0.5F));
    if (!ImGui::BeginPopupModal("Export stems", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        return;
    }
    ImGui::TextWrapped("One file per track, taken after its fader and pan (before the master "
                       "effects), all the same length and lined up with the timeline. Mute and "
                       "solo are ignored.");
    ImGui::Checkbox("Group tracks (each contains the tracks routed into it)", &stem_options_.include_groups);
    ImGui::Checkbox("Aux returns (the effect part of the sends)", &stem_options_.include_aux);
    ImGui::Checkbox("Master mix (after the master effects)", &stem_options_.include_master);

    static constexpr std::array<std::uint32_t, 4> kRates{44100, 48000, 88200, 96000};
    int rate_idx = 1;
    for (std::size_t i = 0; i < kRates.size(); ++i) {
        if (kRates[i] == stem_options_.sample_rate) {
            rate_idx = static_cast<int>(i);
        }
    }
    static constexpr std::array<const char*, 4> kRateNames{"44100 Hz", "48000 Hz", "88200 Hz", "96000 Hz"};
    ImGui::Combo("Sample rate", &rate_idx, kRateNames.data(), static_cast<int>(kRateNames.size()));
    stem_options_.sample_rate = kRates[static_cast<std::size_t>(rate_idx)];

    const auto current_info = core::audio_export_info(stem_options_.format);
    if (ImGui::BeginCombo("Format", current_info.label)) {
        for (const auto& info : core::audio_export_formats()) {
            const bool available = core::audio_export_available(info.format);
            ImGui::BeginDisabled(!available);
            const std::string label = std::string(info.label) + (available ? "" : "  (encoder not available)");
            if (ImGui::Selectable(label.c_str(), info.format == stem_options_.format)) {
                stem_options_.format = info.format;
            }
            ImGui::EndDisabled();
        }
        ImGui::EndCombo();
    }
    ImGui::Spacing();
    const float fs = ImGui::GetFontSize();
    if (ImGui::Button("Choose folder...", ImVec2(fs * 10.0F, 0.0F))) {
        ImGui::CloseCurrentPopup();
        const std::string start = dialog_start_dir(true);
        SDL_ShowOpenFolderDialog(&ProjectWorkflow::on_stems_chosen, this, d_.window,
                                 start.empty() ? nullptr : start.c_str(), false);
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(fs * 8.0F, 0.0F))) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void ProjectWorkflow::draw_recovery_modal() {
    if (open_recovery_popup_) {
        ImGui::OpenPopup("Recover unsaved work");
        open_recovery_popup_ = false;
    }
    const ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5F, 0.5F));
    if (!ImGui::BeginPopupModal("Recover unsaved work", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        return;
    }
    if (recoverable_.empty()) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    const core::AutosaveInfo& newest = recoverable_.front();
    ImGui::TextUnformatted("Baccan Studio did not shut down cleanly.");
    ImGui::Text("An autosave of \"%s\" from %s was found.",
                core::project_display_name(newest.original_path).c_str(),
                format_time(newest.saved_at_unix).c_str());
    if (recoverable_.size() > 1) {
        ImGui::TextDisabled("(%zu older autosaves exist)", recoverable_.size() - 1);
    }
    ImGui::Spacing();
    const float fs = ImGui::GetFontSize();
    if (ImGui::Button("Recover", ImVec2(fs * 8.0F, 0.0F))) {
        std::string err;
        if (recover_autosave(newest, err)) {
            for (const auto& info : recoverable_) {
                core::remove_autosave(d_.config_dir, info.pid);
            }
            recoverable_.clear();
        } else {
            d_.status = "Recovery failed: " + err;
        }
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Discard", ImVec2(fs * 8.0F, 0.0F))) {
        for (const auto& info : recoverable_) {
            core::remove_autosave(d_.config_dir, info.pid);
        }
        recoverable_.clear();
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Ask later", ImVec2(fs * 8.0F, 0.0F))) {
        recoverable_.clear(); // keep the files; the next start asks again
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

} // namespace baccan::ui
