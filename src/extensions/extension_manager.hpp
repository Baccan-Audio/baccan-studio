#pragma once

#include "ai/mcp_server.hpp"
#include "baccan_sdk/baccan_extension_api.h"

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace baccan::extensions {

struct ExtensionAction {
    std::string          id;
    std::string          label;
    BaccanActionCallback callback{nullptr};
    void*                user_data{nullptr};
};

struct ExtensionCustomPanel {
    std::string               id;
    std::string               title;
    BaccanPanelRenderCallback render_cb{nullptr};
    void*                     user_data{nullptr};
};

class ExtensionManager {
public:
    explicit ExtensionManager(ai::McpServer& mcp_server);
    ExtensionManager(const ExtensionManager&)            = delete;
    ExtensionManager& operator=(const ExtensionManager&) = delete;
    ExtensionManager(ExtensionManager&&)                 = delete;
    ExtensionManager& operator=(ExtensionManager&&)      = delete;
    ~ExtensionManager();

    bool load_extension_file(const std::filesystem::path& so_path);
    std::size_t load_extensions_from_directory(const std::filesystem::path& directory);
    void unload_all();

    [[nodiscard]] const std::vector<ExtensionAction>& actions() const noexcept {
        return actions_;
    }
    [[nodiscard]] const std::vector<ExtensionCustomPanel>& custom_panels() const noexcept {
        return custom_panels_;
    }
    [[nodiscard]] std::size_t loaded_extension_count() const noexcept {
        return loaded_modules_.size();
    }

    bool trigger_action(std::string_view action_id);
    void render_custom_panel(std::string_view panel_id, void* imgui_ctx);

private:
    struct LoadedModule {
        std::string               path;
        void*                     dl_handle{nullptr};
        BaccanExtensionShutdownFn shutdown_fn{nullptr};
    };

    static void host_register_action(
        const char*          action_id,
        const char*          label,
        BaccanActionCallback callback,
        void*                user_data);

    static void host_register_custom_panel(
        const char*               panel_id,
        const char*               title,
        BaccanPanelRenderCallback render_cb,
        void*                     user_data);

    static bool host_dispatch_json_command(
        const char* json_cmd,
        char*       response_buf,
        std::size_t buf_size);

    ai::McpServer&                    mcp_server_;
    BaccanHostApi                     host_api_{};
    std::vector<LoadedModule>         loaded_modules_;
    std::vector<ExtensionAction>      actions_;
    std::vector<ExtensionCustomPanel> custom_panels_;
};

} // namespace baccan::extensions
