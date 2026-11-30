#pragma once

namespace baccan::ui {

class PanelHost;
class PlayerView;
class SamplerView;

/// Keeps the sampler and preset player windows on the right instrument: when the track one of them
/// shows gets the other instrument, that window closes and the other opens for the track. Call once
/// per frame, after the views' `update()`.
void follow_instrument_swaps(PanelHost& panels, SamplerView& sampler, PlayerView& player);

} // namespace baccan::ui
