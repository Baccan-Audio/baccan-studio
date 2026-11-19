#include "ui/renderer.hpp"

#include <SDL3/SDL_opengl.h>
#include <imgui_impl_opengl3.h>
#include <imgui_impl_sdl3.h>

#include <algorithm>
#include <cstdio>

namespace baccan::ui {

RendererPreference parse_renderer_preference(std::string_view text) noexcept {
    if (text == "vulkan") {
        return RendererPreference::Vulkan;
    }
    if (text == "opengl" || text == "gl") {
        return RendererPreference::OpenGL;
    }
    return RendererPreference::Auto;
}

const char* to_string(RendererPreference pref) noexcept {
    switch (pref) {
    case RendererPreference::Vulkan:
        return "vulkan";
    case RendererPreference::OpenGL:
        return "opengl";
    case RendererPreference::Auto:
        break;
    }
    return "auto";
}

namespace {

constexpr const char* kGlslVersion = "#version 330 core";

class OpenGlRenderer final : public Renderer {
public:
    ~OpenGlRenderer() override {
        if (context_ != nullptr) {
            SDL_GL_DestroyContext(context_);
        }
    }

    [[nodiscard]] RendererBackend backend() const noexcept override {
        return RendererBackend::OpenGL;
    }
    [[nodiscard]] const std::string& description() const noexcept override { return desc_; }
    [[nodiscard]] SDL_WindowFlags window_flags() const noexcept override {
        return SDL_WINDOW_OPENGL;
    }

    void configure_before_window() override {
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, 0);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
        SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
        SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
        SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
    }

    bool init(SDL_Window* window, bool vsync, std::string* error) override {
        window_ = window;
        // D-002: request OpenGL 4.6 core, fall back to 3.3 core.
        for (const auto& [major, minor] : {std::pair{4, 6}, std::pair{3, 3}}) {
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, major);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, minor);
            context_ = SDL_GL_CreateContext(window);
            if (context_ != nullptr) {
                char buf[64];
                std::snprintf(buf, sizeof(buf), "OpenGL %d.%d", major, minor);
                desc_ = buf;
                break;
            }
        }
        if (context_ == nullptr) {
            if (error != nullptr) {
                *error = std::string("OpenGL context creation failed: ") + SDL_GetError();
            }
            return false;
        }
        SDL_GL_MakeCurrent(window, context_);
        if (const auto* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
            renderer != nullptr) {
            desc_ += std::string(" · ") + renderer;
        }
        set_vsync(vsync);
        return true;
    }

    bool init_imgui() override {
        return ImGui_ImplSDL3_InitForOpenGL(window_, context_) &&
               ImGui_ImplOpenGL3_Init(kGlslVersion);
    }

    void shutdown_imgui() override {
        ImGui_ImplOpenGL3_Shutdown();
        ImGui_ImplSDL3_Shutdown();
    }

    void new_frame() override { ImGui_ImplOpenGL3_NewFrame(); }

    void render_main(ImDrawData* draw_data, const ImVec4& clear) override {
        const ImGuiIO& io = ImGui::GetIO();
        glViewport(0, 0, static_cast<int>(io.DisplaySize.x * io.DisplayFramebufferScale.x),
                   static_cast<int>(io.DisplaySize.y * io.DisplayFramebufferScale.y));
        glClearColor(clear.x, clear.y, clear.z, clear.w);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(draw_data);
    }

    void render_platform_windows() override {
        SDL_Window* backup_window = SDL_GL_GetCurrentWindow();
        SDL_GLContext backup_context = SDL_GL_GetCurrentContext();
        ImGui::UpdatePlatformWindows();
        ImGui::RenderPlatformWindowsDefault();
        SDL_GL_MakeCurrent(backup_window, backup_context);
    }

    void present() override { SDL_GL_SwapWindow(window_); }

    void set_vsync(bool enabled) override { SDL_GL_SetSwapInterval(enabled ? 1 : 0); }

    bool capture_rgba(std::vector<unsigned char>& rgba, int& w, int& h) override {
        SDL_GetWindowSizeInPixels(window_, &w, &h);
        if (w <= 0 || h <= 0) {
            return false;
        }
        const std::size_t row = static_cast<std::size_t>(w) * 4U;
        std::vector<unsigned char> pixels(row * static_cast<std::size_t>(h));
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadBuffer(GL_BACK);
        glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        rgba.resize(pixels.size());
        for (int y = 0; y < h; ++y) { // GL is bottom-up
            std::copy_n(pixels.data() + static_cast<std::size_t>(h - 1 - y) * row, row,
                        rgba.data() + static_cast<std::size_t>(y) * row);
        }
        return true;
    }

private:
    SDL_Window* window_ = nullptr;
    SDL_GLContext context_ = nullptr;
    std::string desc_ = "OpenGL";
};

} // namespace

std::unique_ptr<Renderer> create_opengl_renderer() {
    return std::make_unique<OpenGlRenderer>();
}

} // namespace baccan::ui
