// Baccan Tune: CommandBus commands for the pitch edit of audio clips. The edit math lives in
// `tune/edit.hpp`; here it is applied to a copy of the clip's immutable edit, one undo step each.
#include "core/command_bus.hpp"

#include <algorithm>
#include <cmath>

namespace baccan::core {

namespace {

/// Coalescing keys share the CommandBus space: tags 20.. are Tune's.
std::uint64_t tune_key(CommandBus::PitchGesture g, std::uint32_t track, std::uint32_t clip) noexcept {
    if (g == CommandBus::PitchGesture::None) {
        return 0;
    }
    return (static_cast<std::uint64_t>(20U + static_cast<unsigned>(g)) << 56U) |
           (static_cast<std::uint64_t>(track) << 24U) | static_cast<std::uint64_t>(clip & 0xFFFFFFU);
}

} // namespace

bool CommandBus::edit_pitch(std::uint32_t track_id, std::uint32_t clip_id, const PitchSeed& seed,
                            std::string description, const PitchMutation& mutate,
                            PitchGesture coalesce) {
    if (!mutate) {
        return false;
    }
    return execute(
        std::move(description),
        [&](ProjectModel& proj) {
            ClipModel* clip = proj.find_clip(track_id, clip_id);
            if (clip == nullptr || clip->kind != ClipKind::Audio) {
                return false;
            }
            const std::shared_ptr<const tune::PitchEdit>& base = clip->pitch_edit != nullptr ? clip->pitch_edit : seed;
            if (base == nullptr) {
                return false;
            }
            auto next = std::make_shared<tune::PitchEdit>(*base);
            if (!mutate(*next) || *next == *base) {
                return false;
            }
            clip->pitch_edit = std::move(next);
            return true;
        },
        tune_key(coalesce, track_id, clip_id));
}

bool CommandBus::update_pitch_notes(std::uint32_t track_id, std::uint32_t clip_id, const PitchSeed& seed,
                                    const std::vector<tune::EditNote>& notes, bool coalesce) {
    return edit_pitch(
        track_id, clip_id, seed, notes.size() > 1 ? "Edit Pitch Notes" : "Edit Pitch Note",
        [&](tune::PitchEdit& edit) {
            bool any = false;
            for (const tune::EditNote& n : notes) {
                if (tune::EditNote* dst = edit.find(n.id); dst != nullptr) {
                    *dst = n;
                    any = true;
                }
            }
            if (any) {
                tune::sanitize(edit);
            }
            return any;
        },
        coalesce ? PitchGesture::Notes : PitchGesture::None);
}

std::uint32_t CommandBus::split_pitch_note(std::uint32_t track_id, std::uint32_t clip_id,
                                           const PitchSeed& seed, std::uint32_t note_id, double at_s,
                                           const tune::PitchContour* contour) {
    std::uint32_t created = 0;
    const bool ok = edit_pitch(track_id, clip_id, seed, "Split Pitch Note", [&](tune::PitchEdit& edit) {
        created = tune::split_note(edit, note_id, at_s, contour);
        return created != 0;
    });
    return ok ? created : 0;
}

std::uint32_t CommandBus::merge_pitch_notes(std::uint32_t track_id, std::uint32_t clip_id,
                                            const PitchSeed& seed,
                                            const std::vector<std::uint32_t>& note_ids,
                                            const tune::PitchContour* contour) {
    std::uint32_t kept = 0;
    const bool ok = edit_pitch(track_id, clip_id, seed, "Merge Pitch Notes", [&](tune::PitchEdit& edit) {
        kept = tune::merge_notes(edit, note_ids, contour);
        return kept != 0;
    });
    return ok ? kept : 0;
}

bool CommandBus::correct_pitch(std::uint32_t track_id, std::uint32_t clip_id, const PitchSeed& seed,
                               const std::vector<std::uint32_t>& note_ids, std::optional<float> amount,
                               std::optional<float> drift_removal, std::optional<tune::Scale> scale,
                               bool coalesce) {
    return edit_pitch(
        track_id, clip_id, seed, "Correct Pitch",
        [&](tune::PitchEdit& edit) {
            bool changed = false;
            if (scale.has_value() && !(edit.scale == *scale)) {
                edit.scale = *scale;
                tune::sanitize(edit);
                changed = true;
            }
            return tune::correct_notes(edit, note_ids, amount, drift_removal) || changed;
        },
        coalesce ? PitchGesture::Correct : PitchGesture::None);
}

bool CommandBus::set_pitch_scale(std::uint32_t track_id, std::uint32_t clip_id, const PitchSeed& seed,
                                 tune::Scale scale) {
    return edit_pitch(track_id, clip_id, seed, "Set Pitch Scale", [&](tune::PitchEdit& edit) {
        edit.scale = scale;
        tune::sanitize(edit);
        return true;
    });
}

bool CommandBus::reset_pitch_notes(std::uint32_t track_id, std::uint32_t clip_id,
                                   const std::vector<std::uint32_t>& note_ids) {
    return edit_pitch(track_id, clip_id, nullptr, "Reset Pitch Notes", [&](tune::PitchEdit& edit) {
        return tune::reset_notes(edit, note_ids);
    });
}

bool CommandBus::clear_pitch_edit(std::uint32_t track_id, std::uint32_t clip_id) {
    return execute("Remove Pitch Edits", [=](ProjectModel& proj) {
        ClipModel* clip = proj.find_clip(track_id, clip_id);
        if (clip == nullptr || clip->pitch_edit == nullptr) {
            return false;
        }
        clip->pitch_edit.reset();
        return true;
    });
}

bool CommandBus::set_pitch_detection(std::uint32_t track_id, std::uint32_t clip_id,
                                     std::shared_ptr<const tune::PitchEdit> edit) {
    if (edit == nullptr) {
        return false;
    }
    return execute("Change Note Detection", [&](ProjectModel& proj) {
        ClipModel* clip = proj.find_clip(track_id, clip_id);
        if (clip == nullptr || clip->kind != ClipKind::Audio) {
            return false;
        }
        if (clip->pitch_edit != nullptr && *clip->pitch_edit == *edit) {
            return false;
        }
        if (clip->pitch_edit == nullptr && edit->detection.is_default() && edit->is_identity()) {
            return false; // the analysis the clip already uses
        }
        clip->pitch_edit = edit;
        return true;
    });
}

std::uint32_t CommandBus::store_unpitched_block(std::uint32_t track_id, std::uint32_t clip_id,
                                                const PitchSeed& seed, const tune::PitchContour& contour,
                                                double source_s, PitchGesture coalesce) {
    std::uint32_t id = 0;
    // Already stored: nothing to do.
    if (const ClipModel* clip = model().find_clip(track_id, clip_id); clip != nullptr) {
        const auto& edit = clip->pitch_edit != nullptr ? clip->pitch_edit : seed;
        if (edit != nullptr) {
            for (const tune::EditNote& n : edit->notes) {
                if (n.unpitched && source_s >= n.source_start_s && source_s < n.source_end_s) {
                    return n.id;
                }
            }
        }
    }
    (void)edit_pitch(
        track_id, clip_id, seed, "Edit Unpitched Audio",
        [&](tune::PitchEdit& edit) {
            id = tune::store_unpitched(edit, contour, source_s);
            return id != 0;
        },
        coalesce);
    return id;
}

tune::AddNoteResult CommandBus::add_pitch_note(std::uint32_t track_id, std::uint32_t clip_id, const PitchSeed& seed,
                                               const tune::PitchContour& contour, double from_s, double to_s,
                                               std::optional<double> midi) {
    tune::AddNoteResult result;
    const bool ok = edit_pitch(track_id, clip_id, seed, "Add Pitch Note", [&](tune::PitchEdit& edit) {
        result = tune::add_note(edit, contour, from_s, to_s, midi);
        return result.id != 0;
    });
    if (!ok && result.id != 0) {
        result = {};
        result.message = "The clip cannot be edited.";
    }
    return result;
}

bool CommandBus::convert_unpitched_block(std::uint32_t track_id, std::uint32_t clip_id, const PitchSeed& seed,
                                         const tune::PitchContour& contour, std::uint32_t block_id,
                                         std::optional<double> midi, std::string* why) {
    return edit_pitch(track_id, clip_id, seed, "Convert to Note", [&](tune::PitchEdit& edit) {
        return tune::convert_to_note(edit, contour, block_id, midi, why);
    });
}

bool CommandBus::set_pitch_note_boundary(std::uint32_t track_id, std::uint32_t clip_id, const PitchSeed& seed,
                                         std::uint32_t note_id, tune::NoteEdge edge, double t,
                                         const tune::PitchContour* contour, bool coalesce) {
    return edit_pitch(
        track_id, clip_id, seed, "Move Note Boundary",
        [&](tune::PitchEdit& edit) { return tune::set_note_boundary(edit, note_id, edge, t, contour); },
        coalesce ? PitchGesture::Boundary : PitchGesture::None);
}

} // namespace baccan::core
