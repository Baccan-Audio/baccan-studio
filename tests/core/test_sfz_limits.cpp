// What an SFZ program may cost to read (AUDIT_2 H3, H4): regions share what they inherit, #define
// values and expanded lines are bounded, and a program with too many opcodes is refused.

#include "player_test_utils.hpp"

#include "core/sfz_import.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string>

#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace baccan;
using baccan::test::TempDir;

namespace {

long peak_kib() {
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
    return usage.ru_maxrss;
}

/// How many MiB the peak memory grows while importing `file`, measured in a child process so that
/// nothing earlier in the test run hides it (255 when more, or when the child fails).
int import_growth_mib(const std::filesystem::path& file, std::size_t expected_zones) {
    const pid_t child = fork();
    REQUIRE(child >= 0);
    if (child == 0) {
        const long before = peak_kib();
        const auto data = core::import_sfz(file);
        const long grown = (peak_kib() - before) / 1024;
        _exit(data && data->zones.size() == expected_zones ? static_cast<int>(std::min(grown, 254L)) : 255);
    }
    int status = 0;
    REQUIRE(waitpid(child, &status, 0) == child);
    REQUIRE(WIFEXITED(status));
    return WEXITSTATUS(status);
}

} // namespace

TEST_CASE("SFZ: regions share what they inherit instead of copying it", "[core][player][sfz]") {
    TempDir dir("sfz-shared");
    test::write_level(dir.path / "a.wav", 0.1F, 1000);
    // A 4 MB global value inherited by 150 regions: copied into each, that is 600 MB.
    std::string text = "<global> label_big=" + std::string(4U << 20U, 'x') + "\n";
    for (int i = 0; i < 150; ++i) {
        text += "<region> sample=a.wav\n";
    }
    const auto file = test::write_text(dir.path / "big.sfz", text);
    CHECK(import_growth_mib(file, 150) < 100);
}

TEST_CASE("SFZ: #define values and the lines they make are bounded", "[core][player][sfz]") {
    TempDir dir("sfz-defines");
    test::write_level(dir.path / "a.wav", 0.1F, 1000);
    // Each value is the previous one plus a letter: 41 values of 60 kB, past the 1 MB budget.
    std::string text = "#define $p0 " + std::string(60000, 'x') + "\n";
    for (int i = 1; i <= 40; ++i) {
        text += "#define $p" + std::to_string(i) + " $p" + std::to_string(i - 1) + "y\n";
    }
    text += "<region> sample=a.wav label_text=$p0$p0\n"; // 120 kB once expanded
    const auto file = test::write_text(dir.path / "defines.sfz", text);
    core::SfzReport report;
    const auto data = core::import_sfz(file, &report);
    REQUIRE(data);
    CHECK(data->zones.size() == 1U);
    CHECK(report.find("#define beyond the limit") != nullptr);
    CHECK(report.find("#define values making a line too long") != nullptr);
}

TEST_CASE("SFZ: a program with more than a million opcodes is refused", "[core][player][sfz]") {
    TempDir dir("sfz-opcodes");
    test::write_level(dir.path / "a.wav", 0.1F, 1000);
    std::string text;
    for (int region = 0; region < 1100; ++region) {
        text += "<region> sample=a.wav\n";
        for (int i = 0; i < 1000; ++i) {
            text += "u" + std::to_string(i) + "=1\n";
        }
    }
    const auto file = test::write_text(dir.path / "many.sfz", text);
    std::string error;
    CHECK_FALSE(core::import_sfz(file, nullptr, &error));
    CHECK(error == "many.sfz holds too many opcodes");
}
