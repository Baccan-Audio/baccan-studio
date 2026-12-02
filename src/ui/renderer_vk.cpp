// Vulkan renderer (M13) — based on Dear ImGui's example_sdl3_vulkan, adapted for Baccan:
// device selection (integrated GPU first or user choice), graceful failure (fallback to
// OpenGL instead of abort), swapchain readback for screenshots, runtime VSync switch.

#include "ui/renderer.hpp"

#include <SDL3/SDL_vulkan.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_vulkan.h>

#include <algorithm>
#include <array>
#include <string>
#include <fstream>
#include <filesystem>
#include <cctype>
#include <cstdio>
#include <cstring>

namespace baccan::ui {

namespace {

void log_vk_result(VkResult err) {
    if (err != VK_SUCCESS) {
        std::fprintf(stderr, "baccan: [vulkan] VkResult = %d\n", static_cast<int>(err));
    }
}

std::string lower(std::string s) {
    std::ranges::transform(s, s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

const char* device_type_name(VkPhysicalDeviceType t) {
    switch (t) {
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
        return "integrated";
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
        return "discrete";
    case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
        return "virtual";
    case VK_PHYSICAL_DEVICE_TYPE_CPU:
        return "cpu";
    default:
        return "other";
    }
}

/// True on laptops (a battery is present).
bool has_battery() {
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator("/sys/class/power_supply", ec)) {
        std::ifstream f(entry.path() / "type");
        std::string type;
        if (!(f >> type) || type != "Battery") {
            continue;
        }
        // Wireless mice and keyboards also show up as batteries, with scope "Device".
        std::ifstream sf(entry.path() / "scope");
        std::string scope;
        if (sf >> scope && scope == "Device") {
            continue;
        }
        return true;
    }
    return false;
}

/// Lower = preferred. On a laptop the integrated GPU comes first (it usually drives the panel and
/// keeps the dedicated GPU asleep; a DAW UI does not need it). On a desktop the discrete GPU comes
/// first: the monitors are normally wired to it, and presenting from the integrated GPU to a
/// window on another GPU's output crashes some drivers (RADV on a desktop with an NVIDIA card).
int type_rank(VkPhysicalDeviceType t) {
    static const bool laptop = has_battery();
    switch (t) {
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
        return laptop ? 0 : 1;
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
        return laptop ? 1 : 0;
    case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
        return 2;
    case VK_PHYSICAL_DEVICE_TYPE_CPU:
        return 4;
    default:
        return 3;
    }
}

class VulkanRenderer final : public Renderer {
public:
    explicit VulkanRenderer(std::string preferred_gpu) : preferred_(lower(std::move(preferred_gpu))) {}

    ~VulkanRenderer() override { destroy(); }

    [[nodiscard]] RendererBackend backend() const noexcept override {
        return RendererBackend::Vulkan;
    }
    [[nodiscard]] const std::string& description() const noexcept override { return desc_; }
    [[nodiscard]] SDL_WindowFlags window_flags() const noexcept override {
        return SDL_WINDOW_VULKAN;
    }

    bool init(SDL_Window* window, bool vsync, std::string* error) override {
        window_ = window;
        vsync_ = vsync;
        const auto fail = [&](const char* what, VkResult r = VK_SUCCESS) {
            if (error != nullptr) {
                char buf[256];
                std::snprintf(buf, sizeof(buf), "%s (VkResult %d)", what, static_cast<int>(r));
                *error = buf;
            }
            destroy();
            return false;
        };

        // Instance
        Uint32 sdl_ext_count = 0;
        const char* const* sdl_exts = SDL_Vulkan_GetInstanceExtensions(&sdl_ext_count);
        if (sdl_exts == nullptr) {
            return fail("SDL_Vulkan_GetInstanceExtensions failed (no Vulkan loader?)");
        }
        std::vector<const char*> exts(sdl_exts, sdl_exts + sdl_ext_count);
        VkApplicationInfo app{};
        app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        app.pApplicationName = "Baccan Studio";
        app.pEngineName = "Baccan Studio";
        app.apiVersion = VK_API_VERSION_1_1;
        VkInstanceCreateInfo ici{};
        ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        ici.pApplicationInfo = &app;
        ici.enabledExtensionCount = static_cast<std::uint32_t>(exts.size());
        ici.ppEnabledExtensionNames = exts.data();
        if (VkResult r = vkCreateInstance(&ici, nullptr, &instance_); r != VK_SUCCESS) {
            instance_ = VK_NULL_HANDLE;
            return fail("vkCreateInstance failed", r);
        }

        // Surface (needed to pick a device able to present to it)
        if (!SDL_Vulkan_CreateSurface(window_, instance_, nullptr, &surface_)) {
            surface_ = VK_NULL_HANDLE;
            return fail("SDL_Vulkan_CreateSurface failed");
        }

        if (!pick_device()) {
            return fail("No Vulkan device can present to this window");
        }

        // Logical device + queue
        const float priority = 1.0F;
        VkDeviceQueueCreateInfo qi{};
        qi.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        qi.queueFamilyIndex = queue_family_;
        qi.queueCount = 1;
        qi.pQueuePriorities = &priority;
        const char* dev_exts[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
        VkDeviceCreateInfo dci{};
        dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qi;
        dci.enabledExtensionCount = 1;
        dci.ppEnabledExtensionNames = dev_exts;
        if (VkResult r = vkCreateDevice(physical_, &dci, nullptr, &device_); r != VK_SUCCESS) {
            device_ = VK_NULL_HANDLE;
            return fail("vkCreateDevice failed", r);
        }
        vkGetDeviceQueue(device_, queue_family_, 0, &queue_);

        // Descriptor pool for ImGui textures (font atlas, user textures)
        const std::array<VkDescriptorPoolSize, 2> pool_sizes{{
            {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, IMGUI_IMPL_VULKAN_MINIMUM_SAMPLED_IMAGE_POOL_SIZE},
            {VK_DESCRIPTOR_TYPE_SAMPLER, IMGUI_IMPL_VULKAN_MINIMUM_SAMPLER_POOL_SIZE},
        }};
        VkDescriptorPoolCreateInfo pci{};
        pci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        pci.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
        for (const auto& ps : pool_sizes) {
            pci.maxSets += ps.descriptorCount;
        }
        pci.poolSizeCount = static_cast<std::uint32_t>(pool_sizes.size());
        pci.pPoolSizes = pool_sizes.data();
        if (VkResult r = vkCreateDescriptorPool(device_, &pci, nullptr, &descriptor_pool_);
            r != VK_SUCCESS) {
            descriptor_pool_ = VK_NULL_HANDLE;
            return fail("vkCreateDescriptorPool failed", r);
        }

        // Swapchain for the main window
        wd_.Surface = surface_;
        const std::array<VkFormat, 4> formats{VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM,
                                               VK_FORMAT_B8G8R8_UNORM, VK_FORMAT_R8G8B8_UNORM};
        wd_.SurfaceFormat = ImGui_ImplVulkanH_SelectSurfaceFormat(
            physical_, surface_, formats.data(), static_cast<int>(formats.size()),
            VK_COLORSPACE_SRGB_NONLINEAR_KHR);
        wd_.PresentMode = select_present_mode();
        int w = 0;
        int h = 0;
        SDL_GetWindowSizeInPixels(window_, &w, &h);
        ImGui_ImplVulkanH_CreateOrResizeWindow(instance_, physical_, device_, &wd_, queue_family_,
                                               nullptr, std::max(w, 1), std::max(h, 1),
                                               kMinImageCount, VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        swapchain_ready_ = wd_.Swapchain != VK_NULL_HANDLE;
        if (!swapchain_ready_) {
            return fail("Swapchain creation failed");
        }
        return true;
    }

    bool init_imgui() override {
        if (!ImGui_ImplSDL3_InitForVulkan(window_)) {
            return false;
        }
        ImGui_ImplVulkan_InitInfo info{};
        info.ApiVersion = VK_API_VERSION_1_1;
        info.Instance = instance_;
        info.PhysicalDevice = physical_;
        info.Device = device_;
        info.QueueFamily = queue_family_;
        info.Queue = queue_;
        info.DescriptorPool = descriptor_pool_;
        info.MinImageCount = kMinImageCount;
        info.ImageCount = wd_.ImageCount;
        info.PipelineInfoMain.RenderPass = wd_.RenderPass;
        info.PipelineInfoMain.Subpass = 0;
        info.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
        info.CheckVkResultFn = &log_vk_result;
        // Vertex / index buffers grow in big steps: without a floor each small growth of the
        // draw data reallocated device memory (a frame-time spike) for every frame in flight.
        info.MinAllocationSize = 1024U * 1024U;
        imgui_ready_ = ImGui_ImplVulkan_Init(&info);
        return imgui_ready_;
    }

    void shutdown_imgui() override {
        if (device_ != VK_NULL_HANDLE) {
            vkDeviceWaitIdle(device_);
        }
        if (imgui_ready_) {
            ImGui_ImplVulkan_Shutdown();
            imgui_ready_ = false;
        }
        ImGui_ImplSDL3_Shutdown();
    }

    void new_frame() override {
        int w = 0;
        int h = 0;
        SDL_GetWindowSizeInPixels(window_, &w, &h);
        if (w > 0 && h > 0 && (rebuild_ || wd_.Width != w || wd_.Height != h)) {
            ImGui_ImplVulkan_SetMinImageCount(kMinImageCount);
            wd_.PresentMode = select_present_mode();
            ImGui_ImplVulkanH_CreateOrResizeWindow(instance_, physical_, device_, &wd_,
                                                   queue_family_, nullptr, w, h, kMinImageCount,
                                                   VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
            wd_.FrameIndex = 0;
            rebuild_ = false;
        }
        ImGui_ImplVulkan_NewFrame();
    }

    void render_main(ImDrawData* draw_data, const ImVec4& clear) override {
        frame_rendered_ = false;
        if (draw_data == nullptr || draw_data->DisplaySize.x <= 0.0F ||
            draw_data->DisplaySize.y <= 0.0F) {
            return;
        }
        wd_.ClearValue.color.float32[0] = clear.x;
        wd_.ClearValue.color.float32[1] = clear.y;
        wd_.ClearValue.color.float32[2] = clear.z;
        wd_.ClearValue.color.float32[3] = clear.w;

        VkSemaphore acquired = wd_.FrameSemaphores[wd_.SemaphoreIndex].ImageAcquiredSemaphore;
        VkSemaphore complete = wd_.FrameSemaphores[wd_.SemaphoreIndex].RenderCompleteSemaphore;
        VkResult err = vkAcquireNextImageKHR(device_, wd_.Swapchain, UINT64_MAX, acquired,
                                             VK_NULL_HANDLE, &wd_.FrameIndex);
        if (err == VK_ERROR_OUT_OF_DATE_KHR || err == VK_SUBOPTIMAL_KHR) {
            rebuild_ = true;
        }
        if (err == VK_ERROR_OUT_OF_DATE_KHR || (err != VK_SUCCESS && err != VK_SUBOPTIMAL_KHR)) {
            return;
        }

        ImGui_ImplVulkanH_Frame* fd = &wd_.Frames[wd_.FrameIndex];
        vkWaitForFences(device_, 1, &fd->Fence, VK_TRUE, UINT64_MAX);
        vkResetFences(device_, 1, &fd->Fence);
        vkResetCommandPool(device_, fd->CommandPool, 0);
        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(fd->CommandBuffer, &bi);

        VkRenderPassBeginInfo rp{};
        rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        rp.renderPass = wd_.RenderPass;
        rp.framebuffer = fd->Framebuffer;
        rp.renderArea.extent.width = static_cast<std::uint32_t>(wd_.Width);
        rp.renderArea.extent.height = static_cast<std::uint32_t>(wd_.Height);
        rp.clearValueCount = 1;
        rp.pClearValues = &wd_.ClearValue;
        vkCmdBeginRenderPass(fd->CommandBuffer, &rp, VK_SUBPASS_CONTENTS_INLINE);
        ImGui_ImplVulkan_RenderDrawData(draw_data, fd->CommandBuffer);
        vkCmdEndRenderPass(fd->CommandBuffer);
        vkEndCommandBuffer(fd->CommandBuffer);

        const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.waitSemaphoreCount = 1;
        si.pWaitSemaphores = &acquired;
        si.pWaitDstStageMask = &wait_stage;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &fd->CommandBuffer;
        si.signalSemaphoreCount = 1;
        si.pSignalSemaphores = &complete;
        if (vkQueueSubmit(queue_, 1, &si, fd->Fence) == VK_SUCCESS) {
            frame_rendered_ = true;
        }
    }

    void render_platform_windows() override {
        ImGui::UpdatePlatformWindows();
        ImGui::RenderPlatformWindowsDefault();
    }

    void present() override {
        if (!frame_rendered_ || rebuild_) {
            return;
        }
        VkSemaphore complete = wd_.FrameSemaphores[wd_.SemaphoreIndex].RenderCompleteSemaphore;
        VkPresentInfoKHR pi{};
        pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        pi.waitSemaphoreCount = 1;
        pi.pWaitSemaphores = &complete;
        pi.swapchainCount = 1;
        pi.pSwapchains = &wd_.Swapchain;
        pi.pImageIndices = &wd_.FrameIndex;
        const VkResult err = vkQueuePresentKHR(queue_, &pi);
        if (err == VK_ERROR_OUT_OF_DATE_KHR || err == VK_SUBOPTIMAL_KHR) {
            rebuild_ = true;
        }
        if (err == VK_ERROR_OUT_OF_DATE_KHR) {
            return;
        }
        wd_.SemaphoreIndex = (wd_.SemaphoreIndex + 1) % wd_.SemaphoreCount;
    }

    void set_vsync(bool enabled) override {
        if (vsync_ != enabled) {
            vsync_ = enabled;
            rebuild_ = true; // present mode changes require a new swapchain
        }
    }

    bool capture_rgba(std::vector<unsigned char>& rgba, int& w, int& h) override {
        if (!frame_rendered_) {
            return false;
        }
        w = wd_.Width;
        h = wd_.Height;
        const VkDeviceSize size = static_cast<VkDeviceSize>(w) * static_cast<VkDeviceSize>(h) * 4U;
        vkQueueWaitIdle(queue_);

        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkBufferCreateInfo bci{};
        bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bci.size = size;
        bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (vkCreateBuffer(device_, &bci, nullptr, &buffer) != VK_SUCCESS) {
            return false;
        }
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device_, buffer, &req);
        VkPhysicalDeviceMemoryProperties props{};
        vkGetPhysicalDeviceMemoryProperties(physical_, &props);
        std::uint32_t type = UINT32_MAX;
        const VkMemoryPropertyFlags want =
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        for (std::uint32_t i = 0; i < props.memoryTypeCount; ++i) {
            if ((req.memoryTypeBits & (1U << i)) != 0U &&
                (props.memoryTypes[i].propertyFlags & want) == want) {
                type = i;
                break;
            }
        }
        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = type;
        if (type == UINT32_MAX || vkAllocateMemory(device_, &mai, nullptr, &memory) != VK_SUCCESS) {
            vkDestroyBuffer(device_, buffer, nullptr);
            return false;
        }
        vkBindBufferMemory(device_, buffer, memory, 0);

        ImGui_ImplVulkanH_Frame* fd = &wd_.Frames[wd_.FrameIndex];
        VkCommandPoolCreateInfo cpi{};
        cpi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        cpi.queueFamilyIndex = queue_family_;
        VkCommandPool pool = VK_NULL_HANDLE;
        vkCreateCommandPool(device_, &cpi, nullptr, &pool);
        VkCommandBufferAllocateInfo cai{};
        cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cai.commandPool = pool;
        cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cai.commandBufferCount = 1;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        vkAllocateCommandBuffers(device_, &cai, &cmd);
        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(cmd, &bi);

        VkImageMemoryBarrier barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        barrier.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = fd->Backbuffer;
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                             &barrier);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h), 1};
        vkCmdCopyImageToBuffer(cmd, fd->Backbuffer, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer,
                               1, &region);
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        barrier.dstAccessMask = 0;
        barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1,
                             &barrier);
        vkEndCommandBuffer(cmd);
        VkSubmitInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        vkQueueSubmit(queue_, 1, &si, VK_NULL_HANDLE);
        vkQueueWaitIdle(queue_);

        void* mapped = nullptr;
        bool ok = vkMapMemory(device_, memory, 0, size, 0, &mapped) == VK_SUCCESS;
        if (ok) {
            const auto* src = static_cast<const unsigned char*>(mapped);
            rgba.assign(src, src + size);
            vkUnmapMemory(device_, memory);
            const VkFormat f = wd_.SurfaceFormat.format;
            if (f == VK_FORMAT_B8G8R8A8_UNORM || f == VK_FORMAT_B8G8R8A8_SRGB) {
                for (std::size_t i = 0; i + 3 < rgba.size(); i += 4) {
                    std::swap(rgba[i], rgba[i + 2]);
                }
            }
            for (std::size_t i = 3; i < rgba.size(); i += 4) {
                rgba[i] = 255;
            }
        }
        vkFreeCommandBuffers(device_, pool, 1, &cmd);
        vkDestroyCommandPool(device_, pool, nullptr);
        vkFreeMemory(device_, memory, nullptr);
        vkDestroyBuffer(device_, buffer, nullptr);
        return ok;
    }

private:
    static constexpr std::uint32_t kMinImageCount = 2;

    VkPresentModeKHR select_present_mode() const {
        if (vsync_) {
            const VkPresentModeKHR fifo = VK_PRESENT_MODE_FIFO_KHR;
            return ImGui_ImplVulkanH_SelectPresentMode(physical_, surface_, &fifo, 1);
        }
        const std::array<VkPresentModeKHR, 3> modes{
            VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR, VK_PRESENT_MODE_FIFO_KHR};
        return ImGui_ImplVulkanH_SelectPresentMode(physical_, surface_, modes.data(),
                                                   static_cast<int>(modes.size()));
    }

    bool pick_device() {
        std::uint32_t count = 0;
        vkEnumeratePhysicalDevices(instance_, &count, nullptr);
        std::vector<VkPhysicalDevice> devices(count);
        vkEnumeratePhysicalDevices(instance_, &count, devices.data());

        int best_score = 1 << 30;
        for (VkPhysicalDevice dev : devices) {
            VkPhysicalDeviceProperties props{};
            vkGetPhysicalDeviceProperties(dev, &props);
            std::uint32_t qcount = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(dev, &qcount, nullptr);
            std::vector<VkQueueFamilyProperties> qprops(qcount);
            vkGetPhysicalDeviceQueueFamilyProperties(dev, &qcount, qprops.data());
            std::uint32_t family = UINT32_MAX;
            for (std::uint32_t i = 0; i < qcount; ++i) {
                VkBool32 present = VK_FALSE;
                vkGetPhysicalDeviceSurfaceSupportKHR(dev, i, surface_, &present);
                if ((qprops[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0U && present == VK_TRUE) {
                    family = i;
                    break;
                }
            }
            if (family == UINT32_MAX) {
                continue;
            }
            int score = type_rank(props.deviceType);
            if (!preferred_.empty() && lower(props.deviceName).find(preferred_) != std::string::npos) {
                score = -1; // user choice wins
            }
            if (score < best_score) {
                best_score = score;
                physical_ = dev;
                queue_family_ = family;
                char buf[320];
                std::snprintf(buf, sizeof(buf), "Vulkan %u.%u · %s",
                              VK_API_VERSION_MAJOR(props.apiVersion),
                              VK_API_VERSION_MINOR(props.apiVersion), props.deviceName);
                desc_ = buf;
            }
        }
        return physical_ != VK_NULL_HANDLE;
    }

    void destroy() {
        if (device_ != VK_NULL_HANDLE) {
            vkDeviceWaitIdle(device_);
            if (wd_.Swapchain != VK_NULL_HANDLE || !wd_.Frames.empty()) {
                ImGui_ImplVulkanH_DestroyWindow(instance_, device_, &wd_, nullptr);
            }
            if (descriptor_pool_ != VK_NULL_HANDLE) {
                vkDestroyDescriptorPool(device_, descriptor_pool_, nullptr);
                descriptor_pool_ = VK_NULL_HANDLE;
            }
            vkDestroyDevice(device_, nullptr);
            device_ = VK_NULL_HANDLE;
        }
        if (surface_ != VK_NULL_HANDLE) {
            vkDestroySurfaceKHR(instance_, surface_, nullptr);
            surface_ = VK_NULL_HANDLE;
        }
        if (instance_ != VK_NULL_HANDLE) {
            vkDestroyInstance(instance_, nullptr);
            instance_ = VK_NULL_HANDLE;
        }
    }

    std::string preferred_;
    std::string desc_ = "Vulkan";
    SDL_Window* window_ = nullptr;
    bool vsync_ = true;
    bool rebuild_ = false;
    bool swapchain_ready_ = false;
    bool imgui_ready_ = false;
    bool frame_rendered_ = false;

    VkInstance instance_ = VK_NULL_HANDLE;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_ = VK_NULL_HANDLE;
    std::uint32_t queue_family_ = UINT32_MAX;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    VkDescriptorPool descriptor_pool_ = VK_NULL_HANDLE;
    ImGui_ImplVulkanH_Window wd_;
};

} // namespace

std::unique_ptr<Renderer> create_vulkan_renderer(std::string preferred_gpu) {
    return std::make_unique<VulkanRenderer>(std::move(preferred_gpu));
}

std::vector<GpuInfo> list_vulkan_gpus() {
    std::vector<GpuInfo> out;
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;
    VkInstance inst = VK_NULL_HANDLE;
    if (vkCreateInstance(&ici, nullptr, &inst) != VK_SUCCESS) {
        return out;
    }
    std::uint32_t count = 0;
    vkEnumeratePhysicalDevices(inst, &count, nullptr);
    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(inst, &count, devices.data());
    for (VkPhysicalDevice dev : devices) {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(dev, &props);
        out.push_back({props.deviceName, device_type_name(props.deviceType)});
    }
    vkDestroyInstance(inst, nullptr);
    return out;
}

} // namespace baccan::ui
