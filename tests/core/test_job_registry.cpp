// The activity registry, the background queues and the slow-frame logger (docs/ACTIVITY.md).
#include "core/background_tasks.hpp"
#include "core/frame_profiler.hpp"
#include "core/job_registry.hpp"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <chrono>
#include <thread>

using baccan::core::ActivitySummary;
using baccan::core::JobRegistry;

namespace {

const JobRegistry::Info* find(const std::vector<JobRegistry::Info>& jobs, std::uint64_t id) {
    for (const auto& j : jobs) {
        if (j.id == id) {
            return &j;
        }
    }
    return nullptr;
}

} // namespace

TEST_CASE("A job is listed while it runs and for a moment after it ends", "[core][activity]") {
    JobRegistry reg;
    int wakes = 0;
    reg.set_wake_callback([&wakes] { ++wakes; });
    auto job = reg.start("project_save", "Saving project", "Song.baccan");
    CHECK(wakes == 1); // a start wakes the window
    auto jobs = reg.snapshot();
    REQUIRE(jobs.size() == 1);
    CHECK(jobs[0].label == "Saving project");
    CHECK(jobs[0].detail == "Song.baccan");
    CHECK(jobs[0].state == JobRegistry::State::Running);
    CHECK(jobs[0].progress < 0.0F);
    CHECK(reg.running_count() == 1);

    const std::uint64_t v = reg.version();
    job.set_progress(0.5F);
    CHECK(reg.version() != v);
    CHECK(wakes == 1); // progress does not wake: the window redraws while jobs run
    CHECK(reg.snapshot()[0].progress == 0.5F);

    job.finish("Saved");
    CHECK(wakes == 2);
    CHECK_FALSE(job.active());
    jobs = reg.snapshot();
    REQUIRE(jobs.size() == 1); // still shown, with its outcome
    CHECK(jobs[0].state == JobRegistry::State::Done);
    CHECK(jobs[0].message == "Saved");
    CHECK(reg.running_count() == 0);
    CHECK(reg.needs_redraw());
    job.set_progress(0.9F); // an ended job no longer changes
    CHECK(reg.snapshot()[0].progress == 0.5F);
}

TEST_CASE("A job handle that goes away ends its job", "[core][activity]") {
    JobRegistry reg;
    std::uint64_t id = 0;
    {
        auto job = reg.start("x", "Working");
        id = job.id();
        auto moved = std::move(job);
        CHECK_FALSE(job.active());
        CHECK(moved.active());
    }
    const auto jobs = reg.snapshot();
    REQUIRE(find(jobs, id) != nullptr);
    CHECK(find(jobs, id)->state == JobRegistry::State::Done);
}

TEST_CASE("Cancelling a job: refusals say why", "[core][activity]") {
    JobRegistry reg;
    std::atomic<int> asked{0};
    auto stoppable = reg.start("plugin_scan", "Scanning plugins", {}, [&asked] { ++asked; });
    auto fixed = reg.start("project_save", "Saving project");
    std::string why;

    CHECK_FALSE(reg.cancel(9999, &why));
    CHECK(why.find("no job has id 9999") != std::string::npos);

    CHECK_FALSE(reg.cancel(fixed.id(), &why));
    CHECK(why.find("cannot be cancelled") != std::string::npos);

    CHECK(reg.snapshot()[0].cancellable);
    CHECK(reg.cancel(stoppable.id(), &why));
    CHECK(asked == 1);
    CHECK(stoppable.cancel_requested());
    CHECK(reg.cancel(stoppable.id(), &why)); // asking twice is harmless
    CHECK(asked == 1);
    stoppable.cancelled();

    CHECK_FALSE(reg.cancel(stoppable.id(), &why));
    CHECK(why.find("already ended (cancelled)") != std::string::npos);
}

TEST_CASE("Quiet jobs show only when they take a while", "[core][activity]") {
    JobRegistry reg;
    auto quick = reg.start("tune_render", "Rendering pitch edits");
    quick.set_quiet();
    CHECK(reg.snapshot().empty());          // young: hidden from the indicator
    CHECK(reg.snapshot(true).size() == 1);  // but MCP sees everything
    CHECK(reg.needs_redraw());              // it may appear any moment
    quick.finish();
    CHECK(reg.snapshot().empty()); // ended quickly: not worth showing

    auto failing = reg.start("tune_render", "Rendering pitch edits");
    failing.set_quiet();
    failing.fail("out of memory");
    CHECK(reg.snapshot().size() == 1); // failures always show

    auto slow = reg.start("tempo_stretch", "Stretching");
    slow.set_quiet();
    std::this_thread::sleep_for(std::chrono::milliseconds(550));
    CHECK(reg.snapshot().size() == 2);
}

TEST_CASE("Progress can be read when someone looks", "[core][activity]") {
    JobRegistry reg;
    std::atomic<int> done{0};
    auto job = reg.start("player_load", "Loading instrument");
    job.set_progress_source([&done] { return static_cast<float>(done.load()) / 4.0F; });
    done = 3;
    CHECK(reg.snapshot()[0].progress == 0.75F);
    job.finish();
    done = 4;
    CHECK(reg.snapshot()[0].progress != 1.0F); // the source is dropped when the job ends
}

TEST_CASE("The indicator's words: one job by name, several by number", "[core][activity]") {
    JobRegistry reg;
    CHECK(baccan::core::summarize_activity(reg.snapshot()).look == ActivitySummary::Look::Idle);

    auto a = reg.start("project_save", "Saving project", "Song.baccan");
    a.set_progress(0.4F);
    ActivitySummary s = baccan::core::summarize_activity(reg.snapshot());
    CHECK(s.look == ActivitySummary::Look::Running);
    CHECK(s.running == 1);
    CHECK(s.text == "Saving project: Song.baccan");
    CHECK(s.progress == 0.4F);
    CHECK_FALSE(s.window_waits);

    auto b = reg.start("plugin_load", "Loading Vital");
    b.set_on_ui_thread(true);
    std::vector<JobRegistry::Job> more;
    for (int i = 0; i < 8; ++i) {
        more.push_back(reg.start("x", "Job " + std::to_string(i)));
    }
    s = baccan::core::summarize_activity(reg.snapshot());
    CHECK(s.running == 10);
    CHECK(s.text == "10 background actions");
    CHECK(s.progress < 0.0F);
    CHECK(s.window_waits);

    for (auto& j : more) {
        j.finish();
    }
    a.finish();
    b.fail("the plugin crashed");
    s = baccan::core::summarize_activity(reg.snapshot());
    CHECK(s.look == ActivitySummary::Look::Failed);
    CHECK(s.text == "Loading Vital failed: the plugin crashed");
}

TEST_CASE("Background queues: in order, joined, and dropped work is released", "[core][activity]") {
    baccan::core::SerialWorker worker;
    std::vector<int> order;
    std::mutex m;
    for (int i = 0; i < 20; ++i) {
        worker.post([i, &order, &m] {
            std::this_thread::sleep_for(std::chrono::microseconds(200));
            const std::scoped_lock lock(m);
            order.push_back(i);
        });
    }
    worker.wait_idle();
    CHECK(worker.pending() == 0);
    REQUIRE(order.size() == 20);
    for (int i = 0; i < 20; ++i) {
        CHECK(order[static_cast<std::size_t>(i)] == i); // never two at once, never out of order
    }
    worker.stop();
    worker.post([&order, &m] { const std::scoped_lock lock(m); order.push_back(99); }); // restarts
    worker.wait_idle();
    CHECK(order.back() == 99);

    baccan::core::BackgroundTasks tasks;
    std::atomic<int> ran{0};
    for (int i = 0; i < 4; ++i) {
        tasks.run([&ran] {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            ++ran;
        });
    }
    tasks.join_all();
    CHECK(ran == 4);
    CHECK(tasks.running() == 0);
    tasks.run([&ran] { ++ran; });
    for (int i = 0; i < 200 && tasks.running() > 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    tasks.reap();
    CHECK(ran == 5);

    baccan::core::AfterFrameQueue frame;
    auto held = std::make_shared<int>(1);
    int after = 0;
    frame.post([&after] { ++after; });
    frame.post([held] {});
    CHECK_FALSE(frame.empty());
    CHECK(frame.run() == 2);
    CHECK(after == 1);
    frame.post([held] {});
    CHECK(held.use_count() == 2);
    frame.drop(); // quitting: never run, but released (an MCP reply then says why)
    CHECK(held.use_count() == 1);
    CHECK(frame.empty());
}

TEST_CASE("The slow-frame logger names the part that took the time", "[core][activity]") {
    JobRegistry::global().clear();
    baccan::core::FrameProfiler profiler(20.0);
    profiler.set_log_to_stderr(false);

    profiler.begin_frame();
    {
        const baccan::core::FrameProfiler::ScopedSection quick("quick part");
    }
    CHECK(profiler.end_frame().empty()); // fast: nothing kept

    profiler.begin_frame();
    {
        const baccan::core::FrameProfiler::ScopedSection outer("panels");
        const baccan::core::FrameProfiler::ScopedSection inner("Timeline");
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }
    const std::string report = profiler.end_frame();
    CHECK(report.find("panels > Timeline") != std::string::npos);
    const auto slow = JobRegistry::global().slow_frames();
    REQUIRE(slow.size() == 1);
    CHECK(slow[0].total_ms >= 30.0);
    CHECK(slow[0].parts == report);

    // Outside a frame (or on another thread) sections record nothing.
    const baccan::core::FrameProfiler::ScopedSection stray("nothing");
    CHECK(baccan::core::FrameProfiler::current() == nullptr);
    JobRegistry::global().clear();
}
