#pragma once

#include "audio/midi_learn.hpp"
#include "core/command_bus.hpp"

#include <imgui.h>

#include <cstdio>
#include <functional>

namespace baccan::ui {

/// Items for a control's right-click menu (via `ValueMenuHooks::menu_extra`): *MIDI learn* (or the
/// waiting state, click to cancel) and *Forget MIDI mapping (CC n)* when the control is bound.
inline std::function<void()> midi_learn_menu(audio::MidiLearn* learn, core::CommandBus& bus,
                                             audio::MidiLearn::Target target) {
    if (learn == nullptr) {
        return {};
    }
    return [learn, &bus, target]() {
        const bool waiting = learn->learning_target().has_value() && *learn->learning_target() == target;
        if (waiting) {
            if (ImGui::MenuItem("Waiting for a MIDI control... (click to cancel)")) {
                learn->cancel_learning();
            }
        } else if (ImGui::MenuItem("MIDI learn")) {
            learn->start_learning(target);
        }
        if (const core::MidiMappingModel* m = learn->mapping_for(target)) {
            char label[64];
            if (m->channel < 0) {
                std::snprintf(label, sizeof label, "Forget MIDI mapping (CC %u)", static_cast<unsigned>(m->cc));
            } else {
                std::snprintf(label, sizeof label, "Forget MIDI mapping (CC %u, ch %d)", static_cast<unsigned>(m->cc),
                              m->channel + 1);
            }
            if (ImGui::MenuItem(label)) {
                (void)bus.remove_midi_mapping(m->mapping_id);
            }
        }
    };
}

} // namespace baccan::ui
