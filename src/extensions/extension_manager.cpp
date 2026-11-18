#include "extensions/extension_manager.hpp"

#include <dlfcn.h>

#include <algorithm>
#include <cstring>
#include <system_error>

namespace baccan::extensions {

namespace {

ExtensionManager* g_active_manager = nullptr;

} // namespace

ExtensionManager::ExtensionManager(ai::McpServer& mcp_server)
    : mcp_server_(mcp_server) {
    host_api_.api_version           = BACCAN_EXT_API_VERSION;
    host_api_.register_action       = &ExtensionManager::host_register_action;
    host_api_.register_custom_panel = &ExtensionManager::host_register_custom_panel;
    host_api_.dispatch_json_command = &ExtensionManager::host_dispatch_json_command;
    g_active_manager                = this;
}

ExtensionManager::~ExtensionManager() {
    unload_all();
    if (g_active_manager == this) {
        g_active_manager = nullptr;
    }
}

bool ExtensionManager::load_extension_file(const std::filesystem::path& so_path) {
    std::error_code ec;
    if (!std::filesystem::exists(so_path, ec) ||
        !std::filesystem::is_regular_file(so_path, ec)) {
        return false;
    }

    const std::string path_str = so_path.string();
    for (const auto& mod : loaded_modules_) {
        if (mod.path == path_str) {
            return true;
        }
    }

    void* handle = ::dlopen(path_str.c_str(), RTLD_LOCAL | RTLD_NOW);
    if (handle == nullptr) {
        return false;
    }

    auto init_fn =
        reinterpret_cast<BaccanExtensionInitFn>(::dlsym(handle, "baccan_extension_init"));
    auto shutdown_fn =
        reinterpret_cast<BaccanExtensionShutdownFn>(::dlsym(handle, "baccan_extension_shutdown"));

    if (init_fn == nullptr) {
        ::dlclose(handle);
        return false;
    }

    g_active_manager = this;
    if (!init_fn(&host_api_)) {
        ::dlclose(handle);
        return false;
    }

    LoadedModule mod{};
    mod.path        = path_str;
    mod.dl_handle   = handle;
    mod.shutdown_fn = shutdown_fn;
    loaded_modules_.push_back(std::move(mod));
    return true;
}

std::size_t ExtensionManager::load_extensions_from_directory(
    const std::filesystem::path& directory) {
    std::error_code ec;
    if (!std::filesystem::exists(directory, ec) ||
        !std::filesystem::is_directory(directory, ec)) {
        return 0;
    }

    std::size_t count = 0;
    for (auto it = std::filesystem::directory_iterator(directory, ec);
         !ec && it != std::filesystem::directory_iterator();
         it.increment(ec)) {
        if (it->is_regular_file(ec) && it->path().extension() == ".so") {
            if (load_extension_file(it->path())) {
                ++count;
            }
        }
    }
    return count;
}

void ExtensionManager::unload_all() {
    g_active_manager = this;
    for (auto& mod : loaded_modules_) {
        if (mod.shutdown_fn != nullptr) {
            mod.shutdown_fn();
        }
        if (mod.dl_handle != nullptr) {
            ::dlclose(mod.dl_handle);
        }
    }
    loaded_modules_.clear();
    actions_.clear();
    custom_panels_.clear();
}

bool ExtensionManager::trigger_action(std::string_view action_id) {
    g_active_manager = this;
    for (const auto& act : actions_) {
        if (act.id == action_id && act.callback != nullptr) {
            act.callback(act.user_data);
            return true;
        }
    }
    return false;
}

void ExtensionManager::render_custom_panel(std::string_view panel_id, void* imgui_ctx) {
    g_active_manager = this;
    for (const auto& p : custom_panels_) {
        if (p.id == panel_id && p.render_cb != nullptr) {
            p.render_cb(imgui_ctx, p.user_data);
            return;
        }
    }
}

void ExtensionManager::host_register_action(
    const char*          action_id,
    const char*          label,
    BaccanActionCallback callback,
    void*                user_data) {
    if (g_active_manager == nullptr || action_id == nullptr || callback == nullptr) {
        return;
    }
    ExtensionAction act{};
    act.id        = action_id;
    act.label     = (label != nullptr && *label != '\0') ? label : action_id;
    act.callback  = callback;
    act.user_data = user_data;
    g_active_manager->actions_.push_back(std::move(act));
}

void ExtensionManager::host_register_custom_panel(
    const char*               panel_id,
    const char*               title,
    BaccanPanelRenderCallback render_cb,
    void*                     user_data) {
    if (g_active_manager == nullptr || panel_id == nullptr || render_cb == nullptr) {
        return;
    }
    ExtensionCustomPanel panel{};
    panel.id        = panel_id;
    panel.title     = (title != nullptr && *title != '\0') ? title : panel_id;
    panel.render_cb = render_cb;
    panel.user_data = user_data;
    g_active_manager->custom_panels_.push_back(std::move(panel));
}

bool ExtensionManager::host_dispatch_json_command(
    const char* json_cmd,
    char*       response_buf,
    std::size_t buf_size) {
    if (g_active_manager == nullptr || json_cmd == nullptr) {
        return false;
    }
    const std::string resp = g_active_manager->mcp_server_.handle_jsonrpc_message(json_cmd);
    if (response_buf != nullptr && buf_size > 0) {
        const std::size_t n = std::min(buf_size - 1, resp.size());
        std::memcpy(response_buf, resp.data(), n);
        response_buf[n] = '\0';
    }
    return !resp.empty();
}

} // namespace baccan::extensions
