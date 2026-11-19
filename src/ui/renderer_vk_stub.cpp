// Built when the Vulkan SDK / loader is not available at configure time.
#include "ui/renderer.hpp"

namespace baccan::ui {

std::unique_ptr<Renderer> create_vulkan_renderer(std::string /*preferred_gpu*/) {
    return nullptr;
}

std::vector<GpuInfo> list_vulkan_gpus() {
    return {};
}

} // namespace baccan::ui
