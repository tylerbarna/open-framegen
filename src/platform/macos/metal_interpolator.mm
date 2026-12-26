#include "platform/macos/metal_interpolator.h"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <mach-o/dyld.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace ofg {

namespace {

std::string str_to_lower(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

uint32_t div_ceil_2(uint32_t v) {
    return std::max(1u, (v + 1u) / 2u);
}

std::string infer_vendor(const std::string& name) {
    const std::string low = str_to_lower(name);
    if (low.find("apple") != std::string::npos) return "Apple";
    if (low.find("amd") != std::string::npos || low.find("radeon") != std::string::npos) return "AMD";
    if (low.find("intel") != std::string::npos) return "Intel";
    if (low.find("nvidia") != std::string::npos) return "NVIDIA";
    return "Metal GPU";
}

std::filesystem::path macos_exe_dir() {
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    if (size > 0) {
        std::string buf(size, '\0');
        if (_NSGetExecutablePath(buf.data(), &size) == 0) {
            std::error_code ec;
            auto can = std::filesystem::weakly_canonical(std::filesystem::path(buf.c_str()), ec);
            return (!ec && !can.empty()) ? can.parent_path() : std::filesystem::path(buf.c_str()).parent_path();
        }
    }
    return std::filesystem::current_path();
}

std::filesystem::path resolve_metal_shader_file(const std::string& explicit_dir) {
    std::vector<std::filesystem::path> candidates;
    if (!explicit_dir.empty()) {
        std::filesystem::path p(explicit_dir);
        candidates.push_back(p / "open_framegen.metal");
        candidates.push_back(p / "metal" / "open_framegen.metal");
    }
    const std::filesystem::path exe_dir = macos_exe_dir();
    candidates.push_back(exe_dir / "shaders" / "metal" / "open_framegen.metal");
    candidates.push_back(exe_dir / "shaders" / "open_framegen.metal");
    candidates.push_back(exe_dir.parent_path() / "Resources" / "shaders" / "metal" / "open_framegen.metal");
    candidates.push_back(exe_dir.parent_path() / "shaders" / "metal" / "open_framegen.metal");
    candidates.push_back(std::filesystem::current_path() / "shaders" / "metal" / "open_framegen.metal");
#ifdef OFG_METAL_SHADER_DIR_STR
    candidates.push_back(std::filesystem::path(OFG_METAL_SHADER_DIR_STR) / "open_framegen.metal");
#endif

    std::error_code ec;
    for (const auto& cand : candidates) {
        if (std::filesystem::exists(cand, ec) && std::filesystem::is_regular_file(cand, ec)) {
            return cand;
        }
    }
    throw std::runtime_error("Could not locate shaders/metal/open_framegen.metal");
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

std::shared_ptr<void> wrap_objc_obj(id obj) {
    if (!obj) return nullptr;
    void* retained = const_cast<void*>(CFBridgingRetain(obj));
    return std::shared_ptr<void>(retained, [](void* ptr) {
        if (ptr) {
            CFRelease(ptr);
        }
    });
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

} // namespace

std::vector<MetalAdapterCandidate> enumerate_metal_adapters() {
    std::vector<MetalAdapterCandidate> out;
    @autoreleasepool {
        NSArray<id<MTLDevice>>* devs = MTLCopyAllDevices();
        if (!devs || devs.count == 0) {
            id<MTLDevice> def = MTLCreateSystemDefaultDevice();
            if (def) {
                devs = @[def];
            }
        }
        for (NSUInteger i = 0; i < devs.count; ++i) {
            id<MTLDevice> d = devs[i];
            MetalAdapterCandidate c{};
            c.index = static_cast<int>(i);
            c.name = d.name ? std::string([d.name UTF8String]) : "Apple Metal Device";
            c.vendor = infer_vendor(c.name);
            c.recommended_vram_mb = static_cast<uint64_t>(d.recommendedMaxWorkingSetSize) / (1024ULL * 1024ULL);
            c.registry_id = d.registryID;
            c.is_uma = d.hasUnifiedMemory;
            c.is_low_power = d.isLowPower;
            c.is_headless = d.isHeadless;
            out.push_back(std::move(c));
        }
    }
    return out;
}

struct MetalContext::Impl {
    id<MTLDevice> device = nil;
    id<MTLCommandQueue> queue = nil;
};

MetalContext::MetalContext(int adapter_index, const std::string& adapter_filter)
    : impl_(std::make_unique<Impl>()) {
    @autoreleasepool {
        NSArray<id<MTLDevice>>* devs = MTLCopyAllDevices();
        if (!devs || devs.count == 0) {
            id<MTLDevice> def = MTLCreateSystemDefaultDevice();
            if (!def) {
                throw std::runtime_error("No Metal GPU device available on this macOS system.");
            }
            devs = @[def];
        }

        id<MTLDevice> chosen = nil;
        int chosen_idx = -1;
        if (adapter_index >= 0) {
            if (static_cast<NSUInteger>(adapter_index) >= devs.count) {
                throw std::runtime_error("Requested Metal adapter index not found: " + std::to_string(adapter_index));
            }
            chosen = devs[static_cast<NSUInteger>(adapter_index)];
            chosen_idx = adapter_index;
        } else if (!adapter_filter.empty()) {
            const std::string needle = str_to_lower(adapter_filter);
            for (NSUInteger i = 0; i < devs.count; ++i) {
                std::string nm = devs[i].name ? std::string([devs[i].name UTF8String]) : "";
                if (str_to_lower(nm).find(needle) != std::string::npos) {
                    chosen = devs[i];
                    chosen_idx = static_cast<int>(i);
                    break;
                }
            }
            if (!chosen) {
                throw std::runtime_error("No Metal GPU matched adapter filter: " + adapter_filter);
            }
        } else {
            // Prefer non-low-power non-headless GPU when multiple GPUs exist
            for (NSUInteger i = 0; i < devs.count; ++i) {
                if (!devs[i].isLowPower && !devs[i].isHeadless) {
                    chosen = devs[i];
                    chosen_idx = static_cast<int>(i);
                    break;
                }
            }
            if (!chosen) {
                chosen = MTLCreateSystemDefaultDevice();
                if (!chosen) chosen = devs[0];
                chosen_idx = 0;
                for (NSUInteger i = 0; i < devs.count; ++i) {
                    if (devs[i].registryID == chosen.registryID) {
                        chosen_idx = static_cast<int>(i);
                        break;
                    }
                }
            }
        }

        impl_->device = chosen;
        impl_->queue = [chosen newCommandQueue];
        if (!impl_->queue) {
            throw std::runtime_error("Failed to create MTLCommandQueue");
        }

        info_.name = chosen.name ? std::string([chosen.name UTF8String]) : "Apple Metal GPU";
        info_.vendor = infer_vendor(info_.name);
        info_.adapter_index = chosen_idx;
        info_.recommended_vram_mb = static_cast<uint64_t>(chosen.recommendedMaxWorkingSetSize) / (1024ULL * 1024ULL);
        info_.registry_id = chosen.registryID;
        info_.is_uma = chosen.hasUnifiedMemory;
        info_.is_low_power = chosen.isLowPower;
        info_.is_headless = chosen.isHeadless;
        info_.supports_family_apple = [chosen supportsFamily:MTLGPUFamilyApple7] ||
                                      [chosen supportsFamily:MTLGPUFamilyApple6];
    }
}

MetalContext::~MetalContext() = default;

void* MetalContext::native_device() const {
    return (__bridge void*)impl_->device;
}

void* MetalContext::native_command_queue() const {
    return (__bridge void*)impl_->queue;
}

struct MetalFrameInterpolator::Impl {
    id<MTLDevice> device = nil;
    id<MTLCommandQueue> queue = nil;

    id<MTLComputePipelineState> pso_luma_half = nil;
    id<MTLComputePipelineState> pso_downsample_2x = nil;
    id<MTLComputePipelineState> pso_scene_cut = nil;
    id<MTLComputePipelineState> pso_flow_level = nil;
    id<MTLComputePipelineState> pso_flow_level_balanced = nil;
    id<MTLComputePipelineState> pso_flow_median = nil;
    id<MTLComputePipelineState> pso_disocclusion = nil;
    id<MTLComputePipelineState> pso_motion_cells = nil;
    id<MTLComputePipelineState> pso_motion_regions = nil;
    id<MTLComputePipelineState> pso_hud_mask = nil;
    id<MTLComputePipelineState> pso_hud_dilate = nil;
    id<MTLComputePipelineState> pso_warp_composite = nil;
    id<MTLComputePipelineState> pso_fps_overlay = nil;

    id<MTLTexture> ring[3] = {nil, nil, nil};
    id<MTLTexture> luma_pyr[2][4] = {{nil, nil, nil, nil}, {nil, nil, nil, nil}};
    id<MTLTexture> flow_l3 = nil;
    id<MTLTexture> flow_l2 = nil;
    id<MTLTexture> flow_l1 = nil;
    id<MTLTexture> flow_final = nil;
    id<MTLTexture> occ_conf = nil;
    id<MTLTexture> flow_final_8 = nil;
    id<MTLTexture> occ_conf_8 = nil;
    id<MTLTexture> motion_cells = nil;    // per 16x16 px: the motion and how bad it is
    id<MTLTexture> motion_regions = nil;  // where to mix both frames, and the motion around such areas
    id<MTLTexture> hud_seed = nil;
    id<MTLTexture> hud_mask = nil;
    id<MTLTexture> hud_edges = nil;  // running average of luma gradients, packed into 32 bits
    id<MTLTexture> dummy_flow = nil;
    id<MTLBuffer> cut_flag_buf = nil;
    MTLPixelFormat input_fmt = MTLPixelFormatRGBA8Unorm;

    id<MTLTexture> make_tex(uint32_t w, uint32_t h, MTLPixelFormat fmt, MTLTextureUsage usage) const {
        MTLTextureDescriptor* desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:fmt
                                                                                      width:std::max(1u, w)
                                                                                     height:std::max(1u, h)
                                                                                  mipmapped:NO];
        desc.usage = usage;
        desc.storageMode = MTLStorageModePrivate;
        id<MTLTexture> tex = [device newTextureWithDescriptor:desc];
        if (!tex) {
            throw std::runtime_error("MTLDevice newTextureWithDescriptor failed");
        }
        return tex;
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

MetalFrameInterpolator::MetalFrameInterpolator(
    MetalContext& ctx,
    const ShaderParamsConfig& shader_cfg,
    const std::string& shader_dir,
    BackendKind requested_backend,
    QualityPreset requested_quality)
    : impl_(std::make_unique<Impl>()),
      cfg_(shader_cfg),
      requested_backend_(requested_backend),
      requested_quality_(requested_quality) {
    @autoreleasepool {
        impl_->device = (__bridge id<MTLDevice>)ctx.native_device();
        impl_->queue = (__bridge id<MTLCommandQueue>)ctx.native_command_queue();

        const auto metal_path = resolve_metal_shader_file(shader_dir);
        std::ifstream ifs(metal_path);
        if (!ifs.is_open()) {
            throw std::runtime_error("Failed to open Metal shader source: " + metal_path.string());
        }
        std::ostringstream oss;
        oss << ifs.rdbuf();
        const std::string src_str = oss.str();

        NSString* ns_src = [NSString stringWithUTF8String:src_str.c_str()];
        MTLCompileOptions* opts = [[MTLCompileOptions alloc] init];
        if (@available(macOS 15.0, *)) {
            opts.mathMode = MTLMathModeFast;
        }
        NSError* err = nil;
        id<MTLLibrary> lib = [impl_->device newLibraryWithSource:ns_src options:opts error:&err];
        if (!lib) {
            std::string msg = err ? std::string([[err localizedDescription] UTF8String]) : "unknown error";
            throw std::runtime_error("Metal shader compilation failed: " + msg);
        }

        auto load_pso = [&](const char* fn_name) -> id<MTLComputePipelineState> {
            NSString* n = [NSString stringWithUTF8String:fn_name];
            id<MTLFunction> fn = [lib newFunctionWithName:n];
            if (!fn) {
                throw std::runtime_error(std::string("Missing Metal kernel function: ") + fn_name);
            }
            NSError* perr = nil;
            id<MTLComputePipelineState> pso = [impl_->device newComputePipelineStateWithFunction:fn error:&perr];
            if (!pso) {
                std::string pmsg = perr ? std::string([[perr localizedDescription] UTF8String]) : "unknown error";
                throw std::runtime_error(std::string("Failed creating Metal PSO ") + fn_name + ": " + pmsg);
            }
            // Every kernel is dispatched with 16x16 threadgroups; a larger group than the PSO allows is undefined.
            if ([pso maxTotalThreadsPerThreadgroup] < 256) {
                throw std::runtime_error(std::string("This GPU cannot run Metal kernel ") + fn_name +
                                         " with 16x16 threadgroups");
            }
            return pso;
        };

        impl_->pso_luma_half = load_pso("CSLumaHalf");
        impl_->pso_downsample_2x = load_pso("CSDownsample2x");
        impl_->pso_scene_cut = load_pso("CSSceneCut");
        impl_->pso_flow_level = load_pso("CSFlowLevel");
        impl_->pso_flow_level_balanced = load_pso("CSFlowLevelBalanced");
        impl_->pso_flow_median = load_pso("CSFlowMedian");
        impl_->pso_disocclusion = load_pso("CSDisocclusion");
        impl_->pso_motion_cells = load_pso("CSMotionCells");
        impl_->pso_motion_regions = load_pso("CSMotionRegions");
        impl_->pso_hud_mask = load_pso("CSHudMask");
        impl_->pso_hud_dilate = load_pso("CSHudDilate");
        impl_->pso_warp_composite = load_pso("CSWarpComposite");
        impl_->pso_fps_overlay = load_pso("CSFpsOverlay");

        impl_->cut_flag_buf = [impl_->device newBufferWithLength:sizeof(uint32_t) options:MTLResourceStorageModeShared];
        if (!impl_->cut_flag_buf) {
            throw std::runtime_error("Failed to allocate Metal cut_flag buffer");
        }
        *static_cast<uint32_t*>([impl_->cut_flag_buf contents]) = 0u;

        impl_->dummy_flow = impl_->make_tex(1, 1, MTLPixelFormatRG16Float, MTLTextureUsageShaderRead);
    }
}

MetalFrameInterpolator::~MetalFrameInterpolator() = default;

void MetalFrameInterpolator::initialize(uint32_t width, uint32_t height, bool bgra_input) {
    @autoreleasepool {
        width_ = width;
        height_ = height;
        frame_count_ = 0;
        last_timings_ = {};
        impl_->input_fmt = bgra_input ? MTLPixelFormatBGRA8Unorm : MTLPixelFormatRGBA8Unorm;
        *static_cast<uint32_t*>([impl_->cut_flag_buf contents]) = 0u;

        for (int i = 0; i < 3; ++i) {
            impl_->ring[i] = impl_->make_tex(width, height, impl_->input_fmt, MTLTextureUsageShaderRead);
        }

        uint32_t lw = div_ceil_2(width);
        uint32_t lh = div_ceil_2(height);
        for (int lvl = 0; lvl < 4; ++lvl) {
            impl_->luma_pyr[0][lvl] = impl_->make_tex(lw, lh, MTLPixelFormatRG16Float, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite);
            impl_->luma_pyr[1][lvl] = impl_->make_tex(lw, lh, MTLPixelFormatRG16Float, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite);
            lw = div_ceil_2(lw);
            lh = div_ceil_2(lh);
        }

        impl_->flow_l3 = impl_->make_tex(static_cast<uint32_t>(impl_->luma_pyr[0][3].width), static_cast<uint32_t>(impl_->luma_pyr[0][3].height), MTLPixelFormatRG16Float, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite);
        impl_->flow_l2 = impl_->make_tex(static_cast<uint32_t>(impl_->luma_pyr[0][2].width), static_cast<uint32_t>(impl_->luma_pyr[0][2].height), MTLPixelFormatRG16Float, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite);
        impl_->flow_l1 = impl_->make_tex(static_cast<uint32_t>(impl_->luma_pyr[0][1].width), static_cast<uint32_t>(impl_->luma_pyr[0][1].height), MTLPixelFormatRG16Float, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite);
        impl_->flow_final = impl_->make_tex(static_cast<uint32_t>(impl_->luma_pyr[0][1].width), static_cast<uint32_t>(impl_->luma_pyr[0][1].height), MTLPixelFormatRG16Float, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite);
        impl_->occ_conf = impl_->make_tex(static_cast<uint32_t>(impl_->luma_pyr[0][1].width), static_cast<uint32_t>(impl_->luma_pyr[0][1].height), MTLPixelFormatRGBA8Unorm, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite);
        impl_->flow_final_8 = impl_->make_tex(static_cast<uint32_t>(impl_->luma_pyr[0][2].width), static_cast<uint32_t>(impl_->luma_pyr[0][2].height), MTLPixelFormatRG16Float, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite);
        impl_->occ_conf_8 = impl_->make_tex(static_cast<uint32_t>(impl_->luma_pyr[0][2].width), static_cast<uint32_t>(impl_->luma_pyr[0][2].height), MTLPixelFormatRGBA8Unorm, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite);
        impl_->motion_cells = impl_->make_tex((width + 15u) / 16u, (height + 15u) / 16u, MTLPixelFormatRGBA16Float, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite);
        impl_->motion_regions = impl_->make_tex((width + 15u) / 16u, (height + 15u) / 16u, MTLPixelFormatRGBA16Float, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite);
        impl_->hud_seed = impl_->make_tex(width, height, MTLPixelFormatR8Unorm, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite);
        impl_->hud_edges = impl_->make_tex(width, height, MTLPixelFormatR32Uint, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite);
        impl_->hud_mask = impl_->make_tex(width, height, MTLPixelFormatR8Unorm, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite);

        active_backend_ = BackendKind::Metal;
        if (requested_quality_ != QualityPreset::Auto) {
            active_quality_ = requested_quality_;
        } else {
            const bool is_uma = impl_->device.hasUnifiedMemory;
            const uint64_t vram_mb = static_cast<uint64_t>(impl_->device.recommendedMaxWorkingSetSize) / (1024ULL * 1024ULL);
            if (is_uma && static_cast<uint64_t>(width) * height > 1920ULL * 1080ULL && vram_mb <= 8192ULL) {
                active_quality_ = QualityPreset::Performance;
            } else if (is_uma && vram_mb <= 8192ULL) {
                active_quality_ = QualityPreset::Balanced;
            } else {
                active_quality_ = QualityPreset::Quality;
            }
        }
    }
}

void MetalFrameInterpolator::reset_temporal_state() {
    frame_count_ = 0;
    last_timings_ = {};
    if (impl_->cut_flag_buf) {
        *static_cast<uint32_t*>([impl_->cut_flag_buf contents]) = 0u;
    }
}

void MetalFrameInterpolator::push_frame(void* input_mtl_texture) {
    if (!input_mtl_texture || width_ == 0 || height_ == 0) return;
    @autoreleasepool {
        id<MTLTexture> in_tex = (__bridge id<MTLTexture>)input_mtl_texture;

        if (frame_count_ > 0) {
            std::swap(impl_->ring[0], impl_->ring[1]);
            std::swap(impl_->ring[1], impl_->ring[2]);
            for (int lvl = 0; lvl < 4; ++lvl) {
                std::swap(impl_->luma_pyr[0][lvl], impl_->luma_pyr[1][lvl]);
            }
        }

        auto measure_cb = [&](void (^encode)(id<MTLCommandBuffer>)) -> double {
            id<MTLCommandBuffer> cmd = [impl_->queue commandBuffer];
            encode(cmd);
            [cmd commit];
            if (!profiling_enabled_) return 0.0;
            [cmd waitUntilCompleted];
            const double dt = cmd.GPUEndTime - cmd.GPUStartTime;
            return dt > 0.0 ? dt * 1000.0 : 0.0;
        };

        auto dispatch_2d = [&](id<MTLComputeCommandEncoder> enc, id<MTLComputePipelineState> pso, uint32_t w, uint32_t h) {
            [enc setComputePipelineState:pso];
            MTLSize tgs = MTLSizeMake((w + 15u) / 16u, (h + 15u) / 16u, 1);
            MTLSize tpg = MTLSizeMake(16, 16, 1);
            [enc dispatchThreadgroups:tgs threadsPerThreadgroup:tpg];
        };

        auto encode_copy = [&](id<MTLCommandBuffer> cmd) {
            id<MTLBlitCommandEncoder> blit = [cmd blitCommandEncoder];
            [blit copyFromTexture:in_tex
                      sourceSlice:0
                      sourceLevel:0
                     sourceOrigin:MTLOriginMake(0, 0, 0)
                       sourceSize:MTLSizeMake(width_, height_, 1)
                        toTexture:impl_->ring[2]
                 destinationSlice:0
                 destinationLevel:0
                destinationOrigin:MTLOriginMake(0, 0, 0)];
            [blit endEncoding];
        };

        auto encode_pyramid = [&](id<MTLCommandBuffer> cmd) {
            id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
            {
                const uint32_t dw = static_cast<uint32_t>(impl_->luma_pyr[1][0].width);
                const uint32_t dh = static_cast<uint32_t>(impl_->luma_pyr[1][0].height);
                FrameParamsCB cb = impl_->make_cb(width_, height_, width_, height_, dw, dh, 0u, 0.5f, cfg_, active_quality_);
                [enc setTexture:impl_->ring[2] atIndex:0];
                [enc setTexture:impl_->luma_pyr[1][0] atIndex:1];
                [enc setBytes:&cb length:sizeof(cb) atIndex:0];
                dispatch_2d(enc, impl_->pso_luma_half, dw, dh);
            }
            for (int lvl = 1; lvl < 4; ++lvl) {
                const uint32_t sw = static_cast<uint32_t>(impl_->luma_pyr[1][lvl - 1].width);
                const uint32_t sh = static_cast<uint32_t>(impl_->luma_pyr[1][lvl - 1].height);
                const uint32_t dw = static_cast<uint32_t>(impl_->luma_pyr[1][lvl].width);
                const uint32_t dh = static_cast<uint32_t>(impl_->luma_pyr[1][lvl].height);
                FrameParamsCB cb = impl_->make_cb(width_, height_, sw, sh, dw, dh, static_cast<uint32_t>(lvl), 0.5f, cfg_, active_quality_);
                [enc setTexture:impl_->luma_pyr[1][lvl - 1] atIndex:0];
                [enc setTexture:impl_->luma_pyr[1][lvl] atIndex:1];
                [enc setBytes:&cb length:sizeof(cb) atIndex:0];
                dispatch_2d(enc, impl_->pso_downsample_2x, dw, dh);
            }
            [enc endEncoding];
        };

        if (profiling_enabled_) {
            last_timings_.copy_ms = measure_cb(encode_copy);
        }

        if (frame_count_ == 0) {
            id<MTLCommandBuffer> cmd = [impl_->queue commandBuffer];
            if (!profiling_enabled_) encode_copy(cmd);
            encode_pyramid(cmd);
            [cmd commit];
            if (profiling_enabled_) [cmd waitUntilCompleted];
            ++frame_count_;
            return;
        }
        ++frame_count_;

        const bool perf_eighth = (active_quality_ == QualityPreset::Performance);
        id<MTLTexture> active_flow_in = perf_eighth ? impl_->flow_l2 : impl_->flow_l1;
        id<MTLTexture> active_flow_out = perf_eighth ? impl_->flow_final_8 : impl_->flow_final;
        id<MTLTexture> active_occ_out = perf_eighth ? impl_->occ_conf_8 : impl_->occ_conf;
        const int luma_occ_lvl = perf_eighth ? 2 : 1;

        auto encode_cut = [&](id<MTLCommandBuffer> cmd) {
            id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
            const uint32_t cw = static_cast<uint32_t>(impl_->luma_pyr[0][3].width);
            const uint32_t ch = static_cast<uint32_t>(impl_->luma_pyr[0][3].height);
            FrameParamsCB cb = impl_->make_cb(width_, height_, cw, ch, cw, ch, 4u, 0.5f, cfg_, active_quality_);
            [enc setComputePipelineState:impl_->pso_scene_cut];
            [enc setTexture:impl_->luma_pyr[0][3] atIndex:0];
            [enc setTexture:impl_->luma_pyr[1][3] atIndex:1];
            [enc setBuffer:impl_->cut_flag_buf offset:0 atIndex:0];
            [enc setBytes:&cb length:sizeof(cb) atIndex:1];
            [enc dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(256, 1, 1)];
            [enc endEncoding];
        };

        auto encode_flow = [&](id<MTLCommandBuffer> cmd) {
            id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
            // Not overwritten until the median below, so it still holds the last frame's motion.
            id<MTLTexture> last_flow = (frame_count_ > 2) ? active_flow_out : impl_->dummy_flow;
            auto run_lvl = [&](int lvl, id<MTLTexture> coarse, id<MTLTexture> out_flow, id<MTLComputePipelineState> pso) {
                const uint32_t fw = static_cast<uint32_t>(out_flow.width);
                const uint32_t fh = static_cast<uint32_t>(out_flow.height);
                FrameParamsCB cb = impl_->make_cb(width_, height_, fw, fh, fw, fh, static_cast<uint32_t>(lvl), 0.5f, cfg_, active_quality_);
                [enc setTexture:impl_->luma_pyr[0][lvl] atIndex:0];
                [enc setTexture:impl_->luma_pyr[1][lvl] atIndex:1];
                [enc setTexture:(coarse ? coarse : impl_->dummy_flow) atIndex:2];
                [enc setTexture:out_flow atIndex:3];
                [enc setTexture:last_flow atIndex:4];
                [enc setBytes:&cb length:sizeof(cb) atIndex:0];
                dispatch_2d(enc, pso, fw, fh);
            };
            run_lvl(3, nil, impl_->flow_l3, impl_->pso_flow_level);
            run_lvl(2, impl_->flow_l3, impl_->flow_l2, impl_->pso_flow_level);
            if (!perf_eighth) {
                id<MTLComputePipelineState> lvl1_pso = (active_quality_ == QualityPreset::Balanced)
                    ? impl_->pso_flow_level_balanced
                    : impl_->pso_flow_level;
                run_lvl(1, impl_->flow_l2, impl_->flow_l1, lvl1_pso);
            }
            {
                const uint32_t fw = static_cast<uint32_t>(active_flow_out.width);
                const uint32_t fh = static_cast<uint32_t>(active_flow_out.height);
                FrameParamsCB cb = impl_->make_cb(width_, height_, fw, fh, fw, fh, static_cast<uint32_t>(luma_occ_lvl), 0.5f, cfg_, active_quality_);
                [enc setTexture:active_flow_in atIndex:0];
                [enc setTexture:active_flow_out atIndex:1];
                [enc setBytes:&cb length:sizeof(cb) atIndex:0];
                dispatch_2d(enc, impl_->pso_flow_median, fw, fh);
            }
            [enc endEncoding];
        };

        auto encode_disocc = [&](id<MTLCommandBuffer> cmd) {
            id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
            const uint32_t ow = static_cast<uint32_t>(active_occ_out.width);
            const uint32_t oh = static_cast<uint32_t>(active_occ_out.height);
            FrameParamsCB cb = impl_->make_cb(width_, height_, ow, oh, ow, oh, static_cast<uint32_t>(luma_occ_lvl), 0.5f, cfg_, active_quality_);
            [enc setTexture:impl_->luma_pyr[0][luma_occ_lvl] atIndex:0];
            [enc setTexture:impl_->luma_pyr[1][luma_occ_lvl] atIndex:1];
            [enc setTexture:active_flow_out atIndex:2];
            [enc setTexture:active_occ_out atIndex:3];
            [enc setBytes:&cb length:sizeof(cb) atIndex:0];
            dispatch_2d(enc, impl_->pso_disocclusion, ow, oh);

            // Areas where the motion as a whole is noise
            const uint32_t cw = static_cast<uint32_t>(impl_->motion_cells.width);
            const uint32_t ch = static_cast<uint32_t>(impl_->motion_cells.height);
            const uint32_t fw = static_cast<uint32_t>(active_flow_out.width);
            const uint32_t fh = static_cast<uint32_t>(active_flow_out.height);
            FrameParamsCB cb_cells = impl_->make_cb(width_, height_, fw, fh, cw, ch, 0u, 0.5f, cfg_, active_quality_);
            [enc setTexture:impl_->motion_cells atIndex:3];
            [enc setBytes:&cb_cells length:sizeof(cb_cells) atIndex:0];
            dispatch_2d(enc, impl_->pso_motion_cells, cw, ch);
            [enc setTexture:impl_->motion_cells atIndex:2];
            [enc setTexture:impl_->motion_regions atIndex:3];
            dispatch_2d(enc, impl_->pso_motion_regions, cw, ch);
            [enc endEncoding];
        };

        auto encode_hud = [&](id<MTLCommandBuffer> cmd) {
            id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
            id<MTLTexture> prev2 = (frame_count_ >= 3) ? impl_->ring[0] : impl_->ring[1];
            // The level slot carries the frame count, capped for the edge average, which starts from the first frames and not from
            // zero, and above that running on.
            const uint32_t frames = static_cast<uint32_t>(std::min<uint64_t>(frame_count_, 255u) | ((frame_count_ & 4095u) << 8u));
            FrameParamsCB cb = impl_->make_cb(width_, height_, width_, height_, width_, height_, frames, 0.5f, cfg_, active_quality_);
            [enc setTexture:prev2 atIndex:0];
            [enc setTexture:impl_->ring[1] atIndex:1];
            [enc setTexture:impl_->ring[2] atIndex:2];
            [enc setTexture:active_flow_out atIndex:3];
            [enc setTexture:impl_->hud_seed atIndex:4];
            [enc setTexture:impl_->hud_edges atIndex:5];
            [enc setBytes:&cb length:sizeof(cb) atIndex:0];
            dispatch_2d(enc, impl_->pso_hud_mask, width_, height_);

            [enc setTexture:prev2 atIndex:0];
            [enc setTexture:impl_->ring[1] atIndex:1];
            [enc setTexture:impl_->ring[2] atIndex:2];
            [enc setTexture:impl_->hud_seed atIndex:3];
            [enc setTexture:impl_->hud_mask atIndex:4];
            [enc setBytes:&cb length:sizeof(cb) atIndex:0];
            dispatch_2d(enc, impl_->pso_hud_dilate, width_, height_);
            [enc endEncoding];
        };

        if (profiling_enabled_) {
            last_timings_.pass0_pyramid_cut_ms = measure_cb(^(id<MTLCommandBuffer> cmd) {
                encode_pyramid(cmd);
                encode_cut(cmd);
            });
            last_timings_.pass1_flow_ms = measure_cb(encode_flow);
            last_timings_.pass2_disocclusion_ms = measure_cb(encode_disocc);
            last_timings_.pass3_hud_mask_ms = measure_cb(encode_hud);
        } else {
            id<MTLCommandBuffer> cmd = [impl_->queue commandBuffer];
            encode_copy(cmd);
            encode_pyramid(cmd);
            encode_cut(cmd);
            encode_flow(cmd);
            encode_disocc(cmd);
            encode_hud(cmd);
            [cmd commit];
        }
    }
}

void MetalFrameInterpolator::render_phase(float alpha, void* out_mtl_texture) {
    if (!out_mtl_texture || frame_count_ == 0) return;
    @autoreleasepool {
        id<MTLTexture> out_tex = (__bridge id<MTLTexture>)out_mtl_texture;
        const bool perf_eighth = (active_quality_ == QualityPreset::Performance);
        id<MTLTexture> active_flow = perf_eighth ? impl_->flow_final_8 : impl_->flow_final;
        id<MTLTexture> active_occ = perf_eighth ? impl_->occ_conf_8 : impl_->occ_conf;

        const float clamped_alpha = (frame_count_ < 2) ? 1.0f : std::clamp(alpha, 0.0f, 1.0f);
        id<MTLTexture> prev_tex = (frame_count_ < 2) ? impl_->ring[2] : impl_->ring[1];

        id<MTLCommandBuffer> cmd = [impl_->queue commandBuffer];
        id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
        FrameParamsCB cb = impl_->make_cb(width_, height_, width_, height_, width_, height_, 0u, clamped_alpha, cfg_, active_quality_);
        [enc setComputePipelineState:impl_->pso_warp_composite];
        [enc setTexture:prev_tex atIndex:0];
        [enc setTexture:impl_->ring[2] atIndex:1];
        [enc setTexture:active_flow atIndex:2];
        [enc setTexture:active_occ atIndex:3];
        [enc setTexture:impl_->hud_mask atIndex:4];
        [enc setTexture:out_tex atIndex:5];
        [enc setTexture:impl_->motion_regions atIndex:6];
        [enc setBuffer:impl_->cut_flag_buf offset:0 atIndex:0];
        [enc setBytes:&cb length:sizeof(cb) atIndex:1];
        [enc dispatchThreadgroups:MTLSizeMake((width_ + 15u) / 16u, (height_ + 15u) / 16u, 1)
            threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
        [enc endEncoding];
        [cmd commit];

        if (profiling_enabled_ && frame_count_ >= 2) {
            [cmd waitUntilCompleted];
            const double dt = cmd.GPUEndTime - cmd.GPUStartTime;
            last_timings_.pass4_warp_ms = dt > 0.0 ? dt * 1000.0 : 0.0;
        }
    }
}

void MetalFrameInterpolator::render_fps_overlay(void* out_mtl_texture, const std::string& text) {
    if (!out_mtl_texture || text.empty() || width_ < 64 || height_ < 32) return;
    @autoreleasepool {
        id<MTLTexture> out_tex = (__bridge id<MTLTexture>)out_mtl_texture;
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

        id<MTLCommandBuffer> cmd = [impl_->queue commandBuffer];
        id<MTLComputeCommandEncoder> enc = [cmd computeCommandEncoder];
        [enc setComputePipelineState:impl_->pso_fps_overlay];
        [enc setTexture:out_tex atIndex:0];
        [enc setBytes:&cb length:sizeof(cb) atIndex:0];
        [enc dispatchThreadgroups:MTLSizeMake((box_w + 15u) / 16u, (box_h + 15u) / 16u, 1)
            threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
        [enc endEncoding];
        [cmd commit];
    }
}

std::shared_ptr<void> MetalFrameInterpolator::create_input_texture(uint32_t width, uint32_t height, bool bgra) const {
    @autoreleasepool {
        MTLPixelFormat fmt = bgra ? MTLPixelFormatBGRA8Unorm : MTLPixelFormatRGBA8Unorm;
        id<MTLTexture> tex = impl_->make_tex(width, height, fmt, MTLTextureUsageShaderRead);
        return wrap_objc_obj(tex);
    }
}

std::shared_ptr<void> MetalFrameInterpolator::create_output_texture(uint32_t width, uint32_t height, bool bgra) const {
    @autoreleasepool {
        MTLPixelFormat fmt = bgra ? MTLPixelFormatBGRA8Unorm : MTLPixelFormatRGBA8Unorm;
        id<MTLTexture> tex = impl_->make_tex(width, height, fmt, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite);
        return wrap_objc_obj(tex);
    }
}

void MetalFrameInterpolator::upload_rgba8(
    void* mtl_tex, const std::vector<uint8_t>& pixels, uint32_t width, uint32_t height) const {
    if (pixels.size() < static_cast<size_t>(width) * height * 4u) {
        throw std::runtime_error("upload_rgba8 buffer smaller than width*height*4");
    }
    @autoreleasepool {
        id<MTLTexture> tex = (__bridge id<MTLTexture>)mtl_tex;
        const NSUInteger bpr = static_cast<NSUInteger>(width) * 4u;
        const NSUInteger total_bytes = bpr * height;
        id<MTLBuffer> stg = [impl_->device newBufferWithBytes:pixels.data()
                                                      length:total_bytes
                                                     options:MTLResourceStorageModeShared];
        id<MTLCommandBuffer> cmd = [impl_->queue commandBuffer];
        id<MTLBlitCommandEncoder> blit = [cmd blitCommandEncoder];
        [blit copyFromBuffer:stg
                sourceOffset:0
           sourceBytesPerRow:bpr
         sourceBytesPerImage:total_bytes
                  sourceSize:MTLSizeMake(width, height, 1)
                   toTexture:tex
            destinationSlice:0
            destinationLevel:0
           destinationOrigin:MTLOriginMake(0, 0, 0)];
        [blit endEncoding];
        [cmd commit];
        [cmd waitUntilCompleted];
    }
}

std::vector<uint8_t> MetalFrameInterpolator::download_rgba8(void* mtl_tex, uint32_t width, uint32_t height) const {
    @autoreleasepool {
        id<MTLTexture> tex = (__bridge id<MTLTexture>)mtl_tex;
        const NSUInteger bpr = static_cast<NSUInteger>(width) * 4u;
        const NSUInteger total_bytes = bpr * height;
        id<MTLBuffer> stg = [impl_->device newBufferWithLength:total_bytes options:MTLResourceStorageModeShared];
        id<MTLCommandBuffer> cmd = [impl_->queue commandBuffer];
        id<MTLBlitCommandEncoder> blit = [cmd blitCommandEncoder];
        [blit copyFromTexture:tex
                  sourceSlice:0
                  sourceLevel:0
                 sourceOrigin:MTLOriginMake(0, 0, 0)
                   sourceSize:MTLSizeMake(width, height, 1)
                     toBuffer:stg
            destinationOffset:0
       destinationBytesPerRow:bpr
     destinationBytesPerImage:total_bytes];
        [blit endEncoding];
        [cmd commit];
        [cmd waitUntilCompleted];

        std::vector<uint8_t> out(total_bytes);
        std::memcpy(out.data(), [stg contents], total_bytes);
        return out;
    }
}

std::vector<float> MetalFrameInterpolator::download_flow_rg32f(uint32_t* out_w, uint32_t* out_h) const {
    @autoreleasepool {
        const bool perf_eighth = (active_quality_ == QualityPreset::Performance);
        id<MTLTexture> src = perf_eighth ? impl_->flow_final_8 : impl_->flow_final;
        const uint32_t w = static_cast<uint32_t>(src.width);
        const uint32_t h = static_cast<uint32_t>(src.height);
        if (out_w) *out_w = w;
        if (out_h) *out_h = h;

        const NSUInteger bpr = static_cast<NSUInteger>(w) * 4u; // RG16Float = 4 bytes/texel
        const NSUInteger total_bytes = bpr * h;
        id<MTLBuffer> stg = [impl_->device newBufferWithLength:total_bytes options:MTLResourceStorageModeShared];
        id<MTLCommandBuffer> cmd = [impl_->queue commandBuffer];
        id<MTLBlitCommandEncoder> blit = [cmd blitCommandEncoder];
        [blit copyFromTexture:src
                  sourceSlice:0
                  sourceLevel:0
                 sourceOrigin:MTLOriginMake(0, 0, 0)
                   sourceSize:MTLSizeMake(w, h, 1)
                     toBuffer:stg
            destinationOffset:0
       destinationBytesPerRow:bpr
     destinationBytesPerImage:total_bytes];
        [blit endEncoding];
        [cmd commit];
        [cmd waitUntilCompleted];

        std::vector<float> out(static_cast<size_t>(w) * h * 2u);
        const auto* raw = static_cast<const uint16_t*>([stg contents]);
        for (size_t i = 0; i < static_cast<size_t>(w) * h * 2u; ++i) {
            out[i] = half_to_float(raw[i]);
        }
        return out;
    }
}

std::vector<uint8_t> MetalFrameInterpolator::download_hud_mask_r8() const {
    @autoreleasepool {
        const NSUInteger bpr = static_cast<NSUInteger>(width_);
        const NSUInteger total_bytes = bpr * height_;
        id<MTLBuffer> stg = [impl_->device newBufferWithLength:total_bytes options:MTLResourceStorageModeShared];
        id<MTLCommandBuffer> cmd = [impl_->queue commandBuffer];
        id<MTLBlitCommandEncoder> blit = [cmd blitCommandEncoder];
        [blit copyFromTexture:impl_->hud_mask
                  sourceSlice:0
                  sourceLevel:0
                 sourceOrigin:MTLOriginMake(0, 0, 0)
                   sourceSize:MTLSizeMake(width_, height_, 1)
                     toBuffer:stg
            destinationOffset:0
       destinationBytesPerRow:bpr
     destinationBytesPerImage:total_bytes];
        [blit endEncoding];
        [cmd commit];
        [cmd waitUntilCompleted];

        std::vector<uint8_t> out(total_bytes);
        std::memcpy(out.data(), [stg contents], total_bytes);
        return out;
    }
}

uint32_t MetalFrameInterpolator::read_cut_flag() const {
    @autoreleasepool {
        id<MTLCommandBuffer> cmd = [impl_->queue commandBuffer];
        [cmd commit];
        [cmd waitUntilCompleted];
        return *static_cast<const uint32_t*>([impl_->cut_flag_buf contents]);
    }
}

} // namespace ofg
