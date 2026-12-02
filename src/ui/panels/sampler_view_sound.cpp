// The sound sections of the sampler window: envelopes and filter drawn as graphs, LFOs and the
// modulation matrix, effects (the track's insert slots) and the credits of the samples.

#include "ui/param_widgets.hpp"
#include "ui/panels/sampler_view.hpp"

#include "audio/devices/device.hpp"
#include "baccan_sampler/parameters.hpp"
#include "core/device_gesture.hpp"
#include "core/param_text.hpp"
#include "core/sample_processing.hpp"
#include "core/sampler_zones.hpp"
#include "ui/theme.hpp"
#include "ui/widgets.hpp"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <string>
#include <utility>

namespace baccan::ui {
namespace {

namespace bs = baccan::sampler;

ImU32 kGraphBg() { return tokens().canvas; }
ImU32 kGraphGrid() { return ink(18); }
ImU32 kAmpLine() { return tokens().accent; }
ImU32 kAmpFill() { return with_alpha(tokens().accent, 45.0F / 255.0F); }
ImU32 kFilterLine() { return tokens().info; }
ImU32 kFilterFill() { return with_alpha(tokens().info, 40.0F / 255.0F); }
ImU32 kLfoLine() { return tokens().success; }
ImU32 kNode() { return tokens().text; }
ImU32 kLabel() { return tokens().text_dim; }

float ui_scale() {
    return ImGui::GetStyle().FontScaleDpi;
}

ImVec4 item_rect() {
    const ImVec2 a = ImGui::GetItemRectMin();
    const ImVec2 b = ImGui::GetItemRectMax();
    return {a.x, a.y, b.x, b.y};
}

/// Puts the next widget on the current line when `width` still fits there.
void flow(float width) {
    const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <= right) {
        ImGui::SameLine();
    }
}

struct Effect {
    const char* id;
    const char* name;
};
constexpr std::array<Effect, 7> kEffects{{{"baccan.eq3", "Equalizer"},
                                          {"baccan.compressor", "Compressor"},
                                          {"baccan.limiter", "Limiter"},
                                          {"baccan.reverb", "Reverb"},
                                          {"baccan.delay", "Delay"},
                                          {"baccan.chorus", "Chorus"},
                                          {"baccan.voice", "Voice"}}};

/// Magnitude of the sampler's filter at `ratio` times the cutoff.
double filter_magnitude(bs::FilterType type, double ratio, double resonance) {
    using C = std::complex<double>;
    const double k = 2.0 - 1.96 * std::clamp(resonance, 0.0, 1.0);
    const C s(0.0, ratio);
    const C low = 1.0 / (s * s + k * s + 1.0);
    switch (type) {
    case bs::FilterType::Off: return 1.0;
    case bs::FilterType::LowPass12: return std::abs(low);
    case bs::FilterType::LowPass24: return std::abs(low / (s * s + std::sqrt(2.0) * s + 1.0));
    case bs::FilterType::HighPass12: return std::abs(s * s * low);
    case bs::FilterType::BandPass: return std::abs(k * s * low);
    case bs::FilterType::Notch: return std::abs((s * s + 1.0) * low);
    }
    return 1.0;
}

} // namespace

audio::AudioDevice* SamplerView::slot_device(int slot) const {
    audio::ChannelStrip* strip = engine_.graph().find_strip(track_id_);
    if (strip == nullptr) {
        return nullptr;
    }
    return slot < 0 ? strip->instrument() : strip->insert(static_cast<std::size_t>(slot));
}

float SamplerView::param_value(const core::TrackModel& track, int slot, std::uint32_t id) const {
    const std::optional<core::DeviceInstanceModel>& model =
        slot < 0 ? track.instrument : track.inserts[static_cast<std::size_t>(slot)];
    if (model.has_value()) {
        for (const auto& [param, value] : model->params) {
            if (param == id) {
                return value;
            }
        }
    }
    if (const audio::AudioDevice* dev = slot_device(slot)) {
        for (std::uint32_t i = 0; i < dev->param_count(); ++i) {
            if (const audio::ParamInfo info = dev->param_info(i); info.id == id) {
                return info.default_normalized;
            }
        }
    }
    return 0.0F;
}

void SamplerView::set_params(int slot, std::vector<std::pair<std::uint32_t, float>> params, const char* label,
                             bool gesture) {
    if (core::set_device_params_gesture(bus_, track_id_, slot, params, label, gesture)) {
        for (const auto& [id, value] : params) {
            engine_.submit_command(audio::EngineCommand::make_device_param(
                track_id_, static_cast<std::int8_t>(slot), id, value));
        }
    }
}

void SamplerView::param_knob(const core::TrackModel& t, std::uint32_t id, const char* label, int slot) {
    audio::AudioDevice* dev = slot_device(slot);
    if (dev == nullptr) {
        return;
    }
    ImGui::PushID(slot + 2);
    widgets::param_knob(
        *dev, id, label, param_value(t, slot, id),
        [&](float value, const char* name, bool gesture) { set_params(slot, {{id, value}}, name, gesture); },
        [&] { bus_.break_coalescing(); });
    ImGui::PopID();
}

void SamplerView::param_choice(const core::TrackModel& t, std::uint32_t id, int count, float width) {
    audio::AudioDevice* dev = slot_device(-1);
    if (dev == nullptr || count < 2) {
        return;
    }
    const float value = param_value(t, -1, id);
    char shown[48]{};
    dev->format_param(id, value, shown, sizeof shown);
    ImGui::PushID(static_cast<int>(id));
    ImGui::SetNextItemWidth(width);
    if (ImGui::BeginCombo("##choice", shown, ImGuiComboFlags_HeightLarge)) {
        for (int i = 0; i < count; ++i) {
            const float v = bs::choice(i, count);
            char name[48]{};
            dev->format_param(id, v, name, sizeof name);
            if (ImGui::Selectable(name, std::string_view(name) == shown)) {
                set_params(-1, {{id, v}}, "Change Sampler Setting", false);
            }
        }
        ImGui::EndCombo();
    }
    ImGui::PopID();
}

void SamplerView::draw_preset_combo(const core::TrackModel& t) {
    audio::AudioDevice* dev = slot_device(-1);
    if (dev == nullptr) {
        return;
    }
    ImGui::SetNextItemWidth(150.0F * ui_scale());
    ImGui::BeginDisabled(t.frozen);
    if (ImGui::BeginCombo("##preset", "Sound preset", ImGuiComboFlags_HeightLarge)) {
        for (std::uint32_t i = 0; i < dev->preset_count(); ++i) {
            if (ImGui::Selectable(dev->preset_name(i)) && i < bs::kFactoryPresets.size()) {
                std::vector<std::pair<std::uint32_t, float>> params;
                for (std::uint32_t p = 0; p < bs::kSamplerParamCount; ++p) {
                    params.emplace_back(p, bs::kFactoryPresets[i].values[p]);
                }
                set_params(-1, std::move(params), "Load Preset", false);
            }
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("Envelopes, filter, modulation and voices. The samples stay as they are.");
}

// ---------------------------------------------------------------------------------------------
// Envelopes
// ---------------------------------------------------------------------------------------------

void SamplerView::draw_envelope(const core::TrackModel& t, std::size_t envelope, ImVec2 size) {
    const float scale = ui_scale();
    const std::array<std::uint32_t, 4> ids =
        envelope == 0 ? std::array<std::uint32_t, 4>{bs::kAmpAttack, bs::kAmpDecay, bs::kAmpSustain, bs::kAmpRelease}
                      : std::array<std::uint32_t, 4>{bs::kFilterAttack, bs::kFilterDecay, bs::kFilterSustain,
                                                     bs::kFilterRelease};
    const float a = param_value(t, -1, ids[0]);
    const float d = param_value(t, -1, ids[1]);
    const float s = param_value(t, -1, ids[2]);
    const float r = param_value(t, -1, ids[3]);

    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::PushID(static_cast<int>(envelope));
    ImGui::InvisibleButton("##envelope", size);
    ImGui::PopID();
    envelope_rects_[envelope] = item_rect();
    const float pad = 7.0F * scale;
    const float left = at.x + pad;
    const float width = size.x - 2.0F * pad;
    const float top = at.y + pad + ImGui::GetTextLineHeight();
    const float bottom = at.y + size.y - pad;
    const float segment = 0.28F * width; // the longest a time can be drawn
    const float plateau = 0.14F * width;
    const ImVec2 p0(left, bottom);
    const ImVec2 peak(left + a * segment, top);
    const ImVec2 held(peak.x + d * segment, bottom - s * (bottom - top));
    const ImVec2 off(held.x + plateau, held.y);
    const ImVec2 silent(off.x + r * segment, bottom);

    const ImVec2 mouse = ImGui::GetIO().MousePos;
    if (ImGui::IsItemActivated() && !t.frozen) {
        const std::array<ImVec2, 3> nodes{peak, held, silent};
        int nearest = 0;
        float best = 1.0e9F;
        for (int i = 0; i < 3; ++i) {
            const float dx = nodes[static_cast<std::size_t>(i)].x - mouse.x;
            const float dy = nodes[static_cast<std::size_t>(i)].y - mouse.y;
            if (dx * dx + dy * dy < best) {
                best = dx * dx + dy * dy;
                nearest = i;
            }
        }
        envelope_node_ = static_cast<int>(envelope) * 3 + nearest;
        bus_.break_coalescing();
    }
    const int node = envelope_node_ >= 0 && envelope_node_ / 3 == static_cast<int>(envelope) ? envelope_node_ % 3 : -1;
    if (ImGui::IsItemActive() && node >= 0 && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 1.0F)) {
        const auto unit = [](float v) { return std::clamp(v, 0.0F, 1.0F); };
        if (node == 0) {
            set_params(-1, {{ids[0], unit((mouse.x - left) / segment)}}, "Envelope Attack", true);
        } else if (node == 1) {
            set_params(-1,
                       {{ids[1], unit((mouse.x - peak.x) / segment)},
                        {ids[2], unit((bottom - mouse.y) / std::max(1.0F, bottom - top))}},
                       "Envelope Decay / Sustain", true);
        } else {
            set_params(-1, {{ids[3], unit((mouse.x - off.x) / segment)}}, "Envelope Release", true);
        }
    }
    if (ImGui::IsItemDeactivated()) {
        envelope_node_ = -1;
        bus_.break_coalescing();
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 corner(at.x + size.x, at.y + size.y);
    dl->AddRectFilled(at, corner, kGraphBg(), 4.0F);
    dl->PushClipRect(at, corner, true);
    for (int i = 1; i < 4; ++i) {
        const float y = top + (bottom - top) * static_cast<float>(i) / 4.0F;
        dl->AddLine(ImVec2(left, y), ImVec2(left + width, y), kGraphGrid());
    }
    const ImU32 line = envelope == 0 ? kAmpLine() : kFilterLine();
    const ImU32 fill = envelope == 0 ? kAmpFill() : kFilterFill();
    std::vector<ImVec2> curve{p0, peak};
    // Decay and release fall exponentially, to -60 dB at their time.
    constexpr int kSteps = 24;
    for (int i = 1; i <= kSteps; ++i) {
        const float u = static_cast<float>(i) / kSteps;
        const float level = s + (1.0F - s) * std::pow(0.001F, u);
        curve.emplace_back(peak.x + u * (held.x - peak.x), i == kSteps ? held.y : bottom - level * (bottom - top));
    }
    curve.push_back(off);
    for (int i = 1; i <= kSteps; ++i) {
        const float u = static_cast<float>(i) / kSteps;
        const float level = i == kSteps ? 0.0F : s * std::pow(0.001F, u);
        curve.emplace_back(off.x + u * (silent.x - off.x), bottom - level * (bottom - top));
    }
    for (std::size_t i = 1; i < curve.size(); ++i) {
        dl->AddQuadFilled(ImVec2(curve[i - 1].x, bottom), curve[i - 1], curve[i], ImVec2(curve[i].x, bottom), fill);
    }
    dl->AddPolyline(curve.data(), static_cast<int>(curve.size()), line, 2.0F * scale);
    dl->AddLine(ImVec2(off.x, top), ImVec2(off.x, bottom), kGraphGrid()); // where the key is let go
    const std::array<ImVec2, 3> nodes{peak, held, silent};
    for (int i = 0; i < 3; ++i) {
        dl->AddCircleFilled(nodes[static_cast<std::size_t>(i)], (node == i ? 6.0F : 4.5F) * scale, kNode());
        dl->AddCircle(nodes[static_cast<std::size_t>(i)], (node == i ? 6.0F : 4.5F) * scale, line, 0, 1.5F * scale);
    }
    char as[24]{};
    char ds[24]{};
    char rs[24]{};
    bs::format_value(ids[0], a, as, sizeof as);
    bs::format_value(ids[1], d, ds, sizeof ds);
    bs::format_value(ids[3], r, rs, sizeof rs);
    char text[160]{};
    std::snprintf(text, sizeof text, "%s   A %s  D %s  S %.0f%%  R %s", envelope == 0 ? "AMP" : "FILTER", as, ds,
                  static_cast<double>(s) * 100.0, rs);
    dl->AddText(ImVec2(left, at.y + 3.0F * scale), kLabel(), text);
    dl->PopClipRect();
}

void SamplerView::draw_envelopes_tab(const core::TrackModel& t) {
    const float scale = ui_scale();
    const ImVec2 room = ImGui::GetContentRegionAvail();
    const bool beside = room.x >= 640.0F * scale;
    const float width = beside ? std::floor(0.5F * (room.x - ImGui::GetStyle().ItemSpacing.x)) : room.x;
    const float height = std::clamp(room.y - (room.y > 220.0F * scale ? 100.0F * scale : 4.0F * scale),
                                    72.0F * scale, 200.0F * scale);
    draw_envelope(t, 0, ImVec2(std::max(60.0F, width), height));
    if (beside) {
        ImGui::SameLine();
    }
    draw_envelope(t, 1, ImVec2(std::max(60.0F, width), height));
    ImGui::BeginDisabled(t.frozen);
    ImGui::SeparatorText("Voice and level");
    param_knob(t, bs::kGain, "Gain");
    for (const auto& [id, label] : {std::pair<std::uint32_t, const char*>{bs::kPan, "Pan"},
                                    {bs::kVelocityAmount, "Velocity"},
                                    {bs::kTranspose, "Transpose"},
                                    {bs::kFineTune, "Fine"},
                                    {bs::kPolyphony, "Voices"},
                                    {bs::kGlide, "Glide"},
                                    {bs::kBendRange, "Bend"}}) {
        flow(76.0F * scale);
        param_knob(t, id, label);
    }
    flow(110.0F * scale);
    ImGui::BeginGroup();
    ImGui::TextDisabled("Mode");
    param_choice(t, bs::kVoiceMode, 3, 100.0F * scale);
    ImGui::EndGroup();
    ImGui::EndDisabled();
}

// ---------------------------------------------------------------------------------------------
// Filter
// ---------------------------------------------------------------------------------------------

void SamplerView::draw_filter_graph(const core::TrackModel& t, ImVec2 size) {
    const float scale = ui_scale();
    const float cutoff = param_value(t, -1, bs::kCutoff);
    const float resonance = param_value(t, -1, bs::kResonance);
    const bs::FilterType type = bs::filter_type(param_value(t, -1, bs::kFilterType));
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##filter_graph", size);
    filter_rect_ = item_rect();
    const ImVec2 corner(at.x + size.x, at.y + size.y);
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    if (ImGui::IsItemActivated() && !t.frozen) {
        filter_drag_ = true;
        // Dragging an open filter switches it on. The whole drag sets the type too, so that it stays
        // one undo step (a gesture merges calls that name the same parameters).
        filter_switch_on_ = type == bs::FilterType::Off;
        bus_.break_coalescing();
    }
    if (ImGui::IsItemActive() && filter_drag_) {
        const auto unit = [](float v) { return std::clamp(v, 0.0F, 1.0F); };
        std::vector<std::pair<std::uint32_t, float>> params{
            {bs::kCutoff, unit((mouse.x - at.x) / std::max(1.0F, size.x))},
            {bs::kResonance, unit(1.0F - (mouse.y - at.y) / std::max(1.0F, size.y))}};
        if (filter_switch_on_) {
            params.emplace_back(bs::kFilterType, bs::choice(static_cast<int>(bs::FilterType::LowPass12), 6));
        }
        if (ImGui::IsMouseDragging(ImGuiMouseButton_Left, 1.0F)) {
            set_params(-1, std::move(params), "Filter", true);
        }
    }
    if (ImGui::IsItemDeactivated()) {
        filter_drag_ = false;
        bus_.break_coalescing();
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(at, corner, kGraphBg(), 4.0F);
    dl->PushClipRect(at, corner, true);
    constexpr double kTop = 30.0;
    constexpr double kBottom = -42.0;
    const auto y_of = [&](double db) {
        return at.y + static_cast<float>((kTop - std::clamp(db, kBottom - 6.0, kTop)) / (kTop - kBottom)) * size.y;
    };
    for (const double hz : {100.0, 1000.0, 10000.0}) {
        const float x = at.x + static_cast<float>(std::log(hz / 20.0) / std::log(1000.0)) * size.x;
        dl->AddLine(ImVec2(x, at.y), ImVec2(x, corner.y), kGraphGrid());
        dl->AddText(ImVec2(x + 2.0F, corner.y - ImGui::GetTextLineHeight()), kLabel(),
                    hz < 1000.0 ? "100" : hz < 10000.0 ? "1k" : "10k");
    }
    dl->AddLine(ImVec2(at.x, y_of(0.0)), ImVec2(corner.x, y_of(0.0)), kGraphGrid());
    const double fc = bs::cutoff_hz(cutoff);
    std::vector<ImVec2> curve;
    for (float px = 0.0F; px <= size.x; px += 2.0F) {
        const double hz = 20.0 * std::pow(1000.0, static_cast<double>(px / size.x));
        const double magnitude = filter_magnitude(type, hz / fc, resonance);
        curve.emplace_back(at.x + px, y_of(20.0 * std::log10(magnitude + 1e-9)));
    }
    for (std::size_t i = 1; i < curve.size(); ++i) {
        dl->AddQuadFilled(ImVec2(curve[i - 1].x, corner.y), curve[i - 1], curve[i], ImVec2(curve[i].x, corner.y),
                          kFilterFill());
    }
    dl->AddPolyline(curve.data(), static_cast<int>(curve.size()), kFilterLine(), 2.0F * scale);
    const ImVec2 node(at.x + cutoff * size.x, at.y + (1.0F - resonance) * size.y);
    const ImVec2 shown(std::clamp(node.x, at.x + 6.0F, corner.x - 6.0F),
                       std::clamp(node.y, at.y + 6.0F, corner.y - 6.0F));
    dl->AddCircleFilled(shown, 5.5F * scale, type == bs::FilterType::Off ? kLabel() : kNode());
    dl->AddCircle(shown, 5.5F * scale, kFilterLine(), 0, 1.5F * scale);
    dl->AddText(ImVec2(at.x + 6.0F * scale, at.y + 3.0F * scale), kLabel(),
                type == bs::FilterType::Off ? "Filter off: drag to switch it on"
                                            : "Drag: cutoff (across), resonance (up)");
    dl->PopClipRect();
}

void SamplerView::draw_filter_tab(const core::TrackModel& t) {
    const float scale = ui_scale();
    ImGui::BeginDisabled(t.frozen);
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("Type");
    ImGui::SameLine();
    param_choice(t, bs::kFilterType, 6, 140.0F * scale);
    ImGui::EndDisabled();
    const ImVec2 room = ImGui::GetContentRegionAvail();
    const float height = std::clamp(room.y - (room.y > 200.0F * scale ? 86.0F * scale : 4.0F * scale),
                                    68.0F * scale, 210.0F * scale);
    draw_filter_graph(t, ImVec2(std::max(60.0F, room.x), height));
    ImGui::BeginDisabled(t.frozen);
    param_knob(t, bs::kCutoff, "Cutoff");
    for (const auto& [id, label] : {std::pair<std::uint32_t, const char*>{bs::kResonance, "Reso"},
                                    {bs::kDrive, "Drive"},
                                    {bs::kFilterEnvAmount, "Envelope"},
                                    {bs::kFilterKeyTrack, "Key track"},
                                    {bs::kFilterVelocity, "Velocity"},
                                    {bs::kLfoFilter, "LFO 1"}}) {
        flow(76.0F * scale);
        param_knob(t, id, label);
    }
    ImGui::EndDisabled();
}

// ---------------------------------------------------------------------------------------------
// Modulation
// ---------------------------------------------------------------------------------------------

void SamplerView::draw_lfo_shape(const core::TrackModel& t, std::uint32_t shape_param, ImVec2 size) {
    const bs::LfoShape shape = bs::lfo_shape(param_value(t, -1, shape_param));
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::Dummy(size);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 corner(at.x + size.x, at.y + size.y);
    dl->AddRectFilled(at, corner, kGraphBg(), 4.0F);
    const float middle = at.y + 0.5F * size.y;
    dl->AddLine(ImVec2(at.x, middle), ImVec2(corner.x, middle), kGraphGrid());
    constexpr std::array<float, 8> kSteps{0.6F, -0.3F, 0.9F, -0.8F, 0.1F, 0.7F, -0.5F, 0.35F}; // "random"
    std::vector<ImVec2> curve;
    for (float px = 2.0F; px < size.x - 2.0F; px += 1.0F) {
        const float cycles = 2.0F * px / size.x;
        const float p = cycles - std::floor(cycles);
        float v = 0.0F;
        switch (shape) {
        case bs::LfoShape::Sine: v = std::sin(6.2831853F * p); break;
        case bs::LfoShape::Triangle: v = p < 0.25F ? 4.0F * p : p < 0.75F ? 2.0F - 4.0F * p : 4.0F * p - 4.0F; break;
        case bs::LfoShape::SawUp: v = 2.0F * p - 1.0F; break;
        case bs::LfoShape::SawDown: v = 1.0F - 2.0F * p; break;
        case bs::LfoShape::Square: v = p < 0.5F ? 1.0F : -1.0F; break;
        case bs::LfoShape::Random: v = kSteps[static_cast<std::size_t>(px / size.x * 7.99F)]; break;
        }
        curve.emplace_back(at.x + px, middle - v * 0.40F * size.y);
    }
    dl->AddPolyline(curve.data(), static_cast<int>(curve.size()), kLfoLine(), 1.6F * ui_scale());
}

void SamplerView::draw_modulation_tab(const core::TrackModel& t) {
    const float scale = ui_scale();
    ImGui::BeginDisabled(t.frozen);
    ImGui::SeparatorText("Matrix");
    const float room = ImGui::GetContentRegionAvail().x;
    const float combo = std::clamp(0.27F * room, 80.0F * scale, 140.0F * scale);
    audio::AudioDevice* dev = slot_device(-1);
    for (std::size_t slot = 0; slot < bs::kModSlots && dev != nullptr; ++slot) {
        ImGui::PushID(static_cast<int>(slot));
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%zu", slot + 1);
        ImGui::SameLine();
        param_choice(t, bs::mod_param(slot, bs::ModField::Source), bs::kModSourceCount, combo);
        ImGui::SameLine();
        ImGui::TextDisabled("to");
        ImGui::SameLine();
        param_choice(t, bs::mod_param(slot, bs::ModField::Dest), bs::kModDestCount, combo);
        ImGui::SameLine();
        const std::uint32_t id = bs::mod_param(slot, bs::ModField::Amount);
        float amount = param_value(t, -1, id) * 200.0F - 100.0F;
        ImGui::SetNextItemWidth(std::max(60.0F * scale, ImGui::GetContentRegionAvail().x));
        if (ImGui::SliderFloat("##amount", &amount, -100.0F, 100.0F, "%+.0f %%")) {
            set_params(-1, {{id, (amount + 100.0F) / 200.0F}}, "Modulation Amount", true);
        }
        if (ImGui::IsItemDeactivated()) {
            bus_.break_coalescing();
        }
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            set_params(-1, {{id, 0.5F}}, "Modulation Amount", false);
        }
        ImGui::PopID();
    }
    const auto lfo = [&](const char* title, std::uint32_t shape, std::uint32_t rate, std::uint32_t fade,
                         bool fixed) {
        ImGui::PushID(title);
        ImGui::SeparatorText(title);
        ImGui::BeginGroup();
        param_choice(t, shape, 6, 110.0F * scale);
        draw_lfo_shape(t, shape, ImVec2(110.0F * scale, 40.0F * scale));
        ImGui::EndGroup();
        flow(76.0F * scale);
        param_knob(t, rate, "Rate");
        flow(76.0F * scale);
        param_knob(t, fade, "Fade in");
        if (fixed) {
            flow(76.0F * scale);
            param_knob(t, bs::kVibrato, "Vibrato");
            flow(76.0F * scale);
            param_knob(t, bs::kLfoFilter, "Cutoff");
        }
        ImGui::PopID();
    };
    lfo("LFO 1", bs::kLfoShape, bs::kLfoRate, bs::kLfoFade, true);
    lfo("LFO 2 (through the matrix)", bs::kLfo2Shape, bs::kLfo2Rate, bs::kLfo2Fade, false);
    ImGui::EndDisabled();
}

// ---------------------------------------------------------------------------------------------
// Effects: the track's insert slots, so every Baccan effect works here as in the mixer
// ---------------------------------------------------------------------------------------------

void SamplerView::draw_effects_tab(const core::TrackModel& t) {
    const float scale = ui_scale();
    ImGui::TextDisabled("The effects of this track, in order (also in the mixer and the Inspector).");
    ImGui::BeginDisabled(t.frozen);
    for (std::size_t slot = 0; slot < t.inserts.size(); ++slot) {
        const std::optional<core::DeviceInstanceModel>& insert = t.inserts[slot];
        audio::AudioDevice* dev = insert.has_value() ? slot_device(static_cast<int>(slot)) : nullptr;
        ImGui::PushID(static_cast<int>(slot));
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("FX %zu", slot + 1);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(160.0F * scale);
        const char* shown = !insert.has_value() ? "None" : dev != nullptr ? dev->name() : insert->plugin_id.c_str();
        if (ImGui::BeginCombo("##effect", shown)) {
            if (ImGui::Selectable("None", !insert.has_value()) && insert.has_value()) {
                (void)bus_.load_device(t.track_id, static_cast<int>(slot), "");
            }
            for (const Effect& effect : kEffects) {
                const bool current = insert.has_value() && insert->plugin_id == effect.id;
                if (ImGui::Selectable(effect.name, current) && !current) {
                    (void)bus_.load_device(t.track_id, static_cast<int>(slot), effect.id);
                }
            }
            ImGui::EndCombo();
        }
        // The first parameters of the effect; the rest are in the Inspector.
        if (dev != nullptr && insert.has_value() && dev->id() == std::string_view(insert->plugin_id)) {
            const std::uint32_t shown_params = std::min<std::uint32_t>(dev->param_count(), 6);
            for (std::uint32_t i = 0; i < shown_params; ++i) {
                if (i > 0) {
                    flow(76.0F * scale);
                }
                param_knob(t, dev->param_info(i).id, dev->param_info(i).name, static_cast<int>(slot));
            }
        }
        ImGui::PopID();
    }
    ImGui::EndDisabled();
}

// ---------------------------------------------------------------------------------------------
// About this sound
// ---------------------------------------------------------------------------------------------

void SamplerView::draw_about_tab(const core::TrackModel& t) {
    const float scale = ui_scale();
    ImGui::SeparatorText("About this sound");
    const core::SampleSlotModel* zone = t.instrument->find_sample(zone_id_);
    if (zone != nullptr) {
        std::vector<std::uint32_t> slots; // the zones that play the same file share its credit
        for (const core::SampleSlotModel& s : t.instrument->samples) {
            if (s.audio_path == zone->audio_path) {
                slots.push_back(s.slot);
            }
        }
        const std::string key = std::to_string(t.track_id) + "|" + zone->audio_path + "|" + zone->credit.author + "|" +
                                zone->credit.source + "|" + zone->credit.licence;
        if (key != credit_key_) { // another sample, or changed elsewhere: show the project's
            credit_key_ = key;
            std::snprintf(credit_author_.data(), credit_author_.size(), "%s", zone->credit.author.c_str());
            std::snprintf(credit_source_.data(), credit_source_.size(), "%s", zone->credit.source.c_str());
            std::snprintf(credit_licence_.data(), credit_licence_.size(), "%s", zone->credit.licence.c_str());
        }
        ImGui::TextWrapped("%s%s", zone->name.c_str(),
                           slots.size() > 1 ? (" (" + std::to_string(slots.size()) + " zones)").c_str() : "");
        ImGui::BeginDisabled(t.frozen);
        bool commit = false;
        const auto field = [&](const char* label, char* buffer, std::size_t size, const char* hint) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("%s", label);
            ImGui::SameLine(70.0F * scale);
            ImGui::SetNextItemWidth(-1.0F);
            ImGui::PushID(label);
            ImGui::InputTextWithHint("##credit", hint, buffer, size);
            commit |= ImGui::IsItemDeactivatedAfterEdit();
            ImGui::PopID();
        };
        field("Author", credit_author_.data(), credit_author_.size(), "Who made the sound");
        field("Source", credit_source_.data(), credit_source_.size(), "Web address or collection");
        field("Licence", credit_licence_.data(), credit_licence_.size(), "For example CC0 1.0");
        ImGui::EndDisabled();
        if (commit) {
            (void)bus_.set_sample_credits(t.track_id, slots,
                                          {credit_author_.data(), credit_source_.data(), credit_licence_.data()});
            credit_key_.clear();
        }
    }
    ImGui::SeparatorText("Credits of this instrument");
    const std::vector<core::SampleCredit> credits = core::instrument_credits(*t.instrument);
    if (credits.empty()) {
        ImGui::TextWrapped("No credits yet. Name the author of every sound you did not make yourself, "
                           "also when the licence does not ask for it.");
    }
    for (const core::SampleCredit& c : credits) {
        std::string line = c.author.empty() ? std::string("Unknown author") : c.author;
        if (!c.licence.empty()) {
            line += "  -  " + c.licence;
        }
        ImGui::Bullet();
        ImGui::TextWrapped("%s", line.c_str());
        if (!c.source.empty()) {
            ImGui::Indent();
            ImGui::PushStyleColor(ImGuiCol_Text, kLabel());
            ImGui::TextWrapped("%s", c.source.c_str());
            ImGui::PopStyleColor();
            ImGui::Unindent();
        }
    }
}

} // namespace baccan::ui
