#pragma once

#include <SDL3/SDL.h>
#include <imgui.h>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace baccan::ui {

/// GPU rendering backend behind AppShell (SPEC ST-6, D-002, M13).
enum class RendererBackend : std::uint8_t { OpenGL, Vulkan };

/// User preference: "auto" tries Vulkan and falls back to OpenGL.
enum class RendererPreference : std::uint8_t { Auto, Vulkan, OpenGL };

[[nodiscard]] RendererPreference parse_renderer_preference(std::string_view text) noexcept;
[[nodiscard]] const char* to_string(RendererPreference pref) noexcept;

/// A Vulkan physical device as shown in Settings → Interface.
struct GpuInfo {
    std::string name;
    std::string type; ///< "integrated", "discrete", "virtual", "cpu", "other"
};

/// Owns the graphics context of the main window and the Dear ImGui renderer backend,
/// including multi-viewport (detached panels) rendering.
///
/// Frame order used by AppShell:
///   new_frame() → ImGui_ImplSDL3_NewFrame() → ImGui::NewFrame() → … → ImGui::Render()
///   → render_main() → [capture_rgba()] → render_platform_windows() → present()
class Renderer {
public:
    Renderer() = default;
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;
    Renderer(Renderer&&) = delete;
    Renderer& operator=(Renderer&&) = delete;
    virtual ~Renderer() = default;

    [[nodiscard]] virtual RendererBackend backend() const noexcept = 0;
    /// e.g. "OpenGL 4.6" or "Vulkan 1.4 · AMD Radeon 890M (RADV STRIX1)"
    [[nodiscard]] virtual const std::string& description() const noexcept = 0;
    /// Flags required on the main SDL window (SDL_WINDOW_OPENGL / SDL_WINDOW_VULKAN).
    [[nodiscard]] virtual SDL_WindowFlags window_flags() const noexcept = 0;

    /// Called before SDL_CreateWindow (GL context attributes).
    virtual void configure_before_window() {}
    /// Creates the context / device / swapchain for `window`. Returns false (with `error`)
    /// so that AppShell can fall back to another backend.
    virtual bool init(SDL_Window* window, bool vsync, std::string* error) = 0;
    /// After ImGui::CreateContext(): platform + renderer backend initialization.
    virtual bool init_imgui() = 0;
    /// Before ImGui::DestroyContext().
    virtual void shutdown_imgui() = 0;

    virtual void new_frame() = 0;
    virtual void render_main(ImDrawData* draw_data, const ImVec4& clear_color) = 0;
    virtual void render_platform_windows() = 0;
    virtual void present() = 0;
    virtual void set_vsync(bool enabled) = 0;

    /// Reads back the main framebuffer rendered by the last render_main() (RGBA8, top-down).
    virtual bool capture_rgba(std::vector<unsigned char>& rgba, int& width, int& height) = 0;
};

[[nodiscard]] std::unique_ptr<Renderer> create_opengl_renderer();

/// Returns nullptr when Baccan was built without Vulkan support.
/// `preferred_gpu`: substring of the device name; empty = automatic (integrated GPU first,
/// it usually drives the display and saves power, then discrete).
[[nodiscard]] std::unique_ptr<Renderer> create_vulkan_renderer(std::string preferred_gpu);

/// Vulkan devices able to render (empty without Vulkan support / driver).
[[nodiscard]] std::vector<GpuInfo> list_vulkan_gpus();

} // namespace baccan::ui
