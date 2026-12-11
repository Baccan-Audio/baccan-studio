#include "ui/project_workflow.hpp"

#include "baccan/version.hpp"
#include "core/job_registry.hpp"
#include "core/project_io.hpp"
#include "core/video_encoder.hpp"
#include "ui/activity_indicator.hpp"

#include <imgui.h>

#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <cctype>
#include <ctime>
#include <memory>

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

ProjectWorkflow::~ProjectWorkflow() {
    io_.stop(); // runs what is queued: a save in progress is never cut short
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
    remove_own_autosave();
}

void ProjectWorkflow::remove_own_autosave() {
    if (!background()) {
        core::remove_autosave(d_.config_dir, pid_);
        return;
    }
    io_.post([dir = d_.config_dir, pid = pid_]() { core::remove_autosave(dir, pid); });
}

void ProjectWorkflow::post_done(std::function<void()> work) {
    const std::scoped_lock lock(done_mutex_);
    done_.push_back(std::move(work));
}

void ProjectWorkflow::run_done() {
    std::vector<std::function<void()>> ready;
    {
        const std::scoped_lock lock(done_mutex_);
        ready.swap(done_);
    }
    for (auto& work : ready) {
        work();
    }
}

// ---- Saving -------------------------------------------------------------------------------------

ProjectWorkflow::SaveTicket ProjectWorkflow::capture_save(const std::filesystem::path& file) {
    SaveTicket t;
    t.file = file;
    t.snapshot = d_.bus.model();
    // Plugin states can only be read here (CLAP / VST3 main thread); a Wine plugin answers slowly.
    d_.engine.graph().capture_plugin_states(t.snapshot);
    t.revision = d_.bus.revision();
    t.generation = generation_;
    d_.bus.break_coalescing(); // a later change is its own undo step: undo comes back to what was saved
    return t;
}

bool ProjectWorkflow::write_save(const SaveTicket& ticket, std::string& error) const {
    if (!core::save_project_file(ticket.snapshot, ticket.file, &error)) {
        return false;
    }
    core::remove_autosave(d_.config_dir, pid_); // older than the file just written
    return true;
}

void ProjectWorkflow::apply_save(const SaveTicket& ticket, bool ok, const std::string& error) {
    if (!ok) {
        d_.status = "Save error: " + error;
        return;
    }
    d_.status = "Saved: " + ticket.file.filename().string();
    note_recent(ticket.file);
    if (ticket.generation != generation_) {
        return; // the project was replaced meanwhile: the file is written, the new project is not it
    }
    path_ = ticket.file;
    // Changes made while the file was being written are not in it: they stay unsaved.
    saved_revision_ = ticket.revision;
    autosaved_revision_ = std::max(autosaved_revision_, ticket.revision);
}

bool ProjectWorkflow::save_to(const std::filesystem::path& file, std::string* error_out) {
    const SaveTicket ticket = capture_save(file);
    io_.wait_idle(); // after any write already queued
    std::string err;
    const bool ok = write_save(ticket, err);
    apply_save(ticket, ok, err);
    if (!ok && error_out != nullptr) {
        *error_out = err;
    }
    return ok;
}

void ProjectWorkflow::save_async(const std::filesystem::path& file, Done done) {
    if (!background()) {
        std::string err;
        const bool ok = save_to(file, &err);
        if (done) {
            done(ok, err);
        }
        return;
    }
    auto job = std::make_shared<core::JobRegistry::Job>(
        core::JobRegistry::global().start("project_save", "Saving project", file.filename().string()));
    d_.status = "Saving " + file.filename().string() + "...";
    auto write = [this, job, done = std::move(done)](std::shared_ptr<SaveTicket> ticket) {
        io_.post([this, ticket, job, done]() {
            std::string err;
            const bool ok = write_save(*ticket, err);
            if (ok) {
                job->finish("Saved");
            } else {
                job->fail(err);
            }
            post_done([this, ticket, ok, err, done]() {
                apply_save(*ticket, ok, err);
                if (done) {
                    done(ok, err);
                }
            });
            wake_ui();
        });
    };
    if (audio::renders_off_main_thread(d_.bus.model()) || d_.after_frame == nullptr) {
        write(std::make_shared<SaveTicket>(capture_save(file))); // Baccan's own devices: their state is at hand
        return;
    }
    // Third-party plugins give their state on this thread only, and a bridged one can take seconds:
    // say so first, read it once the window has shown that, then write in the background.
    job->set_label("Saving project: reading the plugins' state");
    job->set_on_ui_thread(true);
    ++captures_pending_;
    d_.after_frame->post([this, file, job, write = std::move(write)]() {
        --captures_pending_;
        auto ticket = std::make_shared<SaveTicket>(capture_save(file));
        job->set_label("Saving project");
        job->set_on_ui_thread(false);
        write(std::move(ticket));
    });
}

// ---- Opening ------------------------------------------------------------------------------------

std::optional<std::filesystem::path> ProjectWorkflow::demo_file(const core::DemoSong& song) {
    const char* base = SDL_GetBasePath();
    return core::find_demo_file(
        song, core::demo_search_dirs(base != nullptr ? std::filesystem::path(base) : std::filesystem::path()));
}

void ProjectWorkflow::replace_project(core::ProjectModel project) {
    ++generation_;
    d_.bus.reset_model(std::move(project));
}

bool ProjectWorkflow::apply_load(const LoadRequest& request, std::optional<core::ProjectModel> loaded,
                                 const std::string& error) {
    if (!loaded.has_value()) {
        switch (request.kind) {
        case LoadKind::Open:
            d_.status = "Load error: " + error;
            // A file that cannot be opened must not linger in the recent list.
            std::erase(d_.settings.recent_projects, request.file.string());
            d_.settings_dirty = true;
            break;
        case LoadKind::Demo:
            d_.status = "Load error: " + error;
            break;
        case LoadKind::Recover:
            d_.status = "Recovery failed: " + error;
            break;
        }
        return false;
    }
    replace_project(std::move(*loaded)); // creates its plugins (CLAP / VST3 need this thread)
    switch (request.kind) {
    case LoadKind::Open:
        path_ = request.file;
        mark_saved();
        note_recent(request.file);
        d_.status = "Loaded: " + request.file.filename().string();
        break;
    case LoadKind::Demo:
        // Untitled on purpose: Save asks for a new name instead of overwriting the installed demo.
        path_.clear();
        mark_saved();
        d_.status = "Loaded demo song: " + request.title;
        break;
    case LoadKind::Recover:
        path_ = request.autosave.original_path;
        saved_revision_ = d_.bus.revision() - 1; // recovered work counts as modified
        autosaved_revision_ = saved_revision_;
        d_.status = "Recovered autosave from " + format_time(request.autosave.saved_at_unix);
        break;
    }
    return true;
}

void ProjectWorkflow::load_async(LoadRequest request, Done done) {
    const auto load = [](const LoadRequest& item, std::string& error) {
        return item.kind == LoadKind::Recover ? core::load_trusted_recovery_snapshot(item.file, &error)
                                              : core::load_project_file(item.file, &error);
    };
    if (!background()) {
        io_.wait_idle();
        std::string err;
        auto loaded = load(request, err);
        const bool ok = apply_load(request, std::move(loaded), err);
        if (done) {
            done(ok, ok ? std::string{} : d_.status);
        }
        return;
    }
    const std::string name = request.kind == LoadKind::Demo ? request.title
                                                            : core::project_display_name(request.kind == LoadKind::Recover
                                                                                             ? std::filesystem::path(request.autosave.original_path)
                                                                                             : request.file);
    auto job = std::make_shared<core::JobRegistry::Job>(core::JobRegistry::global().start(
        "project_open", request.kind == LoadKind::Recover ? "Recovering project" : "Opening project", name));
    ++opening_;
    opening_name_ = name;
    io_.post([this, request = std::move(request), job, done = std::move(done), load]() mutable {
        std::string err;
        auto loaded = std::make_shared<std::optional<core::ProjectModel>>(load(request, err));
        if (loaded->has_value()) {
            // What is left must happen on the UI thread: creating the project's plugins.
            job->set_label(request.kind == LoadKind::Recover ? "Recovering project: creating its plugins"
                                                             : "Opening project: creating its plugins");
            job->set_on_ui_thread(true);
        } else {
            job->fail(err);
        }
        std::function<void()> apply = [this, request, loaded, err, job, done]() {
            --opening_;
            const bool ok = apply_load(request, std::move(*loaded), err);
            if (ok) {
                job->finish("Opened");
            }
            if (done) {
                done(ok, ok ? std::string{} : d_.status);
            }
        };
        post_done([this, apply = std::move(apply), ready = loaded->has_value()]() {
            if (ready && d_.after_frame != nullptr) {
                d_.after_frame->post(apply); // once the window has said what it is about to do
            } else {
                apply();
            }
        });
        wake_ui();
    });
}

void ProjectWorkflow::note_recent(const std::filesystem::path& file) {
    core::push_recent_project(d_.settings.recent_projects, file,
                              core::AppSettings::kMaxRecentProjects);
    d_.settings.last_project_dir = file.parent_path().string();
    d_.settings_dirty = true;
}

bool ProjectWorkflow::load_from(const std::filesystem::path& file) {
    io_.wait_idle(); // after any write already queued
    std::string err;
    auto loaded = core::load_project_file(file, &err);
    return apply_load({LoadKind::Open, file, {}, {}}, std::move(loaded), err);
}

bool ProjectWorkflow::load_demo(const core::DemoSong& song) {
    if (song.file == nullptr || song.file[0] == '\0') {
        return false; // built-in loop
    }
    const auto file = demo_file(song);
    if (!file.has_value()) {
        d_.status = std::string("Demo song not found: ") + song.title;
        return false;
    }
    io_.wait_idle();
    std::string err;
    auto loaded = core::load_project_file(*file, &err);
    return apply_load({LoadKind::Demo, *file, song.title, {}}, std::move(loaded), err);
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
    if (action.kind == Kind::Quit && io_busy()) {
        // A file is being written: wait for it, then ask again (it may have saved everything).
        quit_waiting_for_io_ = true;
        d_.status = "Waiting for the project to be written before quitting...";
        return;
    }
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

void ProjectWorkflow::save_for_mcp_async(const std::filesystem::path& requested, SaveDone done) {
    std::filesystem::path saved;
    if (requested.empty()) {
        if (path_.empty()) {
            done(false, {}, "the project has never been saved: pass `path`");
            return;
        }
        if (core::is_legacy_project_file(path_)) {
            done(false, {}, "the project was opened from a legacy .baccan.json file: pass `path` to save it as .baccan");
            return;
        }
        saved = path_;
    } else {
        saved = std::filesystem::absolute(core::with_project_extension(requested));
    }
    save_async(saved, [done = std::move(done), saved](bool ok, const std::string& error) { done(ok, saved, error); });
}

void ProjectWorkflow::open_for_mcp_async(const std::filesystem::path& file, Done done) {
    pending_ = {};
    load_async({LoadKind::Open, file, {}, {}}, std::move(done));
}

void ProjectWorkflow::new_for_mcp_async(const std::string& demo, Done done) {
    pending_ = {};
    if (demo.empty()) {
        perform({Kind::New, {}, {}});
        done(true, {});
        return;
    }
    for (const core::DemoSong& song : core::demo_catalog()) {
        if (demo != song.id) {
            continue;
        }
        if (song.file == nullptr || song.file[0] == '\0') {
            perform({Kind::NewDemo, {}, demo}); // the built-in loop
            done(true, {});
            return;
        }
        const auto file = demo_file(song);
        if (!file.has_value()) {
            done(false, std::string("Demo song not found: ") + song.title);
            return;
        }
        load_async({LoadKind::Demo, *file, song.title, {}}, std::move(done));
        return;
    }
    done(false, "unknown demo: " + demo);
}

void ProjectWorkflow::recover_autosave_async(const core::AutosaveInfo& info, Done done) {
    load_async({LoadKind::Recover, info.project_file, {}, info}, std::move(done));
}

void ProjectWorkflow::perform(const Pending& action, Done done) {
    const auto report = [&done](bool ok, const std::string& error) {
        if (done) {
            done(ok, error);
        }
    };
    switch (action.kind) {
    case Kind::New:
        replace_project(core::make_empty_project());
        path_.clear();
        mark_saved();
        d_.status = "New project";
        report(true, {});
        break;
    case Kind::NewDemo: {
        const core::DemoSong* song = nullptr;
        for (const core::DemoSong& d : core::demo_catalog()) {
            if (action.demo_id == d.id) {
                song = &d;
            }
        }
        const auto fallback = [this]() {
            replace_project(core::make_first_playable_demo_project());
            path_.clear();
            mark_saved();
            d_.status = "Loaded First Playable Demo Song";
        };
        if (song != nullptr && song->file != nullptr && song->file[0] != '\0' && background()) {
            if (const auto file = demo_file(*song); file.has_value()) {
                load_async({LoadKind::Demo, *file, song->title, {}}, [fallback, done](bool ok, const std::string&) {
                    if (!ok) {
                        fallback();
                    }
                    if (done) {
                        done(true, {});
                    }
                });
                break;
            }
        }
        if (song == nullptr || !load_demo(*song)) {
            fallback();
        }
        report(true, {});
        break;
    }
    case Kind::Open:
        if (background()) {
            load_async({LoadKind::Open, action.file, {}, {}}, done);
        } else {
            const bool ok = load_from(action.file);
            report(ok, ok ? std::string{} : d_.status);
        }
        break;
    case Kind::Quit:
        quit_confirmed_ = true;
        report(true, {});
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
        save_async(path_);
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

void ProjectWorkflow::request_export_video() {
    open_video_popup_ = true;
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
    run_render("export_stems", "Exporting stems", directory.filename().string(),
               [directory, options = stem_options_](const core::ProjectModel& project) {
                   const auto files = audio::export_stems(project, directory, options);
                   if (files.empty()) {
                       return std::pair{false, "Stem export failed (" +
                                                   std::string(core::audio_export_info(options.format).label) + ")"};
                   }
                   return std::pair{true, "Exported " + std::to_string(files.size()) + " stems to " + directory.string()};
               });
}

namespace {
struct VideoSize {
    int width;
    int height;
    const char* label;
};
constexpr std::array<VideoSize, 5> kVideoSizes{{
    {1280, 720, "1280 x 720 (HD)"},
    {1920, 1080, "1920 x 1080 (Full HD)"},
    {3840, 2160, "3840 x 2160 (4K)"},
    {1080, 1080, "1080 x 1080 (square)"},
    {1080, 1920, "1080 x 1920 (vertical)"},
}};
constexpr std::array<int, 3> kVideoFps{24, 30, 60};
} // namespace

void SDLCALL ProjectWorkflow::on_video_chosen(void* userdata, const char* const* files, int) {
    auto* self = static_cast<ProjectWorkflow*>(userdata);
    if (files != nullptr && files[0] != nullptr) {
        const std::scoped_lock lock(self->dialog_mutex_);
        self->dialog_video_ = std::filesystem::path(files[0]);
    }
}

void ProjectWorkflow::do_export_video(const std::filesystem::path& file) {
    std::filesystem::path target = file;
    std::string ext = target.extension().string();
    std::ranges::transform(ext, ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext != ".mp4") {
        target += ".mp4";
    }
    d_.settings.last_export_dir = target.parent_path().string();
    d_.settings_dirty = true;

    const core::ProjectModel& model = d_.bus.model();
    audio::VideoExportOptions options;
    const VideoSize& size = kVideoSizes[static_cast<std::size_t>(std::clamp(video_size_, 0, 4))];
    options.width = size.width;
    options.height = size.height;
    options.fps = kVideoFps[static_cast<std::size_t>(std::clamp(video_fps_, 0, 2))];
    const auto& tr = model.transport;
    if (video_loop_ && tr.loop_enabled && tr.loop_end_beats > tr.loop_start_beats) {
        options.start_beat = tr.loop_start_beats;
        options.end_beat = tr.loop_end_beats;
    } else {
        double last = 4.0;
        for (const core::TrackModel& t : model.tracks) {
            for (const core::ClipModel& c : t.clips) {
                last = std::max(last, c.start_beat + c.length_beats);
            }
        }
        options.start_beat = 0.0;
        options.end_beat = last + 2.0; // the reverb / release tail, as Export Audio
    }

    // Like run_render(), with progress and Cancel in the activity indicator: a video takes a while.
    auto project = std::make_shared<const core::ProjectModel>(model);
    const bool off_ui = audio::renders_off_main_thread(*project);
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    auto progress = std::make_shared<std::atomic<float>>(0.0F);
    auto work = [target, options, cancel, progress](const core::ProjectModel& p) {
        const audio::VideoExportResult r = audio::export_visualizer_video(p, target, options, [cancel, progress](float f) {
            progress->store(f, std::memory_order_relaxed);
            return !cancel->load(std::memory_order_relaxed);
        });
        if (r.ok) {
            return std::pair{true, "Exported video: " + target.filename().string() +
                                       (r.used_visualizer ? std::string{} : std::string(" (default look: add a Baccan Visualizer to choose one)"))};
        }
        return std::pair{false, "Video export failed: " + r.error};
    };
    if (d_.background == nullptr || (!off_ui && d_.after_frame == nullptr)) {
        d_.status = work(*project).second;
        return;
    }
    auto job = std::make_shared<core::JobRegistry::Job>(core::JobRegistry::global().start(
        "export_video", "Exporting video", target.filename().string(), [cancel]() { cancel->store(true); }));
    job->set_on_ui_thread(!off_ui);
    job->set_progress_source([progress]() { return progress->load(std::memory_order_relaxed); });
    auto task = [this, project, job, work = std::move(work), off_ui, cancel]() {
        const auto [ok, text] = work(*project);
        if (ok) {
            job->finish(text);
        } else if (cancel->load()) {
            job->cancelled("Video export cancelled");
        } else {
            job->fail(text);
        }
        const std::string shown = !ok && cancel->load() ? std::string("Video export cancelled") : text;
        if (off_ui) {
            post_done([this, shown]() { d_.status = shown; });
            wake_ui();
        } else {
            d_.status = shown;
        }
    };
    if (off_ui) {
        d_.background->run(std::move(task));
    } else {
        d_.after_frame->post(std::move(task));
    }
}

void ProjectWorkflow::draw_video_modal() {
    if (open_video_popup_) {
        ImGui::OpenPopup("Export video");
        open_video_popup_ = false;
    }
    const ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5F, 0.5F));
    if (!ImGui::BeginPopupModal("Export video", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        return;
    }
    const float fs = ImGui::GetFontSize();
    if (!core::video_export_available()) {
        ImGui::TextWrapped("This build cannot write videos: it needs FFmpeg with an H.264 or MPEG-4 encoder.");
        if (ImGui::Button("Close", ImVec2(fs * 8.0F, 0.0F))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
        return;
    }
    const audio::VisualizerSource source = audio::find_visualizer(d_.bus.model());
    ImGui::PushTextWrapPos(fs * 30.0F);
    if (source.found) {
        const core::TrackModel* t = source.track_id != 0 ? d_.bus.model().find_track(source.track_id) : nullptr;
        ImGui::TextWrapped("The picture of the Baccan Visualizer on %s, with the Master mix as the sound.",
                           t != nullptr ? ("track \"" + t->name + "\"").c_str() : "the Master");
    } else {
        ImGui::TextWrapped("There is no Baccan Visualizer in the project: the video uses its default look on "
                           "the Master. Insert one (Browser > Effects) to choose the style and colours.");
    }
    ImGui::PopTextWrapPos();
    ImGui::Spacing();

    const auto& tr = d_.bus.model().transport;
    const bool loop_ok = tr.loop_enabled && tr.loop_end_beats > tr.loop_start_beats;
    if (!loop_ok) {
        video_loop_ = false;
    }
    int range = video_loop_ ? 1 : 0;
    ImGui::TextUnformatted("Range");
    ImGui::RadioButton("Whole project (plus reverb tail)##video", &range, 0);
    ImGui::BeginDisabled(!loop_ok);
    ImGui::RadioButton("Loop region##video", &range, 1);
    ImGui::EndDisabled();
    video_loop_ = range == 1;

    std::array<const char*, kVideoSizes.size()> names{};
    for (std::size_t i = 0; i < kVideoSizes.size(); ++i) {
        names[i] = kVideoSizes[i].label;
    }
    ImGui::SetNextItemWidth(fs * 14.0F);
    ImGui::Combo("Size", &video_size_, names.data(), static_cast<int>(names.size()));
    static constexpr std::array<const char*, 3> kFpsNames{"24 fps", "30 fps", "60 fps"};
    ImGui::SetNextItemWidth(fs * 14.0F);
    ImGui::Combo("Frame rate", &video_fps_, kFpsNames.data(), static_cast<int>(kFpsNames.size()));
    ImGui::TextDisabled("MP4: %s video, AAC sound", core::video_encoder_name() == "mpeg4" ? "MPEG-4" : "H.264");

    ImGui::Spacing();
    if (ImGui::Button("Export...", ImVec2(fs * 8.0F, 0.0F))) {
        ImGui::CloseCurrentPopup();
        const std::string start = dialog_start_dir(true);
        const std::string suggested =
            (start.empty() ? std::string{} : start + "/") + core::project_display_name(path_) + ".mp4";
        SDL_ShowSaveFileDialog(&ProjectWorkflow::on_video_chosen, this, d_.window, &video_filter_, 1,
                               suggested.c_str());
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(fs * 8.0F, 0.0F))) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void ProjectWorkflow::run_render(const char* kind, std::string label, std::string detail,
                                 std::function<std::pair<bool, std::string>(const core::ProjectModel&)> work) {
    auto project = std::make_shared<const core::ProjectModel>(d_.bus.model());
    const bool off_ui = audio::renders_off_main_thread(*project);
    if (d_.background == nullptr || (!off_ui && d_.after_frame == nullptr)) {
        d_.status = work(*project).second;
        return;
    }
    auto job = std::make_shared<core::JobRegistry::Job>(
        core::JobRegistry::global().start(kind, std::move(label), std::move(detail)));
    job->set_on_ui_thread(!off_ui);
    auto task = [this, project, job, work = std::move(work), off_ui]() {
        const auto [ok, text] = work(*project);
        if (ok) {
            job->finish(text);
        } else {
            job->fail(text);
        }
        if (off_ui) {
            post_done([this, text]() { d_.status = text; });
            wake_ui();
        } else {
            d_.status = text;
        }
    };
    if (off_ui) {
        d_.background->run(std::move(task));
    } else {
        d_.after_frame->post(std::move(task)); // plugins: on this thread, once the window shows it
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
    run_render("export_audio", "Exporting audio", target.filename().string(),
               [target, options = export_options_](const core::ProjectModel& project) {
                   if (audio::AudioEngine::render_to_wav(project, target, options)) {
                       return std::pair{true, "Exported: " + target.filename().string()};
                   }
                   return std::pair{false, "Export failed (" + std::string(core::audio_export_info(options.format).label) + ")"};
               });
}

// ---- Per frame --------------------------------------------------------------------------------

void ProjectWorkflow::poll(bool busy) {
    run_done(); // results of background I/O and renders
    std::optional<std::filesystem::path> open_file;
    std::optional<std::filesystem::path> save_file;
    std::optional<std::filesystem::path> export_file;
    std::optional<std::filesystem::path> stems_dir;
    std::optional<std::filesystem::path> video_file;
    std::optional<std::filesystem::path> midi_in;
    std::optional<std::filesystem::path> midi_out;
    bool save_cancelled = false;
    {
        const std::scoped_lock lock(dialog_mutex_);
        stems_dir.swap(dialog_stems_);
        video_file.swap(dialog_video_);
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
        // "Save" in the unsaved-changes prompt continues with what was asked once the file is written.
        Pending next = save_then_perform_ ? pending_ : Pending{};
        save_then_perform_ = false;
        pending_ = {};
        save_async(core::with_project_extension(*save_file), [this, next](bool ok, const std::string&) {
            if (ok && next.kind != Kind::None) {
                perform(next);
            }
        });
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
    if (video_file.has_value()) {
        do_export_video(*video_file);
    }
    if (midi_in.has_value()) {
        do_import_midi(*midi_in);
    }
    if (midi_out.has_value()) {
        do_export_midi(*midi_out);
    }
    run_done(); // a result the worker posted meanwhile counts before asking again or autosaving
    if (quit_waiting_for_io_ && !io_busy()) {
        quit_waiting_for_io_ = false;
        request_quit(); // asks again now that the file is written
    }

    // Autosave: only while modified, not while playing/recording (plugin state capture can
    // round-trip to Wine hosts), not while another file is written, and at most once per interval.
    if (d_.settings.autosave_enabled && !busy && is_modified() && !io_busy() && opening_ == 0 &&
        d_.bus.revision() != autosaved_revision_) {
        const auto interval = std::chrono::seconds(d_.settings.autosave_interval_s);
        if (std::chrono::steady_clock::now() - last_autosave_ >= interval) {
            if (background()) {
                last_autosave_ = std::chrono::steady_clock::now();
                auto job = std::make_shared<core::JobRegistry::Job>(
                    core::JobRegistry::global().start("autosave", "Autosaving", core::project_display_name(path_)));
                const bool own = audio::renders_off_main_thread(d_.bus.model()) || d_.after_frame == nullptr;
                if (!own) { // third-party plugins: read their state once the window has said so
                    job->set_label("Autosaving: reading the plugins' state");
                    job->set_on_ui_thread(true);
                    ++captures_pending_;
                    d_.after_frame->post([this, job]() {
                        --captures_pending_;
                        job->set_label("Autosaving");
                        job->set_on_ui_thread(false);
                        write_autosave_async(job);
                    });
                } else {
                    write_autosave_async(job);
                }
            } else {
                (void)autosave_now();
            }
        }
    }
}

void ProjectWorkflow::write_autosave_async(std::shared_ptr<core::JobRegistry::Job> job) {
    auto snapshot = std::make_shared<core::ProjectModel>(d_.bus.model());
    d_.engine.graph().capture_plugin_states(*snapshot);
    const std::uint64_t revision = d_.bus.revision();
    const std::uint64_t generation = generation_;
    io_.post([this, snapshot, revision, generation, job, original = path_]() {
        std::string err;
        const bool ok = core::write_autosave(d_.config_dir, pid_, *snapshot, original, &err);
        if (ok) {
            job->finish();
        } else {
            std::fprintf(stderr, "baccan: autosave failed: %s\n", err.c_str());
            job->fail("Autosave failed: " + err);
        }
        post_done([this, ok, revision, generation]() {
            if (ok && generation == generation_) {
                autosaved_revision_ = revision;
            }
        });
    });
}

bool ProjectWorkflow::autosave_now() {
    last_autosave_ = std::chrono::steady_clock::now();
    core::ProjectModel snapshot = d_.bus.model();
    d_.engine.graph().capture_plugin_states(snapshot);
    io_.wait_idle(); // never next to another write
    std::string err;
    if (!core::write_autosave(d_.config_dir, pid_, snapshot, path_, &err)) {
        std::fprintf(stderr, "baccan: autosave failed: %s\n", err.c_str());
        return false;
    }
    autosaved_revision_ = d_.bus.revision();
    return true;
}

void ProjectWorkflow::shutdown() {
    io_.wait_idle(); // a save in progress is finished, never cut short
    run_done();
    io_.wait_idle(); // what the results queued (an autosave removal)
    io_.stop();
    core::remove_autosave(d_.config_dir, pid_);
}

void ProjectWorkflow::check_recovery() {
    recoverable_ = core::find_recoverable_autosaves(d_.config_dir, core::process_is_alive);
    open_recovery_popup_ = !recoverable_.empty();
}

bool ProjectWorkflow::recover_autosave(const core::AutosaveInfo& info, std::string& error) {
    io_.wait_idle();
    auto loaded = core::load_trusted_recovery_snapshot(info.project_file, &error);
    if (!loaded.has_value()) {
        return false;
    }
    return apply_load({LoadKind::Recover, info.project_file, {}, info}, std::move(loaded), error);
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
    if (ImGui::MenuItem("Export Video...")) {
        request_export_video();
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

void ProjectWorkflow::draw_opening_modal() {
    // While a project is read the window waits for it: edits now would go to the project about to
    // be replaced. The activity indicator says the same at the top of the window.
    constexpr const char* kTitle = "Opening project##opening";
    if (opening_ > 0 && !ImGui::IsPopupOpen(kTitle)) {
        ImGui::OpenPopup(kTitle);
    }
    const ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5F, 0.5F));
    if (!ImGui::BeginPopupModal(kTitle, nullptr,
                                ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove)) {
        return;
    }
    if (opening_ == 0) {
        ImGui::CloseCurrentPopup();
    }
    draw_spinner(ImGui::GetFontSize() * 0.6F);
    ImGui::SameLine();
    ImGui::Text("Opening \"%s\"...", opening_name_.c_str());
    ImGui::EndPopup();
}

void ProjectWorkflow::draw_modals() {
    draw_opening_modal();
    draw_unsaved_modal();
    draw_export_modal();
    draw_stems_modal();
    draw_video_modal();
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
        } else {
            Pending next = pending_; // continues once the file is written
            pending_ = {};
            save_async(path_, [this, next](bool ok, const std::string&) {
                if (ok) {
                    perform(next);
                }
            });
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
        // Read in the background; the autosaves are removed once the recovered work is in place.
        recover_autosave_async(newest, [this, found = recoverable_](bool ok, const std::string&) {
            if (!ok) {
                return; // the status line says why; the files stay
            }
            for (const auto& info : found) {
                core::remove_autosave(d_.config_dir, info.pid);
            }
            recoverable_.clear();
        });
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
