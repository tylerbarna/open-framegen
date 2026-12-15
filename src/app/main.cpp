#include "core/config.h"
#include "gpu/d3d11_context.h"
#include "gpu/frame_interpolator.h"
#include "gpu/nvof_probe.h"
#include "pacing/frame_pacer.h"

#include <iostream>
#include <string>

namespace {

void print_help() {
    std::cout
        << "open-framegen v0.1.0 (M0/M3 core)\n"
        << "Usage:\n"
        << "  open-framegen --probe [--warp]\n"
        << "  open-framegen --help\n\n"
        << "Options:\n"
        << "  --probe               Inspect active D3D11 adapter, tearing support, shaders, and NVOFA readiness\n"
        << "  --target-fps <hz>     Target output frame rate (e.g. 120, 144, 165, 240)\n"
        << "  --multiplier <m>      Frame multiplier relative to input rate (e.g. 2.0, 2.4, 2.75)\n"
        << "  --vrr-clamp           Apply -3 Hz VRR reflex ceiling clamp when display max Hz is set\n"
        << "  --warp                Force Microsoft WARP D3D11 software adapter\n";
}

} // namespace

int main(int argc, char** argv) {
    ofg::AppConfig cfg{};
    bool probe = false;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            print_help();
            return 0;
        } else if (arg == "--probe") {
            probe = true;
        } else if (arg == "--warp") {
            cfg.force_warp = true;
        } else if (arg == "--vrr-clamp") {
            cfg.rate.vrr_ceiling_clamp = true;
        } else if (arg == "--target-fps" && i + 1 < argc) {
            cfg.rate.target_fps = std::stod(argv[++i]);
        } else if (arg == "--multiplier" && i + 1 < argc) {
            cfg.rate.multiplier = std::stod(argv[++i]);
        }
    }

    if (!probe) {
        print_help();
        return 0;
    }

    try {
        ofg::D3D11Context ctx(cfg.force_warp);
        const auto& info = ctx.adapter_info();
        std::wcout << L"Adapter: " << info.description
                   << L" (vendor=0x" << std::hex << info.vendor_id
                   << L", device=0x" << info.device_id << std::dec
                   << L", VRAM=" << info.dedicated_vram_mb << L" MB"
                   << L", WARP=" << (info.is_warp ? L"yes" : L"no") << L")\n";
        std::cout << "DXGI_FEATURE_PRESENT_ALLOW_TEARING: "
                  << (info.allow_tearing_supported ? "supported" : "not supported") << "\n";

        auto nvof = ofg::probe_nvof_support(ctx.device());
        std::cout << "NVOFA probe: " << nvof.detail << "\n";

        ofg::FrameInterpolator interp(ctx.device(), ctx.context(), cfg.shader);
        interp.initialize(256, 256);
        std::cout << "HLSL cs_5_0 pipeline compiled and initialized cleanly.\n";
        std::cout << "Effective target FPS for 60 Hz input: "
                  << ofg::FramePacer::effective_target_fps(cfg.rate, 60.0) << " Hz\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "Probe failed: " << ex.what() << "\n";
        return 1;
    }
}
