#include "baccan_sdk/baccan_extension_api.h"

#include <array>
#include <cstddef>

namespace {

const BaccanHostApi* g_host       = nullptr;
int                  g_render_cnt = 0;

void on_hello_action(void* /*user_data*/) {
    if (g_host == nullptr || g_host->dispatch_json_command == nullptr) {
        return;
    }
    constexpr const char* kCmd =
        R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"track_create","arguments":{"name":"Hello Ext Synth","kind":"instrument"}}})";
    std::array<char, 512> resp{};
    (void)g_host->dispatch_json_command(kCmd, resp.data(), resp.size());
}

void on_hello_render_panel(void* /*imgui_ctx*/, void* /*user_data*/) {
    ++g_render_cnt;
}

} // namespace

// NOLINTBEGIN(readability-identifier-naming)

extern "C" __attribute__((visibility("default"))) bool baccan_extension_init(
    const BaccanHostApi* host) {
    if (host == nullptr || host->api_version != BACCAN_EXT_API_VERSION) {
        return false;
    }
    g_host = host;

    if (g_host->register_custom_panel != nullptr) {
        g_host->register_custom_panel(
            "ext.hello_baccan",
            "Hello Baccan Extension",
            &on_hello_render_panel,
            nullptr);
    }

    if (g_host->register_action != nullptr) {
        g_host->register_action(
            "ext.hello_baccan.create_track",
            "Hello Extension: Add Synth Track",
            &on_hello_action,
            nullptr);
    }
    return true;
}

extern "C" __attribute__((visibility("default"))) void baccan_extension_shutdown() {
    g_host = nullptr;
}

// NOLINTEND(readability-identifier-naming)
