// D-022: audio clips and the project tempo.
#include "core/command_bus.hpp"

namespace baccan::core {

int CommandBus::set_clips_tempo(const std::vector<ClipRef>& clips, const ClipTempoChange& change) {
    int changed = 0;
    const bool ok = execute(clips.size() > 1 ? "Clips Tempo" : "Clip Tempo", [&](ProjectModel& proj) {
        changed = 0;
        const TempoMap tempo = proj.transport.tempo_map();
        for (const ClipRef& ref : clips) {
            const TrackModel* track = proj.find_track(ref.track_id);
            ClipModel* clip = proj.find_clip(ref.track_id, ref.clip_id);
            if (track != nullptr && !track->frozen && clip != nullptr &&
                apply_clip_tempo_change(*clip, tempo, change)) {
                ++changed;
            }
        }
        return changed > 0;
    });
    return ok ? changed : 0;
}

} // namespace baccan::core
