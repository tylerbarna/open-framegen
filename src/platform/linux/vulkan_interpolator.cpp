#include "platform/linux/vulkan_interpolator.h"

#include <vulkan/vulkan.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <unistd.h>
#include <vector>

namespace ofg {

namespace {

std::string str_to_lower(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

const char* vk_vendor_name(uint32_t vendor_id, const std::string& dev_name) {
    switch (vendor_id) {
    case 0x10DEu: return "NVIDIA";
    case 0x1002u:
    case 0x1022u: return "AMD";
    case 0x8086u: return "Intel";
    case 0x10005u: return "Mesa Lavapipe";
    default: {
        const std::string low = str_to_lower(dev_name);
        if (low.find("llvmpipe") != std::string::npos || low.find("lavapipe") != std::string::npos) {
            return "Mesa Lavapipe";
        }
        return "Unknown";
    }
    }
}

bool is_software_vk_device(const VkPhysicalDeviceProperties& props) {
    if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) return true;
    const std::string low = str_to_lower(props.deviceName);
    return low.find("llvmpipe") != std::string::npos ||
           low.find("lavapipe") != std::string::npos ||
           low.find("swiftshader") != std::string::npos;
}

uint64_t compute_device_local_mb(VkPhysicalDevice phys) {
    VkPhysicalDeviceMemoryProperties mem{};
    vkGetPhysicalDeviceMemoryProperties(phys, &mem);
    uint64_t bytes = 0;
    for (uint32_t i = 0; i < mem.memoryHeapCount; ++i) {
        if ((mem.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0u) {
            bytes += mem.memoryHeaps[i].size;
        }
    }
    return bytes / (1024ULL * 1024ULL);
}

uint32_t div_ceil_2(uint32_t v) {
    return std::max(1u, (v + 1u) / 2u);
}

std::filesystem::path linux_exe_dir() {
    std::error_code ec;
    auto p = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (!ec && !p.empty()) {
        return p.parent_path();
    }
    return std::filesystem::current_path();
}

std::filesystem::path resolve_spv_path(const std::string& explicit_dir, const char* file_name) {
    std::vector<std::filesystem::path> cands;
    if (!explicit_dir.empty()) {
        std::filesystem::path p(explicit_dir);
        cands.push_back(p / file_name);
        cands.push_back(p / "vulkan" / file_name);
    }
    const auto exe_dir = linux_exe_dir();
    cands.push_back(exe_dir / "shaders" / "vulkan" / file_name);
    cands.push_back(exe_dir / "shaders" / file_name);
    cands.push_back(exe_dir.parent_path() / "share" / "open-framegen" / "shaders" / "vulkan" / file_name);
    cands.push_back(std::filesystem::current_path() / "shaders" / "vulkan" / file_name);
#ifdef OFG_VULKAN_SHADER_DIR_STR
    cands.push_back(std::filesystem::path(OFG_VULKAN_SHADER_DIR_STR) / file_name);
#endif
    std::error_code ec;
    for (const auto& c : cands) {
        if (std::filesystem::exists(c, ec) && std::filesystem::is_regular_file(c, ec)) {
            return c;
        }
    }
    throw std::runtime_error(std::string("Could not locate Vulkan SPIR-V shader: ") + file_name);
}

std::vector<uint32_t> read_spv_words(const std::filesystem::path& path) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) {
        throw std::runtime_error("Failed to open SPIR-V file: " + path.string());
    }
    const std::streamsize sz = ifs.tellg();
    if (sz <= 0 || (sz % 4) != 0) {
        throw std::runtime_error("Invalid SPIR-V file size: " + path.string());
    }
    ifs.seekg(0, std::ios::beg);
    std::vector<uint32_t> words(static_cast<size_t>(sz / 4));
    ifs.read(reinterpret_cast<char*>(words.data()), sz);
    if (!ifs) {
        throw std::runtime_error("Failed reading SPIR-V file: " + path.string());
    }
    return words;
}

float half_to_float(uint16_t h) {
    uint32_t sign = (static_cast<uint32_t>(h & 0x8000u)) << 16;
    uint32_t exp = (h & 0x7C00u) >> 10;
    uint32_t mant = h & 0x03FFu;
    uint32_t bits = 0;
    if (exp == 0) {
        if (mant == 0) {
            bits = sign;
        } else {
            exp = 113;
            while ((mant & 0x0400u) == 0) {
                mant <<= 1;
                --exp;
            }
            mant &= 0x03FFu;
            bits = sign | (exp << 23) | (mant << 13);
        }
    } else if (exp == 31) {
        bits = sign | 0x7F800000u | (mant << 13);
    } else {
        bits = sign | ((exp + 112u) << 23) | (mant << 13);
    }
    float f = 0.0f;
    std::memcpy(&f, &bits, sizeof(f));
    return f;
}

struct alignas(16) FrameParamsCB {
    uint32_t full_size[2];
    uint32_t src_level_size[2];
    uint32_t dst_level_size[2];
    uint32_t pyramid_level;
    float alpha;
    float cut_mad_thresh;
    float occ_thresh;
    float hud_diff_thresh;
    float hud_edge_thresh;
    float cut_hist_thresh;
    uint32_t quality_mode;
    float flow_to_luma_scale;
    float pad2;
};
static_assert(sizeof(FrameParamsCB) == 64, "FrameParamsCB must be 64 bytes");

struct alignas(16) FpsOverlayCB {
    uint32_t target_size[2];
    uint32_t box_origin[2];
    uint32_t box_size[2];
    uint32_t char_count;
    uint32_t scale;
    uint32_t packed_chars[12];
};
static_assert(sizeof(FpsOverlayCB) == 80, "FpsOverlayCB must be 80 bytes");

void vk_check(VkResult rc, const char* msg) {
    if (rc != VK_SUCCESS) {
        throw std::runtime_error(std::string(msg) + " (VkResult=" + std::to_string(static_cast<int>(rc)) + ")");
    }
}

uint32_t find_memory_type(
    VkPhysicalDevice phys,
    uint32_t type_filter,
    VkMemoryPropertyFlags properties) {
    VkPhysicalDeviceMemoryProperties mem{};
    vkGetPhysicalDeviceMemoryProperties(phys, &mem);
    for (uint32_t i = 0; i < mem.memoryTypeCount; ++i) {
        if ((type_filter & (1u << i)) != 0u &&
            (mem.memoryTypes[i].propertyFlags & properties) == properties) {
            return i;
        }
    }
    throw std::runtime_error("Failed to find matching Vulkan memory type");
}

VkInstance create_headless_vk_instance() {
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "open-framegen";
    app.applicationVersion = VK_MAKE_VERSION(0, 2, 0);
    app.pEngineName = "open-framegen";
    app.engineVersion = VK_MAKE_VERSION(0, 2, 0);
    app.apiVersion = VK_API_VERSION_1_2;

    VkInstanceCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ci.pApplicationInfo = &app;

    VkInstance inst = VK_NULL_HANDLE;
    if (vkCreateInstance(&ci, nullptr, &inst) != VK_SUCCESS) {
        app.apiVersion = VK_API_VERSION_1_1;
        vk_check(vkCreateInstance(&ci, nullptr, &inst), "vkCreateInstance failed");
    }
    return inst;
}

} // namespace

struct VulkanContext::Impl {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical_device = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue compute_queue = VK_NULL_HANDLE;
    uint32_t queue_family_index = 0;
    float timestamp_period_ns = 0.0f;
    bool timestamps_supported = false;
    VkCommandPool cmd_pool = VK_NULL_HANDLE;
};

struct VulkanFrameInterpolator::TextureHandle::Impl {
    VkDevice device = VK_NULL_HANDLE;
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkFormat format = VK_FORMAT_R8G8B8A8_UNORM;
    uint32_t width = 0;
    uint32_t height = 0;

    ~Impl() {
        if (device != VK_NULL_HANDLE) {
            if (view != VK_NULL_HANDLE) vkDestroyImageView(device, view, nullptr);
            if (image != VK_NULL_HANDLE) vkDestroyImage(device, image, nullptr);
            if (memory != VK_NULL_HANDLE) vkFreeMemory(device, memory, nullptr);
        }
    }
};

std::vector<VulkanAdapterCandidate> enumerate_vulkan_adapters() {
    std::vector<VulkanAdapterCandidate> out;
    VkInstance inst = VK_NULL_HANDLE;
    try {
        inst = create_headless_vk_instance();
    } catch (...) {
        return out;
    }

    uint32_t count = 0;
    if (vkEnumeratePhysicalDevices(inst, &count, nullptr) == VK_SUCCESS && count > 0) {
        std::vector<VkPhysicalDevice> devs(count);
        if (vkEnumeratePhysicalDevices(inst, &count, devs.data()) == VK_SUCCESS) {
            for (uint32_t i = 0; i < count; ++i) {
                VkPhysicalDeviceProperties props{};
                vkGetPhysicalDeviceProperties(devs[i], &props);
                VulkanAdapterCandidate c{};
                c.index = static_cast<int>(i);
                c.name = props.deviceName;
                c.vendor_id = props.vendorID;
                c.device_id = props.deviceID;
                c.vendor = vk_vendor_name(props.vendorID, c.name);
                c.dedicated_vram_mb = compute_device_local_mb(devs[i]);
                c.is_software = is_software_vk_device(props);
                c.is_uma = (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU);
                out.push_back(std::move(c));
            }
        }
    }
    vkDestroyInstance(inst, nullptr);
    return out;
}

VulkanContext::VulkanContext(
    bool force_software,
    int adapter_index,
    const std::string& adapter_filter)
    : impl_(std::make_unique<Impl>()) {
    const bool explicit_adapter = (adapter_index >= 0) || !adapter_filter.empty();
    if (!force_software && !explicit_adapter) {
        const char* env_sw = std::getenv("OFG_FORCE_SOFTWARE");
        const char* env_warp = std::getenv("OFG_FORCE_WARP");
        if ((env_sw && env_sw[0] == '1') || (env_warp && env_warp[0] == '1')) {
            force_software = true;
        }
    }

    impl_->instance = create_headless_vk_instance();

    uint32_t count = 0;
    vk_check(vkEnumeratePhysicalDevices(impl_->instance, &count, nullptr), "vkEnumeratePhysicalDevices failed");
    if (count == 0) {
        vkDestroyInstance(impl_->instance, nullptr);
        impl_->instance = VK_NULL_HANDLE;
        throw std::runtime_error("No Vulkan physical devices found.");
    }
    std::vector<VkPhysicalDevice> devs(count);
    vk_check(vkEnumeratePhysicalDevices(impl_->instance, &count, devs.data()), "vkEnumeratePhysicalDevices failed");

    auto find_compute_qfam = [](VkPhysicalDevice pd, uint32_t& out_qfam, uint32_t& out_ts_bits) -> bool {
        uint32_t qcount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qcount, nullptr);
        std::vector<VkQueueFamilyProperties> qps(qcount);
        vkGetPhysicalDeviceQueueFamilyProperties(pd, &qcount, qps.data());
        for (uint32_t qi = 0; qi < qcount; ++qi) {
            if ((qps[qi].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0u) {
                out_qfam = qi;
                out_ts_bits = qps[qi].timestampValidBits;
                return true;
            }
        }
        return false;
    };

    int chosen_idx = -1;
    uint32_t chosen_qfam = 0;
    uint32_t chosen_ts_bits = 0;

    if (adapter_index >= 0) {
        if (static_cast<uint32_t>(adapter_index) >= count ||
            !find_compute_qfam(devs[static_cast<size_t>(adapter_index)], chosen_qfam, chosen_ts_bits)) {
            vkDestroyInstance(impl_->instance, nullptr);
            impl_->instance = VK_NULL_HANDLE;
            throw std::runtime_error("Requested Vulkan adapter index not found: " + std::to_string(adapter_index));
        }
        chosen_idx = adapter_index;
    } else if (!adapter_filter.empty()) {
        const std::string needle = str_to_lower(adapter_filter);
        for (uint32_t i = 0; i < count; ++i) {
            VkPhysicalDeviceProperties props{};
            vkGetPhysicalDeviceProperties(devs[i], &props);
            if (str_to_lower(props.deviceName).find(needle) != std::string::npos &&
                find_compute_qfam(devs[i], chosen_qfam, chosen_ts_bits)) {
                chosen_idx = static_cast<int>(i);
                break;
            }
        }
        if (chosen_idx < 0) {
            vkDestroyInstance(impl_->instance, nullptr);
            impl_->instance = VK_NULL_HANDLE;
            throw std::runtime_error("No Vulkan adapter matched filter: " + adapter_filter);
        }
    } else if (force_software) {
        for (uint32_t i = 0; i < count; ++i) {
            VkPhysicalDeviceProperties props{};
            vkGetPhysicalDeviceProperties(devs[i], &props);
            if (is_software_vk_device(props) && find_compute_qfam(devs[i], chosen_qfam, chosen_ts_bits)) {
                chosen_idx = static_cast<int>(i);
                break;
            }
        }
        if (chosen_idx < 0) {
            vkDestroyInstance(impl_->instance, nullptr);
            impl_->instance = VK_NULL_HANDLE;
            throw std::runtime_error("Software Vulkan driver (Lavapipe/llvmpipe) not available.");
        }
    } else {
        int best_score = -1;
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t qf = 0, tsb = 0;
            if (!find_compute_qfam(devs[i], qf, tsb)) continue;
            VkPhysicalDeviceProperties props{};
            vkGetPhysicalDeviceProperties(devs[i], &props);
            int score = 0;
            if (is_software_vk_device(props)) score = 1;
            else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) score = 100;
            else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) score = 50;
            else score = 10;
            if (score > best_score) {
                best_score = score;
                chosen_idx = static_cast<int>(i);
                chosen_qfam = qf;
                chosen_ts_bits = tsb;
            }
        }
        if (chosen_idx < 0) {
            vkDestroyInstance(impl_->instance, nullptr);
            impl_->instance = VK_NULL_HANDLE;
            throw std::runtime_error("No Vulkan compute-capable adapter found.");
        }
    }

    impl_->physical_device = devs[static_cast<size_t>(chosen_idx)];
    impl_->queue_family_index = chosen_qfam;

    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(impl_->physical_device, &props);
    impl_->timestamp_period_ns = props.limits.timestampPeriod;
    impl_->timestamps_supported = (chosen_ts_bits > 0 && props.limits.timestampPeriod > 0.0f);

    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci{};
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = chosen_qfam;
    qci.queueCount = 1;
    qci.pQueuePriorities = &qprio;

    VkDeviceCreateInfo dci{};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;

    // The r8 / r16f / rg16f storage images need this optional feature.
    VkPhysicalDeviceFeatures supported{};
    vkGetPhysicalDeviceFeatures(impl_->physical_device, &supported);
    if (!supported.shaderStorageImageExtendedFormats) {
        vkDestroyInstance(impl_->instance, nullptr);
        impl_->instance = VK_NULL_HANDLE;
        throw std::runtime_error(std::string("Vulkan adapter lacks shaderStorageImageExtendedFormats: ") + props.deviceName);
    }
    VkPhysicalDeviceFeatures enabled{};
    enabled.shaderStorageImageExtendedFormats = VK_TRUE;
    dci.pEnabledFeatures = &enabled;

    vk_check(vkCreateDevice(impl_->physical_device, &dci, nullptr, &impl_->device), "vkCreateDevice failed");
    vkGetDeviceQueue(impl_->device, chosen_qfam, 0, &impl_->compute_queue);

    VkCommandPoolCreateInfo cpci{};
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.queueFamilyIndex = chosen_qfam;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    vk_check(vkCreateCommandPool(impl_->device, &cpci, nullptr, &impl_->cmd_pool), "vkCreateCommandPool failed");

    info_.name = props.deviceName;
    info_.vendor_id = props.vendorID;
    info_.device_id = props.deviceID;
    info_.vendor = vk_vendor_name(props.vendorID, info_.name);
    info_.adapter_index = chosen_idx;
    info_.dedicated_vram_mb = compute_device_local_mb(impl_->physical_device);
    info_.is_software = is_software_vk_device(props);
    info_.is_uma = (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU);
    info_.api_version = props.apiVersion;
}

VulkanContext::~VulkanContext() {
    if (impl_) {
        if (impl_->device != VK_NULL_HANDLE) {
            vkDeviceWaitIdle(impl_->device);
            if (impl_->cmd_pool != VK_NULL_HANDLE) {
                vkDestroyCommandPool(impl_->device, impl_->cmd_pool, nullptr);
            }
            vkDestroyDevice(impl_->device, nullptr);
        }
        if (impl_->instance != VK_NULL_HANDLE) {
            vkDestroyInstance(impl_->instance, nullptr);
        }
    }
}

struct VulkanFrameInterpolator::Impl {
    VulkanContext::Impl* ctx = nullptr;
    VkSampler linear_clamp = VK_NULL_HANDLE;
    VkDescriptorPool desc_pool = VK_NULL_HANDLE;
    VkQueryPool ts_pool = VK_NULL_HANDLE;

    struct PipelineObj {
        VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
        VkPipelineLayout layout = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
    };

    PipelineObj pipe_luma_half;
    PipelineObj pipe_downsample_2x;
    PipelineObj pipe_scene_cut;
    PipelineObj pipe_flow_level;
    PipelineObj pipe_flow_level_balanced;
    PipelineObj pipe_flow_median;
    PipelineObj pipe_disocclusion;
    PipelineObj pipe_motion_cells;
    PipelineObj pipe_motion_regions;
    PipelineObj pipe_hud_mask;
    PipelineObj pipe_hud_dilate;
    PipelineObj pipe_warp_composite;
    PipelineObj pipe_fps_overlay;

    TextureHandle ring[3];
    TextureHandle luma_pyr[2][4];
    TextureHandle flow_l3;
    TextureHandle flow_l2;
    TextureHandle flow_l1;
    TextureHandle flow_final;
    TextureHandle occ_conf;
    TextureHandle flow_final_8;
    TextureHandle occ_conf_8;
    TextureHandle motion_cells;    // per 16x16 px: the motion and how bad it is
    TextureHandle motion_regions;  // where to mix both frames, and the motion around such areas
    TextureHandle hud_seed;
    TextureHandle hud_mask;
    TextureHandle hud_edges;  // running average of luma gradients, packed into 32 bits
    TextureHandle dummy_flow;

    VkBuffer cut_flag_buf = VK_NULL_HANDLE;
    VkDeviceMemory cut_flag_mem = VK_NULL_HANDLE;

    void destroy_pipe(PipelineObj& p) {
        if (p.pipeline != VK_NULL_HANDLE) vkDestroyPipeline(ctx->device, p.pipeline, nullptr);
        if (p.layout != VK_NULL_HANDLE) vkDestroyPipelineLayout(ctx->device, p.layout, nullptr);
        if (p.dsl != VK_NULL_HANDLE) vkDestroyDescriptorSetLayout(ctx->device, p.dsl, nullptr);
        p = {};
    }

    ~Impl() {
        if (ctx && ctx->device != VK_NULL_HANDLE) {
            vkDeviceWaitIdle(ctx->device);
            destroy_pipe(pipe_luma_half);
            destroy_pipe(pipe_downsample_2x);
            destroy_pipe(pipe_scene_cut);
            destroy_pipe(pipe_flow_level);
            destroy_pipe(pipe_flow_level_balanced);
            destroy_pipe(pipe_flow_median);
            destroy_pipe(pipe_disocclusion);
            destroy_pipe(pipe_motion_cells);
            destroy_pipe(pipe_motion_regions);
            destroy_pipe(pipe_hud_mask);
            destroy_pipe(pipe_hud_dilate);
            destroy_pipe(pipe_warp_composite);
            destroy_pipe(pipe_fps_overlay);
            if (cut_flag_buf != VK_NULL_HANDLE) vkDestroyBuffer(ctx->device, cut_flag_buf, nullptr);
            if (cut_flag_mem != VK_NULL_HANDLE) vkFreeMemory(ctx->device, cut_flag_mem, nullptr);
            if (ts_pool != VK_NULL_HANDLE) vkDestroyQueryPool(ctx->device, ts_pool, nullptr);
            if (desc_pool != VK_NULL_HANDLE) vkDestroyDescriptorPool(ctx->device, desc_pool, nullptr);
            if (linear_clamp != VK_NULL_HANDLE) vkDestroySampler(ctx->device, linear_clamp, nullptr);
        }
    }

    PipelineObj build_pipe(
        const std::string& shader_dir,
        const char* spv_name,
        const std::vector<VkDescriptorType>& bindings,
        uint32_t push_bytes) {
        PipelineObj p{};
        std::vector<VkDescriptorSetLayoutBinding> dslb(bindings.size());
        for (size_t i = 0; i < bindings.size(); ++i) {
            dslb[i].binding = static_cast<uint32_t>(i);
            dslb[i].descriptorType = bindings[i];
            dslb[i].descriptorCount = 1;
            dslb[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        }
        VkDescriptorSetLayoutCreateInfo dsl_ci{};
        dsl_ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        dsl_ci.bindingCount = static_cast<uint32_t>(dslb.size());
        dsl_ci.pBindings = dslb.data();
        vk_check(vkCreateDescriptorSetLayout(ctx->device, &dsl_ci, nullptr, &p.dsl), "vkCreateDescriptorSetLayout failed");

        VkPushConstantRange pcr{};
        pcr.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        pcr.offset = 0;
        pcr.size = push_bytes;

        VkPipelineLayoutCreateInfo pl_ci{};
        pl_ci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        pl_ci.setLayoutCount = 1;
        pl_ci.pSetLayouts = &p.dsl;
        pl_ci.pushConstantRangeCount = 1;
        pl_ci.pPushConstantRanges = &pcr;
        vk_check(vkCreatePipelineLayout(ctx->device, &pl_ci, nullptr, &p.layout), "vkCreatePipelineLayout failed");

        const auto spv_path = resolve_spv_path(shader_dir, spv_name);
        const auto words = read_spv_words(spv_path);
        VkShaderModuleCreateInfo sm_ci{};
        sm_ci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        sm_ci.codeSize = words.size() * sizeof(uint32_t);
        sm_ci.pCode = words.data();
        VkShaderModule mod = VK_NULL_HANDLE;
        vk_check(vkCreateShaderModule(ctx->device, &sm_ci, nullptr, &mod), "vkCreateShaderModule failed");

        VkComputePipelineCreateInfo cp_ci{};
        cp_ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        cp_ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cp_ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cp_ci.stage.module = mod;
        cp_ci.stage.pName = "main";
        cp_ci.layout = p.layout;
        VkResult prc = vkCreateComputePipelines(ctx->device, VK_NULL_HANDLE, 1, &cp_ci, nullptr, &p.pipeline);
        vkDestroyShaderModule(ctx->device, mod, nullptr);
        vk_check(prc, "vkCreateComputePipelines failed");
        return p;
    }

    TextureHandle create_tex(uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage) const {
        TextureHandle th{};
        th.impl = std::make_shared<TextureHandle::Impl>();
        th.impl->device = ctx->device;
        th.impl->format = fmt;
        th.impl->width = std::max(1u, w);
        th.impl->height = std::max(1u, h);

        VkImageCreateInfo ici{};
        ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = fmt;
        ici.extent = {th.impl->width, th.impl->height, 1};
        ici.mipLevels = 1;
        ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = usage;
        ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        vk_check(vkCreateImage(ctx->device, &ici, nullptr, &th.impl->image), "vkCreateImage failed");

        VkMemoryRequirements req{};
        vkGetImageMemoryRequirements(ctx->device, th.impl->image, &req);
        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = find_memory_type(ctx->physical_device, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        vk_check(vkAllocateMemory(ctx->device, &mai, nullptr, &th.impl->memory), "vkAllocateMemory(image) failed");
        vk_check(vkBindImageMemory(ctx->device, th.impl->image, th.impl->memory, 0), "vkBindImageMemory failed");

        VkImageViewCreateInfo vci{};
        vci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        vci.image = th.impl->image;
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = fmt;
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vk_check(vkCreateImageView(ctx->device, &vci, nullptr, &th.impl->view), "vkCreateImageView failed");
        return th;
    }

    void create_staging_buf(VkDeviceSize bytes, VkBufferUsageFlags usage, VkBuffer& out_buf, VkDeviceMemory& out_mem) const {
        VkBufferCreateInfo bci{};
        bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bci.size = bytes;
        bci.usage = usage;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        vk_check(vkCreateBuffer(ctx->device, &bci, nullptr, &out_buf), "vkCreateBuffer(staging) failed");

        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(ctx->device, out_buf, &req);
        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = find_memory_type(
            ctx->physical_device,
            req.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        vk_check(vkAllocateMemory(ctx->device, &mai, nullptr, &out_mem), "vkAllocateMemory(staging) failed");
        vk_check(vkBindBufferMemory(ctx->device, out_buf, out_mem, 0), "vkBindBufferMemory(staging) failed");
    }

    VkCommandBuffer begin_cmd() const {
        VkCommandBufferAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        ai.commandPool = ctx->cmd_pool;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        vk_check(vkAllocateCommandBuffers(ctx->device, &ai, &cmd), "vkAllocateCommandBuffers failed");

        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vk_check(vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer failed");
        return cmd;
    }

    void submit_and_wait(VkCommandBuffer cmd) const {
        vk_check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer failed");
        VkSubmitInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        vk_check(vkQueueSubmit(ctx->compute_queue, 1, &si, VK_NULL_HANDLE), "vkQueueSubmit failed");
        vk_check(vkQueueWaitIdle(ctx->compute_queue), "vkQueueWaitIdle failed");
        vkFreeCommandBuffers(ctx->device, ctx->cmd_pool, 1, &cmd);
    }

    void transition(VkCommandBuffer cmd, const TextureHandle& th, VkImageLayout target_layout) const {
        if (!th.impl || th.impl->layout == target_layout) {
            // Even when layout stays GENERAL (e.g. write -> write/read), insert memory barrier
            if (th.impl && th.impl->layout == VK_IMAGE_LAYOUT_GENERAL) {
                VkMemoryBarrier mb{};
                mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
                mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
                mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
                vkCmdPipelineBarrier(
                    cmd,
                    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                    0, 1, &mb, 0, nullptr, 0, nullptr);
            }
            return;
        }
        VkImageMemoryBarrier b{};
        b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b.oldLayout = th.impl->layout;
        b.newLayout = target_layout;
        b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = th.impl->image;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;

        vkCmdPipelineBarrier(
            cmd,
            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            0, 0, nullptr, 0, nullptr, 1, &b);
        th.impl->layout = target_layout;
    }

    struct DescEntry {
        bool is_buffer = false;
        TextureHandle tex;
        VkImageLayout expected_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        VkBuffer buf = VK_NULL_HANDLE;
        VkDeviceSize buf_range = VK_WHOLE_SIZE;
    };

    void bind_and_dispatch(
        VkCommandBuffer cmd,
        const PipelineObj& p,
        const std::vector<DescEntry>& entries,
        const void* push_data,
        uint32_t push_bytes,
        uint32_t gx,
        uint32_t gy) {
        VkDescriptorSetAllocateInfo ds_ai{};
        ds_ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        ds_ai.descriptorPool = desc_pool;
        ds_ai.descriptorSetCount = 1;
        ds_ai.pSetLayouts = &p.dsl;
        VkDescriptorSet ds = VK_NULL_HANDLE;
        vk_check(vkAllocateDescriptorSets(ctx->device, &ds_ai, &ds), "vkAllocateDescriptorSets failed");

        std::vector<VkDescriptorImageInfo> img_infos(entries.size());
        std::vector<VkDescriptorBufferInfo> buf_infos(entries.size());
        std::vector<VkWriteDescriptorSet> writes(entries.size());
        for (size_t i = 0; i < entries.size(); ++i) {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = ds;
            writes[i].dstBinding = static_cast<uint32_t>(i);
            writes[i].descriptorCount = 1;
            if (entries[i].is_buffer) {
                buf_infos[i].buffer = entries[i].buf;
                buf_infos[i].offset = 0;
                buf_infos[i].range = entries[i].buf_range;
                writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                writes[i].pBufferInfo = &buf_infos[i];
            } else {
                const bool is_storage = (entries[i].expected_layout == VK_IMAGE_LAYOUT_GENERAL);
                img_infos[i].sampler = is_storage ? VK_NULL_HANDLE : linear_clamp;
                img_infos[i].imageView = entries[i].tex.impl->view;
                img_infos[i].imageLayout = entries[i].expected_layout;
                writes[i].descriptorType = is_storage
                    ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                    : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                writes[i].pImageInfo = &img_infos[i];
            }
        }
        vkUpdateDescriptorSets(ctx->device, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);

        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p.layout, 0, 1, &ds, 0, nullptr);
        vkCmdPushConstants(cmd, p.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, push_bytes, push_data);
        vkCmdDispatch(cmd, gx, gy, 1);
    }

    FrameParamsCB make_cb(
        uint32_t full_w,
        uint32_t full_h,
        uint32_t src_w,
        uint32_t src_h,
        uint32_t dst_w,
        uint32_t dst_h,
        uint32_t lvl,
        float alpha,
        const ShaderParamsConfig& cfg,
        QualityPreset active_quality) const {
        FrameParamsCB cb{};
        cb.full_size[0] = full_w;
        cb.full_size[1] = full_h;
        cb.src_level_size[0] = src_w;
        cb.src_level_size[1] = src_h;
        cb.dst_level_size[0] = dst_w;
        cb.dst_level_size[1] = dst_h;
        cb.pyramid_level = lvl;
        cb.alpha = alpha;
        cb.cut_mad_thresh = cfg.cut_mad_thresh;
        cb.occ_thresh = cfg.occ_thresh;
        cb.hud_diff_thresh = cfg.hud_diff_thresh;
        cb.hud_edge_thresh = cfg.hud_edge_thresh;
        cb.cut_hist_thresh = cfg.cut_hist_thresh;
        cb.quality_mode = (active_quality == QualityPreset::Performance)
            ? 2u
            : ((active_quality == QualityPreset::Balanced) ? 1u : 0u);
        cb.flow_to_luma_scale = (active_quality == QualityPreset::Performance) ? 0.125f : 0.25f;
        return cb;
    }
};

VulkanFrameInterpolator::VulkanFrameInterpolator(
    VulkanContext& ctx,
    const ShaderParamsConfig& shader_cfg,
    const std::string& shader_dir,
    BackendKind requested_backend,
    QualityPreset requested_quality)
    : impl_(std::make_unique<Impl>()),
      cfg_(shader_cfg),
      requested_backend_(requested_backend),
      requested_quality_(requested_quality) {
    impl_->ctx = ctx.impl();

    VkSamplerCreateInfo sci{};
    sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sci.magFilter = VK_FILTER_LINEAR;
    sci.minFilter = VK_FILTER_LINEAR;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.maxLod = VK_LOD_CLAMP_NONE;
    vk_check(vkCreateSampler(impl_->ctx->device, &sci, nullptr, &impl_->linear_clamp), "vkCreateSampler failed");

    VkDescriptorPoolSize pool_sizes[] = {
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 256},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 128},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 64},
    };
    VkDescriptorPoolCreateInfo dpci{};
    dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.maxSets = 128;
    dpci.poolSizeCount = 3;
    dpci.pPoolSizes = pool_sizes;
    vk_check(vkCreateDescriptorPool(impl_->ctx->device, &dpci, nullptr, &impl_->desc_pool), "vkCreateDescriptorPool failed");

    if (impl_->ctx->timestamps_supported) {
        VkQueryPoolCreateInfo qpci{};
        qpci.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
        qpci.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qpci.queryCount = 7;
        vk_check(vkCreateQueryPool(impl_->ctx->device, &qpci, nullptr, &impl_->ts_pool), "vkCreateQueryPool failed");
    }

    const auto S = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    const auto I = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    const auto B = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    impl_->pipe_luma_half = impl_->build_pipe(shader_dir, "luma_half.spv", {S, I}, sizeof(FrameParamsCB));
    impl_->pipe_downsample_2x = impl_->build_pipe(shader_dir, "downsample_2x.spv", {S, I}, sizeof(FrameParamsCB));
    impl_->pipe_scene_cut = impl_->build_pipe(shader_dir, "scene_cut.spv", {S, S, B}, sizeof(FrameParamsCB));
    impl_->pipe_flow_level = impl_->build_pipe(shader_dir, "flow_level.spv", {S, S, S, I, S}, sizeof(FrameParamsCB));
    impl_->pipe_flow_level_balanced = impl_->build_pipe(shader_dir, "flow_level_balanced.spv", {S, S, S, I, S}, sizeof(FrameParamsCB));
    impl_->pipe_flow_median = impl_->build_pipe(shader_dir, "flow_median.spv", {S, I}, sizeof(FrameParamsCB));
    impl_->pipe_disocclusion = impl_->build_pipe(shader_dir, "disocclusion.spv", {S, S, S, I}, sizeof(FrameParamsCB));
    impl_->pipe_motion_cells = impl_->build_pipe(shader_dir, "motion_cells.spv", {S, S, S, I}, sizeof(FrameParamsCB));
    impl_->pipe_motion_regions = impl_->build_pipe(shader_dir, "motion_regions.spv", {S, S, S, I}, sizeof(FrameParamsCB));
    impl_->pipe_hud_mask = impl_->build_pipe(shader_dir, "hud_mask.spv", {S, S, S, S, I, I}, sizeof(FrameParamsCB));
    impl_->pipe_hud_dilate = impl_->build_pipe(shader_dir, "hud_dilate.spv", {S, S, S, S, I}, sizeof(FrameParamsCB));
    impl_->pipe_warp_composite = impl_->build_pipe(shader_dir, "warp_composite.spv", {S, S, S, S, S, B, I, S}, sizeof(FrameParamsCB));
    impl_->pipe_fps_overlay = impl_->build_pipe(shader_dir, "fps_overlay.spv", {I}, sizeof(FpsOverlayCB));

    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = sizeof(uint32_t);
    bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    vk_check(vkCreateBuffer(impl_->ctx->device, &bci, nullptr, &impl_->cut_flag_buf), "vkCreateBuffer(cut_flag) failed");

    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(impl_->ctx->device, impl_->cut_flag_buf, &req);
    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = find_memory_type(impl_->ctx->physical_device, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    vk_check(vkAllocateMemory(impl_->ctx->device, &mai, nullptr, &impl_->cut_flag_mem), "vkAllocateMemory(cut_flag) failed");
    vk_check(vkBindBufferMemory(impl_->ctx->device, impl_->cut_flag_buf, impl_->cut_flag_mem, 0), "vkBindBufferMemory(cut_flag) failed");

    impl_->dummy_flow = impl_->create_tex(1, 1, VK_FORMAT_R16G16_SFLOAT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    VkCommandBuffer cmd = impl_->begin_cmd();
    impl_->transition(cmd, impl_->dummy_flow, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkClearColorValue zero{};
    VkImageSubresourceRange rng{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cmd, impl_->dummy_flow.impl->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &rng);
    impl_->transition(cmd, impl_->dummy_flow, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    vkCmdFillBuffer(cmd, impl_->cut_flag_buf, 0, sizeof(uint32_t), 0u);
    impl_->submit_and_wait(cmd);
}

VulkanFrameInterpolator::~VulkanFrameInterpolator() = default;

void VulkanFrameInterpolator::initialize(uint32_t width, uint32_t height) {
    vkDeviceWaitIdle(impl_->ctx->device);
    width_ = width;
    height_ = height;
    frame_count_ = 0;
    last_timings_ = {};

    for (auto& r : impl_->ring) {
        r = impl_->create_tex(width, height, VK_FORMAT_R8G8B8A8_UNORM,
            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
    }
    uint32_t lw = div_ceil_2(width);
    uint32_t lh = div_ceil_2(height);
    for (int lvl = 0; lvl < 4; ++lvl) {
        impl_->luma_pyr[0][lvl] = impl_->create_tex(lw, lh, VK_FORMAT_R16G16_SFLOAT, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        impl_->luma_pyr[1][lvl] = impl_->create_tex(lw, lh, VK_FORMAT_R16G16_SFLOAT, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        lw = div_ceil_2(lw);
        lh = div_ceil_2(lh);
    }

    impl_->flow_l3 = impl_->create_tex(impl_->luma_pyr[0][3].impl->width, impl_->luma_pyr[0][3].impl->height, VK_FORMAT_R16G16_SFLOAT, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
    impl_->flow_l2 = impl_->create_tex(impl_->luma_pyr[0][2].impl->width, impl_->luma_pyr[0][2].impl->height, VK_FORMAT_R16G16_SFLOAT, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
    impl_->flow_l1 = impl_->create_tex(impl_->luma_pyr[0][1].impl->width, impl_->luma_pyr[0][1].impl->height, VK_FORMAT_R16G16_SFLOAT, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
    impl_->flow_final = impl_->create_tex(impl_->luma_pyr[0][1].impl->width, impl_->luma_pyr[0][1].impl->height, VK_FORMAT_R16G16_SFLOAT, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    impl_->occ_conf = impl_->create_tex(impl_->luma_pyr[0][1].impl->width, impl_->luma_pyr[0][1].impl->height, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
    impl_->flow_final_8 = impl_->create_tex(impl_->luma_pyr[0][2].impl->width, impl_->luma_pyr[0][2].impl->height, VK_FORMAT_R16G16_SFLOAT, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    impl_->occ_conf_8 = impl_->create_tex(impl_->luma_pyr[0][2].impl->width, impl_->luma_pyr[0][2].impl->height, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
    impl_->motion_cells = impl_->create_tex((width + 15u) / 16u, (height + 15u) / 16u, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
    impl_->motion_regions = impl_->create_tex((width + 15u) / 16u, (height + 15u) / 16u, VK_FORMAT_R16G16B16A16_SFLOAT, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
    impl_->hud_seed = impl_->create_tex(width, height, VK_FORMAT_R8_UNORM, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
    impl_->hud_edges = impl_->create_tex(width, height, VK_FORMAT_R32_UINT, VK_IMAGE_USAGE_STORAGE_BIT);
    impl_->hud_mask = impl_->create_tex(width, height, VK_FORMAT_R8_UNORM, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);

    active_backend_ = BackendKind::Vulkan;
    if (requested_quality_ != QualityPreset::Auto) {
        active_quality_ = requested_quality_;
    } else {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(impl_->ctx->physical_device, &props);
        const bool is_sw = is_software_vk_device(props);
        const bool is_uma = (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU);
        const uint64_t vram_mb = compute_device_local_mb(impl_->ctx->physical_device);
        if (is_sw) {
            active_quality_ = QualityPreset::Quality;
        } else if (is_uma && static_cast<uint64_t>(width) * height > 1920ULL * 1080ULL) {
            active_quality_ = QualityPreset::Performance;
        } else if (is_uma || vram_mb <= 2048ULL) {
            active_quality_ = QualityPreset::Balanced;
        } else {
            active_quality_ = QualityPreset::Quality;
        }
    }

    VkCommandBuffer cmd = impl_->begin_cmd();
    vkCmdFillBuffer(cmd, impl_->cut_flag_buf, 0, sizeof(uint32_t), 0u);
    impl_->submit_and_wait(cmd);
}

void VulkanFrameInterpolator::reset_temporal_state() {
    frame_count_ = 0;
    last_timings_ = {};
}

void VulkanFrameInterpolator::push_frame(const TextureHandle& input_tex) {
    if (!input_tex.impl || width_ == 0 || height_ == 0) return;

    if (frame_count_ > 0) {
        std::swap(impl_->ring[0], impl_->ring[1]);
        std::swap(impl_->ring[1], impl_->ring[2]);
        for (int lvl = 0; lvl < 4; ++lvl) {
            std::swap(impl_->luma_pyr[0][lvl], impl_->luma_pyr[1][lvl]);
        }
    }

    vkResetDescriptorPool(impl_->ctx->device, impl_->desc_pool, 0);
    VkCommandBuffer cmd = impl_->begin_cmd();

    const bool do_ts = profiling_enabled_ && (impl_->ts_pool != VK_NULL_HANDLE);
    if (do_ts) {
        vkCmdResetQueryPool(cmd, impl_->ts_pool, 0, 7);
        vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, impl_->ts_pool, 0);
    }

    impl_->transition(cmd, input_tex, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    impl_->transition(cmd, impl_->ring[2], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageCopy region{};
    region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.extent = {width_, height_, 1};
    vkCmdCopyImage(cmd,
        input_tex.impl->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        impl_->ring[2].impl->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        1, &region);
    impl_->transition(cmd, impl_->ring[2], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    if (do_ts) vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, impl_->ts_pool, 1);

    // Luma pyramid
    {
        auto& dst = impl_->luma_pyr[1][0];
        impl_->transition(cmd, dst, VK_IMAGE_LAYOUT_GENERAL);
        auto cb = impl_->make_cb(width_, height_, width_, height_, dst.impl->width, dst.impl->height, 0u, 0.5f, cfg_, active_quality_);
        impl_->bind_and_dispatch(cmd, impl_->pipe_luma_half,
            {{false, impl_->ring[2], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0},
             {false, dst, VK_IMAGE_LAYOUT_GENERAL, VK_NULL_HANDLE, 0}},
            &cb, sizeof(cb), (dst.impl->width + 15u) / 16u, (dst.impl->height + 15u) / 16u);
        impl_->transition(cmd, dst, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    for (int lvl = 1; lvl < 4; ++lvl) {
        auto& src = impl_->luma_pyr[1][lvl - 1];
        auto& dst = impl_->luma_pyr[1][lvl];
        impl_->transition(cmd, src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        impl_->transition(cmd, dst, VK_IMAGE_LAYOUT_GENERAL);
        auto cb = impl_->make_cb(width_, height_, src.impl->width, src.impl->height, dst.impl->width, dst.impl->height, static_cast<uint32_t>(lvl), 0.5f, cfg_, active_quality_);
        impl_->bind_and_dispatch(cmd, impl_->pipe_downsample_2x,
            {{false, src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0},
             {false, dst, VK_IMAGE_LAYOUT_GENERAL, VK_NULL_HANDLE, 0}},
            &cb, sizeof(cb), (dst.impl->width + 15u) / 16u, (dst.impl->height + 15u) / 16u);
        impl_->transition(cmd, dst, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }

    ++frame_count_;
    if (frame_count_ < 2) {
        impl_->submit_and_wait(cmd);
        return;
    }

    // Scene cut reduction
    {
        auto& p0 = impl_->luma_pyr[0][3];
        auto& p1 = impl_->luma_pyr[1][3];
        impl_->transition(cmd, p0, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        impl_->transition(cmd, p1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        auto cb = impl_->make_cb(width_, height_, p0.impl->width, p0.impl->height, p1.impl->width, p1.impl->height, 4u, 0.5f, cfg_, active_quality_);
        impl_->bind_and_dispatch(cmd, impl_->pipe_scene_cut,
            {{false, p0, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0},
             {false, p1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0},
             {true, {}, VK_IMAGE_LAYOUT_UNDEFINED, impl_->cut_flag_buf, sizeof(uint32_t)}},
            &cb, sizeof(cb), 1u, 1u);
    }
    if (do_ts) vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, impl_->ts_pool, 2);

    const bool perf_eighth = (active_quality_ == QualityPreset::Performance);
    TextureHandle& active_flow_in = perf_eighth ? impl_->flow_l2 : impl_->flow_l1;
    TextureHandle& active_flow_out = perf_eighth ? impl_->flow_final_8 : impl_->flow_final;
    TextureHandle& active_occ_out = perf_eighth ? impl_->occ_conf_8 : impl_->occ_conf;
    const int luma_occ_lvl = perf_eighth ? 2 : 1;

    // Not overwritten until the median below, so it still holds the last frame's motion.
    const TextureHandle& last_flow = (frame_count_ > 2) ? active_flow_out : impl_->dummy_flow;
    impl_->transition(cmd, last_flow, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

    auto run_flow_lvl = [&](int lvl, const TextureHandle& coarse, const TextureHandle& out_flow, const Impl::PipelineObj& pipe) {
        impl_->transition(cmd, impl_->luma_pyr[0][lvl], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        impl_->transition(cmd, impl_->luma_pyr[1][lvl], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        impl_->transition(cmd, coarse, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        impl_->transition(cmd, out_flow, VK_IMAGE_LAYOUT_GENERAL);
        auto cb = impl_->make_cb(width_, height_, out_flow.impl->width, out_flow.impl->height, out_flow.impl->width, out_flow.impl->height, static_cast<uint32_t>(lvl), 0.5f, cfg_, active_quality_);
        impl_->bind_and_dispatch(cmd, pipe,
            {{false, impl_->luma_pyr[0][lvl], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0},
             {false, impl_->luma_pyr[1][lvl], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0},
             {false, coarse, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0},
             {false, out_flow, VK_IMAGE_LAYOUT_GENERAL, VK_NULL_HANDLE, 0},
             {false, last_flow, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0}},
            &cb, sizeof(cb), (out_flow.impl->width + 15u) / 16u, (out_flow.impl->height + 15u) / 16u);
        impl_->transition(cmd, out_flow, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    };

    run_flow_lvl(3, impl_->dummy_flow, impl_->flow_l3, impl_->pipe_flow_level);
    run_flow_lvl(2, impl_->flow_l3, impl_->flow_l2, impl_->pipe_flow_level);
    if (!perf_eighth) {
        const auto& lvl1_pipe = (active_quality_ == QualityPreset::Balanced)
            ? impl_->pipe_flow_level_balanced
            : impl_->pipe_flow_level;
        run_flow_lvl(1, impl_->flow_l2, impl_->flow_l1, lvl1_pipe);
    }

    {
        impl_->transition(cmd, active_flow_in, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        impl_->transition(cmd, active_flow_out, VK_IMAGE_LAYOUT_GENERAL);
        auto cb = impl_->make_cb(width_, height_, active_flow_in.impl->width, active_flow_in.impl->height, active_flow_out.impl->width, active_flow_out.impl->height, static_cast<uint32_t>(luma_occ_lvl), 0.5f, cfg_, active_quality_);
        impl_->bind_and_dispatch(cmd, impl_->pipe_flow_median,
            {{false, active_flow_in, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0},
             {false, active_flow_out, VK_IMAGE_LAYOUT_GENERAL, VK_NULL_HANDLE, 0}},
            &cb, sizeof(cb), (active_flow_out.impl->width + 15u) / 16u, (active_flow_out.impl->height + 15u) / 16u);
        impl_->transition(cmd, active_flow_out, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    if (do_ts) vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, impl_->ts_pool, 3);

    // Pass 2: Disocclusion
    {
        impl_->transition(cmd, active_occ_out, VK_IMAGE_LAYOUT_GENERAL);
        auto cb = impl_->make_cb(width_, height_, active_flow_out.impl->width, active_flow_out.impl->height, active_occ_out.impl->width, active_occ_out.impl->height, static_cast<uint32_t>(luma_occ_lvl), 0.5f, cfg_, active_quality_);
        impl_->bind_and_dispatch(cmd, impl_->pipe_disocclusion,
            {{false, impl_->luma_pyr[0][luma_occ_lvl], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0},
             {false, impl_->luma_pyr[1][luma_occ_lvl], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0},
             {false, active_flow_out, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0},
             {false, active_occ_out, VK_IMAGE_LAYOUT_GENERAL, VK_NULL_HANDLE, 0}},
            &cb, sizeof(cb), (active_occ_out.impl->width + 15u) / 16u, (active_occ_out.impl->height + 15u) / 16u);
        impl_->transition(cmd, active_occ_out, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

        // Areas where the motion as a whole is noise
        const uint32_t cw = impl_->motion_cells.impl->width;
        const uint32_t ch = impl_->motion_cells.impl->height;
        auto cb_cells = impl_->make_cb(width_, height_, active_flow_out.impl->width, active_flow_out.impl->height, cw, ch, 0u, 0.5f, cfg_, active_quality_);
        impl_->transition(cmd, impl_->motion_cells, VK_IMAGE_LAYOUT_GENERAL);
        impl_->bind_and_dispatch(cmd, impl_->pipe_motion_cells,
            {{false, impl_->luma_pyr[0][luma_occ_lvl], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0},
             {false, impl_->luma_pyr[1][luma_occ_lvl], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0},
             {false, active_flow_out, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0},
             {false, impl_->motion_cells, VK_IMAGE_LAYOUT_GENERAL, VK_NULL_HANDLE, 0}},
            &cb_cells, sizeof(cb_cells), (cw + 7u) / 8u, (ch + 7u) / 8u);
        impl_->transition(cmd, impl_->motion_cells, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        impl_->transition(cmd, impl_->motion_regions, VK_IMAGE_LAYOUT_GENERAL);
        impl_->bind_and_dispatch(cmd, impl_->pipe_motion_regions,
            {{false, impl_->luma_pyr[0][luma_occ_lvl], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0},
             {false, impl_->luma_pyr[1][luma_occ_lvl], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0},
             {false, impl_->motion_cells, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0},
             {false, impl_->motion_regions, VK_IMAGE_LAYOUT_GENERAL, VK_NULL_HANDLE, 0}},
            &cb_cells, sizeof(cb_cells), (cw + 7u) / 8u, (ch + 7u) / 8u);
        impl_->transition(cmd, impl_->motion_regions, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    if (do_ts) vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, impl_->ts_pool, 4);

    // Pass 3: HUD mask + dilation
    {
        TextureHandle prev2 = (frame_count_ >= 3) ? impl_->ring[0] : impl_->ring[1];
        impl_->transition(cmd, prev2, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        impl_->transition(cmd, impl_->ring[1], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        impl_->transition(cmd, impl_->ring[2], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        impl_->transition(cmd, impl_->hud_seed, VK_IMAGE_LAYOUT_GENERAL);
        impl_->transition(cmd, impl_->hud_edges, VK_IMAGE_LAYOUT_GENERAL);
        // The level slot carries the frame count, capped for the edge average, which starts from the first frames and not from
        // zero, and above that running on.
        const uint32_t frames = static_cast<uint32_t>(std::min<uint64_t>(frame_count_, 255u) | ((frame_count_ & 4095u) << 8u));
        auto cb = impl_->make_cb(width_, height_, width_, height_, width_, height_, frames, 0.5f, cfg_, active_quality_);
        impl_->bind_and_dispatch(cmd, impl_->pipe_hud_mask,
            {{false, prev2, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0},
             {false, impl_->ring[1], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0},
             {false, impl_->ring[2], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0},
             {false, active_flow_out, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0},
             {false, impl_->hud_seed, VK_IMAGE_LAYOUT_GENERAL, VK_NULL_HANDLE, 0},
             {false, impl_->hud_edges, VK_IMAGE_LAYOUT_GENERAL, VK_NULL_HANDLE, 0}},
            &cb, sizeof(cb), (width_ + 15u) / 16u, (height_ + 15u) / 16u);

        impl_->transition(cmd, impl_->hud_seed, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        impl_->transition(cmd, impl_->hud_mask, VK_IMAGE_LAYOUT_GENERAL);
        impl_->bind_and_dispatch(cmd, impl_->pipe_hud_dilate,
            {{false, prev2, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0},
             {false, impl_->ring[1], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0},
             {false, impl_->ring[2], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0},
             {false, impl_->hud_seed, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0},
             {false, impl_->hud_mask, VK_IMAGE_LAYOUT_GENERAL, VK_NULL_HANDLE, 0}},
            &cb, sizeof(cb), (width_ + 15u) / 16u, (height_ + 15u) / 16u);
        impl_->transition(cmd, impl_->hud_mask, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    if (do_ts) vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, impl_->ts_pool, 5);

    impl_->submit_and_wait(cmd);

    if (do_ts) {
        uint64_t ts[6]{};
        if (vkGetQueryPoolResults(impl_->ctx->device, impl_->ts_pool, 0, 6, sizeof(ts), ts, sizeof(uint64_t),
                VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) == VK_SUCCESS) {
            const double scale_ms = static_cast<double>(impl_->ctx->timestamp_period_ns) / 1e6;
            last_timings_.copy_ms = (ts[1] > ts[0]) ? static_cast<double>(ts[1] - ts[0]) * scale_ms : 0.0;
            last_timings_.pass0_pyramid_cut_ms = (ts[2] > ts[1]) ? static_cast<double>(ts[2] - ts[1]) * scale_ms : 0.0;
            last_timings_.pass1_flow_ms = (ts[3] > ts[2]) ? static_cast<double>(ts[3] - ts[2]) * scale_ms : 0.0;
            last_timings_.pass2_disocclusion_ms = (ts[4] > ts[3]) ? static_cast<double>(ts[4] - ts[3]) * scale_ms : 0.0;
            last_timings_.pass3_hud_mask_ms = (ts[5] > ts[4]) ? static_cast<double>(ts[5] - ts[4]) * scale_ms : 0.0;
        }
    }
}

void VulkanFrameInterpolator::render_phase(float alpha, const TextureHandle& out_tex) {
    if (!out_tex.impl || frame_count_ == 0) return;

    vkResetDescriptorPool(impl_->ctx->device, impl_->desc_pool, 0);
    VkCommandBuffer cmd = impl_->begin_cmd();
    const bool do_ts = profiling_enabled_ && (frame_count_ >= 2) && (impl_->ts_pool != VK_NULL_HANDLE);
    if (do_ts) {
        vkCmdResetQueryPool(cmd, impl_->ts_pool, 5, 2);
        vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, impl_->ts_pool, 5);
    }

    const bool perf_eighth = (active_quality_ == QualityPreset::Performance);
    TextureHandle& active_flow = perf_eighth ? impl_->flow_final_8 : impl_->flow_final;
    TextureHandle& active_occ = perf_eighth ? impl_->occ_conf_8 : impl_->occ_conf;

    const float clamped_alpha = (frame_count_ < 2) ? 1.0f : std::clamp(alpha, 0.0f, 1.0f);
    TextureHandle prev_tex = (frame_count_ < 2) ? impl_->ring[2] : impl_->ring[1];

    impl_->transition(cmd, prev_tex, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    impl_->transition(cmd, impl_->ring[2], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    impl_->transition(cmd, active_flow, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    impl_->transition(cmd, active_occ, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    impl_->transition(cmd, impl_->motion_regions, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    impl_->transition(cmd, impl_->hud_mask, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    impl_->transition(cmd, out_tex, VK_IMAGE_LAYOUT_GENERAL);

    auto cb = impl_->make_cb(width_, height_, width_, height_, width_, height_, 0u, clamped_alpha, cfg_, active_quality_);
    impl_->bind_and_dispatch(cmd, impl_->pipe_warp_composite,
        {{false, prev_tex, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0},
         {false, impl_->ring[2], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0},
         {false, active_flow, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0},
         {false, active_occ, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0},
         {false, impl_->hud_mask, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0},
         {true, {}, VK_IMAGE_LAYOUT_UNDEFINED, impl_->cut_flag_buf, sizeof(uint32_t)},
         {false, out_tex, VK_IMAGE_LAYOUT_GENERAL, VK_NULL_HANDLE, 0},
         {false, impl_->motion_regions, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_NULL_HANDLE, 0}},
        &cb, sizeof(cb), (width_ + 15u) / 16u, (height_ + 15u) / 16u);

    if (do_ts) vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, impl_->ts_pool, 6);
    impl_->submit_and_wait(cmd);

    if (do_ts) {
        uint64_t ts[2]{};
        if (vkGetQueryPoolResults(impl_->ctx->device, impl_->ts_pool, 5, 2, sizeof(ts), ts, sizeof(uint64_t),
                VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) == VK_SUCCESS) {
            const double scale_ms = static_cast<double>(impl_->ctx->timestamp_period_ns) / 1e6;
            last_timings_.pass4_warp_ms = (ts[1] > ts[0]) ? static_cast<double>(ts[1] - ts[0]) * scale_ms : 0.0;
        }
    }
}

void VulkanFrameInterpolator::render_fps_overlay(const TextureHandle& out_tex, const std::string& text) {
    if (!out_tex.impl || text.empty() || width_ < 64 || height_ < 32) return;

    const uint32_t scale = (height_ >= 900) ? 2u : 1u;
    const uint32_t origin_x = (width_ >= 400) ? 14u : 6u;
    const uint32_t origin_y = (height_ >= 400) ? 14u : 6u;
    const uint32_t max_chars = std::min<uint32_t>(48u, static_cast<uint32_t>(text.size()));
    const uint32_t avail_w = (width_ > origin_x + 2u) ? (width_ - origin_x - 2u) : 16u;
    const uint32_t avail_h = (height_ > origin_y + 2u) ? (height_ - origin_y - 2u) : 12u;
    const uint32_t box_w = std::min<uint32_t>(avail_w, (max_chars * 5u + 9u) * scale);
    const uint32_t box_h = std::min<uint32_t>(avail_h, 12u * scale);

    FpsOverlayCB cb{};
    cb.target_size[0] = width_;
    cb.target_size[1] = height_;
    cb.box_origin[0] = origin_x;
    cb.box_origin[1] = origin_y;
    cb.box_size[0] = box_w;
    cb.box_size[1] = box_h;
    cb.char_count = max_chars;
    cb.scale = scale;
    for (uint32_t i = 0; i < max_chars; ++i) {
        cb.packed_chars[i >> 2u] |= (static_cast<uint32_t>(static_cast<uint8_t>(text[i])) << ((i & 3u) * 8u));
    }

    vkResetDescriptorPool(impl_->ctx->device, impl_->desc_pool, 0);
    VkCommandBuffer cmd = impl_->begin_cmd();
    impl_->transition(cmd, out_tex, VK_IMAGE_LAYOUT_GENERAL);
    impl_->bind_and_dispatch(cmd, impl_->pipe_fps_overlay,
        {{false, out_tex, VK_IMAGE_LAYOUT_GENERAL, VK_NULL_HANDLE, 0}},
        &cb, sizeof(cb), (box_w + 15u) / 16u, (box_h + 15u) / 16u);
    impl_->submit_and_wait(cmd);
}

VulkanFrameInterpolator::TextureHandle VulkanFrameInterpolator::create_input_texture(uint32_t width, uint32_t height) const {
    return impl_->create_tex(width, height, VK_FORMAT_R8G8B8A8_UNORM,
        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
}

VulkanFrameInterpolator::TextureHandle VulkanFrameInterpolator::create_output_texture(uint32_t width, uint32_t height) const {
    return impl_->create_tex(width, height, VK_FORMAT_R8G8B8A8_UNORM,
        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
}

void VulkanFrameInterpolator::upload_rgba8(
    const TextureHandle& tex, const std::vector<uint8_t>& pixels, uint32_t width, uint32_t height) const {
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(width) * height * 4u;
    if (pixels.size() < bytes) {
        throw std::runtime_error("upload_rgba8 buffer smaller than width*height*4");
    }
    VkBuffer stg = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    impl_->create_staging_buf(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, stg, mem);
    void* mapped = nullptr;
    vk_check(vkMapMemory(impl_->ctx->device, mem, 0, bytes, 0, &mapped), "vkMapMemory failed");
    std::memcpy(mapped, pixels.data(), bytes);
    vkUnmapMemory(impl_->ctx->device, mem);

    VkCommandBuffer cmd = impl_->begin_cmd();
    impl_->transition(cmd, tex, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {width, height, 1};
    vkCmdCopyBufferToImage(cmd, stg, tex.impl->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    impl_->transition(cmd, tex, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    impl_->submit_and_wait(cmd);

    vkDestroyBuffer(impl_->ctx->device, stg, nullptr);
    vkFreeMemory(impl_->ctx->device, mem, nullptr);
}

std::vector<uint8_t> VulkanFrameInterpolator::download_rgba8(const TextureHandle& tex, uint32_t width, uint32_t height) const {
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(width) * height * 4u;
    VkBuffer stg = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    impl_->create_staging_buf(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, stg, mem);

    VkCommandBuffer cmd = impl_->begin_cmd();
    impl_->transition(cmd, tex, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {width, height, 1};
    vkCmdCopyImageToBuffer(cmd, tex.impl->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, stg, 1, &region);
    impl_->submit_and_wait(cmd);

    void* mapped = nullptr;
    vk_check(vkMapMemory(impl_->ctx->device, mem, 0, bytes, 0, &mapped), "vkMapMemory failed");
    std::vector<uint8_t> out(bytes);
    std::memcpy(out.data(), mapped, bytes);
    vkUnmapMemory(impl_->ctx->device, mem);

    vkDestroyBuffer(impl_->ctx->device, stg, nullptr);
    vkFreeMemory(impl_->ctx->device, mem, nullptr);
    return out;
}

std::vector<float> VulkanFrameInterpolator::download_flow_rg32f(uint32_t* out_w, uint32_t* out_h) const {
    const bool perf_eighth = (active_quality_ == QualityPreset::Performance);
    const TextureHandle& src = perf_eighth ? impl_->flow_final_8 : impl_->flow_final;
    const uint32_t w = src.impl->width;
    const uint32_t h = src.impl->height;
    if (out_w) *out_w = w;
    if (out_h) *out_h = h;

    const VkDeviceSize bytes = static_cast<VkDeviceSize>(w) * h * 4u;
    VkBuffer stg = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    impl_->create_staging_buf(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, stg, mem);

    VkCommandBuffer cmd = impl_->begin_cmd();
    impl_->transition(cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {w, h, 1};
    vkCmdCopyImageToBuffer(cmd, src.impl->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, stg, 1, &region);
    impl_->submit_and_wait(cmd);

    void* mapped = nullptr;
    vk_check(vkMapMemory(impl_->ctx->device, mem, 0, bytes, 0, &mapped), "vkMapMemory failed");
    const auto* raw = static_cast<const uint16_t*>(mapped);
    std::vector<float> out(static_cast<size_t>(w) * h * 2u);
    for (size_t i = 0; i < static_cast<size_t>(w) * h * 2u; ++i) {
        out[i] = half_to_float(raw[i]);
    }
    vkUnmapMemory(impl_->ctx->device, mem);

    vkDestroyBuffer(impl_->ctx->device, stg, nullptr);
    vkFreeMemory(impl_->ctx->device, mem, nullptr);
    return out;
}

std::vector<uint8_t> VulkanFrameInterpolator::download_hud_mask_r8() const {
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(width_) * height_;
    VkBuffer stg = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    impl_->create_staging_buf(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, stg, mem);

    VkCommandBuffer cmd = impl_->begin_cmd();
    impl_->transition(cmd, impl_->hud_mask, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {width_, height_, 1};
    vkCmdCopyImageToBuffer(cmd, impl_->hud_mask.impl->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, stg, 1, &region);
    impl_->submit_and_wait(cmd);

    void* mapped = nullptr;
    vk_check(vkMapMemory(impl_->ctx->device, mem, 0, bytes, 0, &mapped), "vkMapMemory failed");
    std::vector<uint8_t> out(bytes);
    std::memcpy(out.data(), mapped, bytes);
    vkUnmapMemory(impl_->ctx->device, mem);

    vkDestroyBuffer(impl_->ctx->device, stg, nullptr);
    vkFreeMemory(impl_->ctx->device, mem, nullptr);
    return out;
}

uint32_t VulkanFrameInterpolator::read_cut_flag() const {
    VkBuffer stg = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    impl_->create_staging_buf(sizeof(uint32_t), VK_BUFFER_USAGE_TRANSFER_DST_BIT, stg, mem);

    VkCommandBuffer cmd = impl_->begin_cmd();
    VkBufferCopy region{0, 0, sizeof(uint32_t)};
    vkCmdCopyBuffer(cmd, impl_->cut_flag_buf, stg, 1, &region);
    impl_->submit_and_wait(cmd);

    void* mapped = nullptr;
    vk_check(vkMapMemory(impl_->ctx->device, mem, 0, sizeof(uint32_t), 0, &mapped), "vkMapMemory failed");
    uint32_t val = *static_cast<const uint32_t*>(mapped);
    vkUnmapMemory(impl_->ctx->device, mem);

    vkDestroyBuffer(impl_->ctx->device, stg, nullptr);
    vkFreeMemory(impl_->ctx->device, mem, nullptr);
    return val;
}

} // namespace ofg
