#pragma once

#include "audio/audio_engine.hpp"
#include "core/command_bus.hpp"
#include "ui/panel.hpp"

namespace baccan::ui {

/// Transport Bar wired to the live AudioEngine & CommandBus (SPEC UI-3, TP-1, CB-1).
class TransportBar final : public Panel {
public:
    TransportBar(audio::AudioEngine& engine, core::CommandBus& command_bus) noexcept;
    ~TransportBar() override = default;

    [[nodiscard]] const char* id() const override { return "transport"; }
    [[nodiscard]] const char* title() const override { return "Transport"; }
    [[nodiscard]] ImVec2 default_detached_size() const override { return {900.0F, 90.0F}; }
    [[nodiscard]] ImGuiWindowFlags window_flags() const override {
        return ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    }
    void draw_toolbar() override;
    void draw() override;

private:
    audio::AudioEngine& engine_;
    core::CommandBus& bus_;
};

} // namespace baccan::ui
