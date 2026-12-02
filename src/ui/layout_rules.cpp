#include "ui/layout_rules.hpp"

#include <algorithm>

namespace baccan::ui {

LayoutClass layout_class_for(float width_px, float scale) noexcept {
    const float design = width_px / std::max(0.25F, scale);
    if (design >= kWideLayoutMin) {
        return LayoutClass::Wide;
    }
    return design >= kNarrowLayoutMin ? LayoutClass::Narrow : LayoutClass::Compact;
}

} // namespace baccan::ui
