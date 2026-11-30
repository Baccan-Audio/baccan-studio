// Saving and opening in the background (docs/ACTIVITY.md): the project workflow as the window uses
// it, with its queues, but no window. The UI loop is played by `settle()`.
#include "ui/project_workflow.hpp"

#include "audio/audio_engine.hpp"
#include "core/background_tasks.hpp"
#include "core/command_bus.hpp"
#include "core/job_registry.hpp"
#include "core/project_session.hpp"
#include "plugins/plugin_scanner.hpp"

#include <catch2/catch_test_macros.hpp>

#include <unistd.h>

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <thread>

namespace core = baccan::core;
using baccan::ui::ProjectWorkflow;

namespace {

struct Dir {
    std::filesystem::path path;
    Dir() {
        path = std::filesystem::temp_directory_path() / ("baccan-wf-async-" + std::to_string(::getpid()));
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
    }
    Dir(const Dir&) = delete;
    Dir& operator=(const Dir&) = delete;
    ~Dir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

struct Window {
    Dir dir;
    baccan::audio::AudioEngine engine;
    core::CommandBus bus{core::make_empty_project()};
    core::AppSettings settings;
    std::string status;
    bool settings_dirty = false;
    core::BackgroundTasks background;
    core::AfterFrameQueue after_frame;
    std::unique_ptr<ProjectWorkflow> workflow;

    Window() {
        core::JobRegistry::global().clear();
        settings.autosave_enabled = false;
        bus.set_change_listener([this](const core::ProjectModel& p) { engine.sync_from_project(p); });
        workflow = std::make_unique<ProjectWorkflow>(ProjectWorkflow::Deps{
            bus, engine, settings, dir.path / "config", status, settings_dirty, nullptr, &background, &after_frame});
    }
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;
    ~Window() {
        background.join_all();
        workflow->shutdown();
        core::JobRegistry::global().clear();
    }

    /// Frames of the UI loop until `done` holds (or two seconds pass).
    template <typename Pred> bool settle(Pred done) {
        for (int i = 0; i < 400; ++i) {
            workflow->poll(false);
            (void)after_frame.run();
            if (done()) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    }
};

const core::JobRegistry::Info* job_of(const char* kind) {
    static std::vector<core::JobRegistry::Info> jobs;
    jobs = core::JobRegistry::global().snapshot(true);
    const core::JobRegistry::Info* latest = nullptr; // the newest of that kind
    for (const auto& j : jobs) {
        if (j.kind == kind) {
            latest = &j;
        }
    }
    return latest;
}

} // namespace

TEST_CASE("Saving writes the file in the background and keeps later edits unsaved", "[ui][activity][workflow]") {
    Window w;
    (void)w.bus.create_track(core::TrackCategory::Audio, "Before the save");
    REQUIRE(w.workflow->is_modified());
    const auto file = w.dir.path / "song.baccan";

    std::optional<bool> saved;
    std::filesystem::path written;
    w.workflow->save_for_mcp_async(file, [&](bool ok, const std::filesystem::path& p, const std::string&) {
        saved = ok;
        written = p;
    });
    // The project was captured at once; an edit made while the file is written stays unsaved.
    (void)w.bus.create_track(core::TrackCategory::Audio, "During the save");
    CHECK_FALSE(saved.has_value()); // the result is applied by the UI loop, not by the worker
    REQUIRE(job_of("project_save") != nullptr);

    REQUIRE(w.settle([&] { return saved.has_value(); }));
    CHECK(*saved);
    CHECK(written == file);
    CHECK(std::filesystem::exists(file));
    CHECK(w.workflow->path() == file);
    CHECK(w.workflow->is_modified()); // "During the save" is not in the file
    CHECK(job_of("project_save")->state == core::JobRegistry::State::Done);
    CHECK(w.status.find("Saved") != std::string::npos);

    // Saving again catches up; a refusal answers at once with its reason.
    saved.reset();
    w.workflow->save_for_mcp_async({}, [&](bool ok, const std::filesystem::path&, const std::string&) { saved = ok; });
    REQUIRE(w.settle([&] { return saved.has_value(); }));
    CHECK_FALSE(w.workflow->is_modified());
}

TEST_CASE("Opening reads in the background and replaces the project in one step", "[ui][activity][workflow]") {
    Window w;
    (void)w.bus.create_track(core::TrackCategory::Audio, "Saved track");
    const auto file = w.dir.path / "open-me.baccan";
    std::optional<bool> saved;
    w.workflow->save_for_mcp_async(file, [&](bool ok, const std::filesystem::path&, const std::string&) { saved = ok; });
    REQUIRE(w.settle([&] { return saved.has_value(); }));
    REQUIRE(*saved);

    std::optional<bool> opened;
    w.workflow->new_for_mcp_async({}, [&](bool ok, const std::string&) { opened = ok; });
    REQUIRE(opened.has_value()); // a blank project needs no file: at once
    const std::size_t blank = w.bus.model().tracks.size();
    opened.reset();

    w.workflow->open_for_mcp_async(file, [&](bool ok, const std::string&) { opened = ok; });
    CHECK(w.workflow->is_opening()); // the window and MCP tool calls wait from now on
    CHECK(w.bus.model().tracks.size() == blank); // nothing half-replaced meanwhile
    REQUIRE(w.settle([&] { return opened.has_value(); }));
    CHECK(*opened);
    CHECK_FALSE(w.workflow->is_opening());
    CHECK(w.bus.model().tracks.size() > blank);
    CHECK(w.workflow->path() == file);
    CHECK_FALSE(w.workflow->is_modified());

    std::string why;
    opened.reset();
    w.workflow->open_for_mcp_async(w.dir.path / "missing.baccan", [&](bool ok, const std::string& error) {
        opened = ok;
        why = error;
    });
    REQUIRE(w.settle([&] { return opened.has_value(); }));
    CHECK_FALSE(*opened);
    CHECK(why.find("Load error") != std::string::npos);
    CHECK_FALSE(w.workflow->is_opening());
    CHECK(w.workflow->path() == file); // the open project stays
    CHECK(job_of("project_open")->state == core::JobRegistry::State::Failed);
}

TEST_CASE("With third-party plugins the save says so first; quitting waits for it", "[ui][activity][workflow]") {
    baccan::plugins::PluginDescriptor clap;
    clap.id = "org.baccan.test.activity-clap-save";
    clap.name = "Some CLAP";
    clap.format = baccan::plugins::PluginFormat::Clap;
    baccan::plugins::PluginScanner::global().add_descriptor(clap);
    Window w;
    const std::uint32_t track = w.bus.create_track(core::TrackCategory::Instrument, "Keys");
    REQUIRE(w.bus.execute("plugin", [&](core::ProjectModel& p) {
        p.find_track(track)->instrument = core::DeviceInstanceModel{};
        p.find_track(track)->instrument->plugin_id = clap.id;
        return true;
    }));
    REQUIRE_FALSE(baccan::audio::renders_off_main_thread(w.bus.model()));
    const auto file = w.dir.path / "plugins.baccan";
    std::optional<bool> saved;
    w.workflow->save_for_mcp_async(file, [&](bool ok, const std::filesystem::path&, const std::string&) { saved = ok; });

    // Nothing read yet: the job is listed first, as holding the window, and the state is read after a frame.
    const core::JobRegistry::Info* job = job_of("project_save");
    REQUIRE(job != nullptr);
    CHECK(job->on_ui_thread);
    CHECK(job->label.find("reading the plugins' state") != std::string::npos);
    CHECK(w.workflow->io_busy());
    CHECK_FALSE(w.after_frame.empty());

    // Quit now: it waits for the file instead of asking about changes that are about to be saved.
    w.workflow->request_quit();
    CHECK_FALSE(w.workflow->quit_confirmed());
    REQUIRE(w.settle([&] { return w.workflow->quit_confirmed(); }));
    CHECK(saved.has_value());
    CHECK(*saved);
    CHECK(std::filesystem::exists(file));
    CHECK_FALSE(w.workflow->is_modified());
}

TEST_CASE("Only projects of Baccan's own devices are rendered off the UI thread", "[ui][activity][workflow]") {
    core::ProjectModel project = core::make_empty_project();
    core::TrackModel keys;
    keys.track_id = 77;
    keys.kind = core::TrackCategory::Instrument;
    keys.instrument = core::DeviceInstanceModel{};
    keys.instrument->plugin_id = "baccan.synth";
    project.tracks.push_back(keys);
    CHECK(baccan::audio::renders_off_main_thread(project));

    project.tracks.back().instrument->plugin_id = "org.example.never-scanned";
    CHECK(baccan::audio::renders_off_main_thread(project)); // unknown ids are never created

    baccan::plugins::PluginDescriptor clap;
    clap.id = "org.baccan.test.activity-clap";
    clap.name = "Some CLAP";
    clap.format = baccan::plugins::PluginFormat::Clap;
    baccan::plugins::PluginScanner::global().add_descriptor(clap);
    project.master.inserts[0] = core::DeviceInstanceModel{};
    project.master.inserts[0]->plugin_id = clap.id;
    project.tracks.back().instrument->plugin_id = "baccan.synth";
    CHECK_FALSE(baccan::audio::renders_off_main_thread(project)); // CLAP: created on the main thread
}
