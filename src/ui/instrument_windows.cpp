#include "ui/instrument_windows.hpp"

#include "ui/panel_host.hpp"
#include "ui/panels/player_view.hpp"
#include "ui/panels/sampler_view.hpp"

namespace baccan::ui {

void follow_instrument_swaps(PanelHost& panels, SamplerView& sampler, PlayerView& player) {
    if (const auto track = sampler.take_switched_track(); track != 0 && panels.is_visible(sampler.id())) {
        panels.hide(sampler.id());
        player.open_track(track);
        panels.show(player.id(), "timeline");
    }
    if (const auto track = player.take_switched_track(); track != 0 && panels.is_visible(player.id())) {
        panels.hide(player.id());
        sampler.open_track(track);
        panels.show(sampler.id(), "timeline");
    }
}

} // namespace baccan::ui
