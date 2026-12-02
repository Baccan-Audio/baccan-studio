// Linked into every test binary: before the first test the user's folders (settings, data, cache)
// point into a temporary one, also when the binary is run by hand. Nothing a test writes may reach
// the real folders of the person who runs it.
#include <catch2/reporters/catch_reporter_event_listener.hpp>
#include <catch2/reporters/catch_reporter_registrars.hpp>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>

#include <unistd.h>

namespace {

class IsolatedUserDirs final : public Catch::EventListenerBase {
public:
    using Catch::EventListenerBase::EventListenerBase;

    void testRunStarting(const Catch::TestRunInfo& /*info*/) override {
        std::string folder = (std::filesystem::temp_directory_path() / "baccan-tests-XXXXXX").string();
        if (::mkdtemp(folder.data()) == nullptr) {
            std::fputs("tests: no temporary folder for the user directories; not running\n", stderr);
            std::exit(EXIT_FAILURE);
        }
        root_ = folder;
        ::setenv("XDG_CONFIG_HOME", (root_ / "config").c_str(), 1);
        ::setenv("XDG_DATA_HOME", (root_ / "data").c_str(), 1);
        ::setenv("XDG_CACHE_HOME", (root_ / "cache").c_str(), 1);
        // These win over the XDG folders, so one inherited from the shell would lead outside.
        ::unsetenv("BACCAN_DATA_DIR");
        ::unsetenv("BACCAN_CACHE_DIR");
    }

    void testRunEnded(const Catch::TestRunStats& /*stats*/) override {
        std::error_code ignored;
        std::filesystem::remove_all(root_, ignored);
    }

private:
    std::filesystem::path root_;
};

} // namespace

CATCH_REGISTER_LISTENER(IsolatedUserDirs)
